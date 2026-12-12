#ifndef YAZE_CORE_OVERWORLD_GRAPHICS_PREVIEW_H_
#define YAZE_CORE_OVERWORLD_GRAPHICS_PREVIEW_H_

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "zelda3/common.h"
#include "zelda3/overworld/graphics_preview.h"

namespace yaze::core {
namespace graphics_preview_internal {

inline absl::StatusOr<int> NonnegativeInt(const nlohmann::json& value,
                                          const std::string& field) {
  if (!value.is_number_integer() ||
      (value.is_number_unsigned()
           ? value.get<uint64_t>() > std::numeric_limits<int>::max()
           : value.get<int64_t>() < 0 ||
                 value.get<int64_t>() > std::numeric_limits<int>::max())) {
    return absl::InvalidArgumentError("Invalid graphics preview " + field);
  }
  return value.get<int>();
}

inline absl::StatusOr<zelda3::OverworldGraphicsPreview> LoadVersion2(
    const nlohmann::json& document, const std::string& filename,
    std::vector<std::filesystem::path>* files) {
  if (!document.at("resources").is_object() ||
      !document.at("profiles").is_object() ||
      !document.at("bindings").is_array()) {
    return absl::InvalidArgumentError("Invalid graphics preview catalog");
  }
  std::map<std::string, std::vector<uint8_t>> resources;
  for (const auto& [id, resource] : document.at("resources").items()) {
    if (id.empty() || resource.at("format") != "snes4bpp") {
      return absl::InvalidArgumentError(
          "Graphics preview resource needs an ID and snes4bpp format");
    }
    auto count =
        NonnegativeInt(resource.at("byte_count"), "resource byte_count");
    if (!count.ok())
      return count.status();
    if (*count == 0 || *count > 0x8000 || *count % 32 != 0) {
      return absl::InvalidArgumentError(
          "Invalid graphics preview resource size");
    }
    auto expected = resource.at("sha256").get<std::string>();
    if (expected.size() != 64 ||
        !std::all_of(expected.begin(), expected.end(),
                     [](unsigned char c) { return std::isxdigit(c); })) {
      return absl::InvalidArgumentError(
          "Invalid graphics preview resource SHA256");
    }
    std::transform(expected.begin(), expected.end(), expected.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    const auto asset_path = resource.at("path").get<std::string>();
    if (asset_path.empty()) {
      return absl::InvalidArgumentError(
          "Graphics preview resource path is empty");
    }
    const auto path =
        std::filesystem::path(filename).parent_path() / asset_path;
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
      return absl::NotFoundError("Missing graphics preview asset: " +
                                 path.string());
    }
    if (size != static_cast<size_t>(*count)) {
      return absl::InvalidArgumentError(
          "Graphics preview asset has wrong byte count: " + path.string());
    }
    std::vector<uint8_t> bytes(*count);
    std::ifstream asset(path, std::ios::binary);
    if (!asset.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
      return absl::DataLossError("Cannot read graphics preview asset: " +
                                 path.string());
    }
    if (ComputeSourceArtifactSha256(
            {reinterpret_cast<const char*>(bytes.data()), bytes.size()}) !=
        expected) {
      return absl::DataLossError("Graphics preview resource SHA256 mismatch: " +
                                 id);
    }
    if (files)
      files->push_back(path);
    resources.emplace(id, std::move(bytes));
  }
  std::map<std::string, zelda3::AreaGraphicsPreview> profiles;
  for (const auto& [id, profile] : document.at("profiles").items()) {
    if (id.empty() || !profile.at("transfers").is_array() ||
        profile.at("transfers").empty()) {
      return absl::InvalidArgumentError(
          "Graphics preview profile needs transfers");
    }
    auto base = NonnegativeInt(profile.at("bg_character_base_word"), "BG base");
    if (!base.ok())
      return base.status();
    auto& tiles = profiles[id];
    for (const auto& transfer : profile.at("transfers")) {
      const auto resource_id = transfer.at("resource_id").get<std::string>();
      const auto resource = resources.find(resource_id);
      if (resource == resources.end()) {
        return absl::InvalidArgumentError(
            "Unknown graphics preview resource: " + resource_id);
      }
      auto offset = NonnegativeInt(
          transfer.value("source_offset", nlohmann::json(0)), "source_offset");
      auto count =
          NonnegativeInt(transfer.at("byte_count"), "transfer byte_count");
      auto destination =
          NonnegativeInt(transfer.at("vram_word_address"), "VRAM address");
      if (!offset.ok())
        return offset.status();
      if (!count.ok())
        return count.status();
      if (!destination.ok())
        return destination.status();
      if (*offset % 32 != 0 || *count == 0 || *count % 32 != 0 ||
          static_cast<size_t>(*offset) > resource->second.size() ||
          static_cast<size_t>(*count) > resource->second.size() - *offset) {
        return absl::InvalidArgumentError(
            "Invalid graphics preview resource slice");
      }
      auto decoded = zelda3::DecodeGraphicsPreviewTransfer(
          std::span<const uint8_t>(resource->second).subspan(*offset, *count),
          *destination, *base);
      if (!decoded.ok())
        return decoded.status();
      for (const auto& [character, pixels] : *decoded) {
        if (!tiles.emplace(character, pixels).second) {
          return absl::InvalidArgumentError(
              "Overlapping graphics preview transfers");
        }
      }
    }
  }
  zelda3::OverworldGraphicsPreview result;
  for (const auto& binding : document.at("bindings")) {
    const auto profile_id = binding.at("profile_id").get<std::string>();
    const auto profile = profiles.find(profile_id);
    if (profile == profiles.end()) {
      return absl::InvalidArgumentError("Unknown graphics preview profile: " +
                                        profile_id);
    }
    if (!binding.at("parent_maps").is_array() ||
        binding.at("parent_maps").empty()) {
      return absl::InvalidArgumentError(
          "Graphics preview binding needs parent_maps");
    }
    for (const auto& value : binding.at("parent_maps")) {
      auto parent = NonnegativeInt(value, "parent_map");
      if (!parent.ok())
        return parent.status();
      if (*parent >= zelda3::kExpandedMapCount ||
          !result.emplace(*parent, profile->second).second) {
        return absl::InvalidArgumentError(
            "Invalid or duplicate graphics preview parent_map");
      }
    }
  }
  return result;
}

inline absl::StatusOr<uint16_t> ParseUint16Key(const std::string& key) {
  if (key.empty() || !std::all_of(key.begin(), key.end(), [](unsigned char c) {
        return std::isdigit(c);
      })) {
    return absl::InvalidArgumentError("Invalid graphics preview tile key: " +
                                      key);
  }
  uint64_t value = 0;
  for (unsigned char c : key) {
    value = value * 10 + static_cast<uint64_t>(c - '0');
    if (value > std::numeric_limits<uint16_t>::max()) {
      return absl::InvalidArgumentError(
          "Graphics preview tile key out of range: " + key);
    }
  }
  return static_cast<uint16_t>(value);
}

inline absl::StatusOr<std::vector<uint8_t>> DecodeHexPayload(
    const std::string& hex, size_t expected_bytes) {
  if (hex.size() != expected_bytes * 2) {
    return absl::InvalidArgumentError(
        "Graphics preview animation payload has wrong hex length");
  }
  auto hex_nibble = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
      return 10 + (c - 'A');
    return -1;
  };
  std::vector<uint8_t> bytes(expected_bytes);
  for (size_t i = 0; i < expected_bytes; ++i) {
    const int hi = hex_nibble(hex[i * 2]);
    const int lo = hex_nibble(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0) {
      return absl::InvalidArgumentError(
          "Graphics preview animation payload contains non-hex byte");
    }
    bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return bytes;
}

inline absl::Status ApplyAreaPreviewMetadata(
    const std::filesystem::path& meta_path,
    std::vector<std::filesystem::path>* files,
    zelda3::AreaGraphicsPreview& tiles,
    zelda3::AreaGraphicsDisplayOverride& override_data) {
  std::ifstream meta_stream(meta_path);
  if (!meta_stream) {
    return absl::NotFoundError("Missing graphics preview metadata: " +
                               meta_path.string());
  }
  if (files)
    files->push_back(meta_path);
  const auto meta = nlohmann::json::parse(meta_stream);
  if (!meta.is_object()) {
    return absl::InvalidArgumentError(
        "Graphics preview metadata must be a JSON object");
  }
  if (meta.contains("palette") && !meta.at("palette").is_null()) {
    const auto& palette = meta.at("palette");
    if (!palette.is_array() || palette.size() != 128) {
      return absl::InvalidArgumentError(
          "Graphics preview metadata palette must contain 128 BGR555 words");
    }
    std::array<uint16_t, 128> words{};
    for (size_t i = 0; i < words.size(); ++i) {
      auto color = NonnegativeInt(palette.at(i), "palette color");
      if (!color.ok())
        return color.status();
      if (*color > 0x7FFF) {
        return absl::InvalidArgumentError(
            "Graphics preview palette color out of range");
      }
      words[i] = static_cast<uint16_t>(*color);
    }
    override_data.bg_palette_words = words;
  }
  if (meta.contains("display_words") && !meta.at("display_words").is_null()) {
    const auto& display_words = meta.at("display_words");
    if (!display_words.is_object()) {
      return absl::InvalidArgumentError(
          "Graphics preview metadata display_words must be an object");
    }
    for (const auto& [tile_key, word_arr] : display_words.items()) {
      auto tile_id = ParseUint16Key(tile_key);
      if (!tile_id.ok())
        return tile_id.status();
      if (!word_arr.is_array() || word_arr.size() != 4) {
        return absl::InvalidArgumentError(
            "Graphics preview display_words entry must have 4 words");
      }
      std::array<uint16_t, 4> words{};
      for (size_t q = 0; q < 4; ++q) {
        auto word = NonnegativeInt(word_arr.at(q), "display_word");
        if (!word.ok())
          return word.status();
        if (*word > 0xFFFF) {
          return absl::InvalidArgumentError(
              "Graphics preview display_word out of range");
        }
        words[q] = static_cast<uint16_t>(*word);
      }
      override_data.display_words[*tile_id] = words;
    }
  }
  if (meta.contains("animation") && !meta.at("animation").is_null()) {
    const auto& anim = meta.at("animation");
    if (!anim.is_object() || !anim.at("slots").is_array() ||
        !anim.at("frame_payloads").is_array() ||
        anim.at("frame_payloads").empty()) {
      return absl::InvalidArgumentError(
          "Graphics preview metadata animation is malformed");
    }
    std::vector<uint16_t> slots;
    slots.reserve(anim.at("slots").size());
    for (const auto& slot_val : anim.at("slots")) {
      auto slot = NonnegativeInt(slot_val, "animation slot");
      if (!slot.ok())
        return slot.status();
      if (*slot >= 0x400) {
        return absl::InvalidArgumentError(
            "Graphics preview animation slot out of range");
      }
      slots.push_back(static_cast<uint16_t>(*slot));
    }
    const auto hex =
        anim.at("frame_payloads").at(0).at("payload_hex").get<std::string>();
    auto anim_bytes = DecodeHexPayload(hex, slots.size() * 32);
    if (!anim_bytes.ok())
      return anim_bytes.status();
    for (size_t i = 0; i < slots.size(); ++i) {
      auto decoded = zelda3::DecodeGraphicsPreviewTransfer(
          std::span<const uint8_t>(*anim_bytes).subspan(i * 32, 32), 0, 0);
      if (!decoded.ok())
        return decoded.status();
      if (!tiles.emplace(slots[i], decoded->at(0)).second) {
        return absl::InvalidArgumentError(
            "Overlapping graphics preview transfers");
      }
    }
  }
  return absl::OkStatus();
}

inline absl::Status ReadPhysicalPageDisplayWords(
    const nlohmann::json& entries,
    zelda3::OverworldGraphicsDisplayOverrides& areas) {
  if (!entries.is_array())
    return absl::InvalidArgumentError(
        "physical_page_display_words must be an array");
  auto read = [](const nlohmann::json& value, int limit) -> int {
    auto n = NonnegativeInt(value, "physical page display value");
    return n.ok() && *n < limit ? *n : -1;
  };
  auto words = [&](const nlohmann::json& raw, auto& out) {
    if (!raw.is_array() || raw.size() != 4)
      return false;
    for (size_t q = 0; q < 4; ++q) {
      const int value = read(raw[q], 65536);
      if (value < 0)
        return false;
      out[q] = static_cast<uint16_t>(value);
    }
    return true;
  };
  std::set<std::pair<int, int>> targets;
  for (const auto& entry : entries) {
    if (!entry.is_object() || entry.size() != 7 ||
        entry.at("transform") != "mirror_x")
      return absl::InvalidArgumentError("Invalid physical page display rule");
    const int parent = read(entry.at("parent_map"), zelda3::kExpandedMapCount);
    const int page = read(entry.at("page"), zelda3::kExpandedMapCount);
    const int target = read(entry.at("tile16"), 4096);
    const int donor = read(entry.at("donor_tile16"), 4096);
    zelda3::PhysicalPageDisplayRule rule{};
    if (parent < 128 || page < 128 || target < 0 || donor < 0 ||
        !targets.emplace(page, target).second ||
        !words(entry.at("source_words"), rule.source_words) ||
        !words(entry.at("donor_source_words"), rule.donor_source_words)) {
      return absl::InvalidArgumentError(
          "Invalid or duplicate physical page display target or guard");
    }
    rule.donor_tile16 = static_cast<uint16_t>(donor);
    areas[parent].physical_pages[page].emplace(target, rule);
  }
  for (const auto& [parent, area] : areas) {
    for (const auto& [page, rules] : area.physical_pages) {
      for (const auto& [target, rule] : rules) {
        if (targets.contains({page, rule.donor_tile16}) ||
            area.display_words.contains(target) ||
            area.display_words.contains(rule.donor_tile16))
          return absl::InvalidArgumentError(
              "Ambiguous physical page display mapping");
      }
    }
  }
  return absl::OkStatus();
}

}  // namespace graphics_preview_internal

// Explicit project-owned, read-only rendering configuration. Assets resolve
// relative to this file, never by ROM filename or a global area exception.
// Version1 embeds area transfers. Version2 shares SHA256-checked resources and
// sliced transfer profiles, then binds each profile to disjoint parent maps.
inline absl::StatusOr<zelda3::OverworldGraphicsPreview>
LoadOverworldGraphicsPreview(
    const std::string& filename,
    std::vector<std::filesystem::path>* files = nullptr,
    zelda3::OverworldGraphicsDisplayOverrides* display_overrides = nullptr) {
  zelda3::OverworldGraphicsPreview result;
  if (display_overrides)
    display_overrides->clear();
  if (filename.empty())
    return result;
  if (files)
    files->push_back(filename);
  std::ifstream input(filename);
  if (!input)
    return absl::NotFoundError("Cannot open graphics preview: " + filename);
  try {
    // Object keys are identities in version2. The ordinary JSON parser would
    // silently accept the last duplicate resource/profile definition.
    bool duplicate_key = false;
    std::vector<std::set<std::string>> object_keys;
    const auto document = nlohmann::json::parse(
        input,
        [&duplicate_key, &object_keys](int, nlohmann::json::parse_event_t event,
                                       nlohmann::json& parsed) {
          if (event == nlohmann::json::parse_event_t::object_start) {
            object_keys.emplace_back();
          } else if (event == nlohmann::json::parse_event_t::key) {
            if (!object_keys.back().insert(parsed.get<std::string>()).second)
              duplicate_key = true;
          } else if (event == nlohmann::json::parse_event_t::object_end) {
            object_keys.pop_back();
          }
          return true;
        });
    if (duplicate_key) {
      return absl::InvalidArgumentError("Duplicate graphics preview JSON key");
    }
    auto version = graphics_preview_internal::NonnegativeInt(
        document.at("schema_version"), "schema_version");
    if (!version.ok())
      return version.status();
    if (*version == 2) {
      if (document.contains("physical_page_display_words"))
        return absl::InvalidArgumentError(
            "Physical page displays require preview schema 1");
      return graphics_preview_internal::LoadVersion2(document, filename, files);
    }
    if (*version != 1 || !document.at("areas").is_array()) {
      return absl::InvalidArgumentError("Unsupported graphics preview schema");
    }
    zelda3::OverworldGraphicsDisplayOverrides parsed;
    for (const auto& area : document.at("areas")) {
      const auto parent = graphics_preview_internal::NonnegativeInt(
          area.at("parent_map"), "parent_map");
      if (!parent.ok())
        return parent.status();
      if (*parent >= zelda3::kExpandedMapCount || result.contains(*parent)) {
        return absl::InvalidArgumentError(
            "Invalid or duplicate graphics preview parent_map");
      }
      const int base = area.at("bg_character_base_word").get<int>();
      auto& tiles = result[*parent];
      if (!area.at("transfers").is_array() || area.at("transfers").empty()) {
        return absl::InvalidArgumentError("Graphics preview needs transfers");
      }
      for (const auto& transfer : area.at("transfers")) {
        if (transfer.at("format").get<std::string>() != "snes4bpp") {
          return absl::InvalidArgumentError(
              "Graphics preview format must be snes4bpp");
        }
        const int count = transfer.at("byte_count").get<int>();
        if (count <= 0 || count > 0x8000 || count % 32 != 0) {
          return absl::InvalidArgumentError(
              "Invalid graphics preview byte_count");
        }
        const auto path = std::filesystem::path(filename).parent_path() /
                          transfer.at("path").get<std::string>();
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec)
          return absl::NotFoundError("Missing graphics preview asset: " +
                                     path.string());
        int source_offset = 0;
        if (transfer.contains("source_offset")) {
          auto offset = graphics_preview_internal::NonnegativeInt(
              transfer.at("source_offset"), "source_offset");
          if (!offset.ok())
            return offset.status();
          source_offset = *offset;
          if (source_offset % 32 != 0 ||
              static_cast<size_t>(source_offset) > size ||
              static_cast<size_t>(count) > size - source_offset) {
            return absl::InvalidArgumentError(
                "Invalid graphics preview resource slice");
          }
        } else if (size != static_cast<size_t>(count)) {
          return absl::InvalidArgumentError(
              "Graphics preview asset has wrong byte count: " + path.string());
        }
        std::vector<uint8_t> bytes(count);
        std::ifstream asset(path, std::ios::binary);
        if (source_offset > 0) {
          asset.seekg(source_offset, std::ios::beg);
        }
        if (!asset.read(reinterpret_cast<char*>(bytes.data()), count)) {
          return absl::DataLossError("Cannot read graphics preview asset: " +
                                     path.string());
        }
        if (files)
          files->push_back(path);
        auto decoded = zelda3::DecodeGraphicsPreviewTransfer(
            bytes, transfer.at("vram_word_address").get<int>(), base);
        if (!decoded.ok())
          return decoded.status();
        for (const auto& [id, pixels] : *decoded) {
          if (!tiles.emplace(id, pixels).second) {
            return absl::InvalidArgumentError(
                "Overlapping graphics preview transfers");
          }
        }
      }
      if (area.contains("metadata_path") &&
          !area.at("metadata_path").is_null()) {
        const auto rel = area.at("metadata_path").get<std::string>();
        if (!rel.empty()) {
          const auto meta_path =
              std::filesystem::path(filename).parent_path() / rel;
          zelda3::AreaGraphicsDisplayOverride override_data;
          auto meta_status =
              graphics_preview_internal::ApplyAreaPreviewMetadata(
                  meta_path, files, tiles, override_data);
          if (!meta_status.ok())
            return meta_status;
          if (!override_data.empty()) {
            parsed[*parent] = std::move(override_data);
          }
        }
      }
    }
    if (document.contains("physical_page_display_words")) {
      auto status = graphics_preview_internal::ReadPhysicalPageDisplayWords(
          document.at("physical_page_display_words"), parsed);
      if (!status.ok())
        return status;
    }
    if (display_overrides)
      *display_overrides = std::move(parsed);
  } catch (const nlohmann::json::exception& e) {
    return absl::InvalidArgumentError(
        std::string("Invalid graphics preview: ") + e.what());
  }
  return result;
}

struct OverworldGraphicsPreviewAssetRef {
  std::filesystem::path path;
  std::vector<int> parent_maps;
  std::filesystem::path metadata_path;
};

// Lists referenced planar transfer asset files, their associated parent maps,
// and optional area metadata JSON paths from an overworld graphics preview
// manifest (schema version 1 or 2).
inline absl::StatusOr<std::vector<OverworldGraphicsPreviewAssetRef>>
ListOverworldGraphicsPreviewAssets(const std::string& filename) {
  std::vector<OverworldGraphicsPreviewAssetRef> refs;
  if (filename.empty()) {
    return refs;
  }
  std::ifstream input(filename);
  if (!input) {
    return absl::NotFoundError("Cannot open graphics preview: " + filename);
  }
  try {
    const auto document = nlohmann::json::parse(input);
    if (!document.is_object()) {
      return absl::InvalidArgumentError(
          "Graphics preview manifest must be a JSON object");
    }
    auto version = graphics_preview_internal::NonnegativeInt(
        document.at("schema_version"), "schema_version");
    if (!version.ok()) {
      return version.status();
    }

    const std::filesystem::path base_dir =
        std::filesystem::path(filename).parent_path();
    struct AggregatedRef {
      std::filesystem::path path;
      std::set<int> parent_maps;
      std::filesystem::path metadata_path;
    };
    std::map<std::string, AggregatedRef> by_path;
    const auto add_ref = [&](const std::filesystem::path& raw_path,
                             const std::vector<int>& maps,
                             const std::filesystem::path& meta_path) {
      const std::filesystem::path norm = raw_path.lexically_normal();
      auto& entry = by_path[norm.string()];
      if (entry.path.empty()) {
        entry.path = norm;
      }
      for (int m : maps) {
        entry.parent_maps.insert(m);
      }
      if (entry.metadata_path.empty() && !meta_path.empty()) {
        entry.metadata_path = meta_path.lexically_normal();
      }
    };

    if (*version == 1) {
      if (!document.at("areas").is_array()) {
        return absl::InvalidArgumentError(
            "Unsupported graphics preview schema");
      }
      for (const auto& area : document.at("areas")) {
        auto parent = graphics_preview_internal::NonnegativeInt(
            area.at("parent_map"), "parent_map");
        if (!parent.ok()) {
          return parent.status();
        }
        std::filesystem::path meta_path;
        if (area.contains("metadata_path") &&
            !area.at("metadata_path").is_null()) {
          const auto rel = area.at("metadata_path").get<std::string>();
          if (!rel.empty()) {
            meta_path = (base_dir / rel).lexically_normal();
          }
        }
        if (!area.at("transfers").is_array()) {
          return absl::InvalidArgumentError("Graphics preview needs transfers");
        }
        for (const auto& transfer : area.at("transfers")) {
          const auto asset_rel = transfer.at("path").get<std::string>();
          if (!asset_rel.empty()) {
            add_ref(base_dir / asset_rel, {*parent}, meta_path);
          }
        }
      }
    } else if (*version == 2) {
      if (!document.at("resources").is_object() ||
          !document.at("profiles").is_object() ||
          !document.at("bindings").is_array()) {
        return absl::InvalidArgumentError("Invalid graphics preview catalog");
      }
      std::map<std::string, std::filesystem::path> resource_paths;
      for (const auto& [id, resource] : document.at("resources").items()) {
        const auto rel = resource.at("path").get<std::string>();
        if (!rel.empty()) {
          resource_paths[id] = (base_dir / rel).lexically_normal();
        }
      }
      std::map<std::string, std::vector<std::string>> profile_resources;
      for (const auto& [id, profile] : document.at("profiles").items()) {
        if (!profile.at("transfers").is_array()) {
          return absl::InvalidArgumentError(
              "Graphics preview profile needs transfers");
        }
        auto& res_ids = profile_resources[id];
        for (const auto& transfer : profile.at("transfers")) {
          res_ids.push_back(transfer.at("resource_id").get<std::string>());
        }
      }
      for (const auto& binding : document.at("bindings")) {
        const auto profile_id = binding.at("profile_id").get<std::string>();
        if (!binding.at("parent_maps").is_array()) {
          return absl::InvalidArgumentError(
              "Graphics preview binding needs parent_maps");
        }
        std::vector<int> maps;
        for (const auto& value : binding.at("parent_maps")) {
          auto parent =
              graphics_preview_internal::NonnegativeInt(value, "parent_map");
          if (!parent.ok()) {
            return parent.status();
          }
          maps.push_back(*parent);
        }
        const auto prof_it = profile_resources.find(profile_id);
        if (prof_it == profile_resources.end()) {
          return absl::InvalidArgumentError(
              "Unknown graphics preview profile: " + profile_id);
        }
        for (const auto& res_id : prof_it->second) {
          const auto res_it = resource_paths.find(res_id);
          if (res_it == resource_paths.end()) {
            return absl::InvalidArgumentError(
                "Unknown graphics preview resource: " + res_id);
          }
          add_ref(res_it->second, maps, {});
        }
      }
    } else {
      return absl::InvalidArgumentError("Unsupported graphics preview schema");
    }

    refs.reserve(by_path.size());
    for (auto& [key, entry] : by_path) {
      OverworldGraphicsPreviewAssetRef ref;
      ref.path = std::move(entry.path);
      ref.parent_maps.assign(entry.parent_maps.begin(),
                             entry.parent_maps.end());
      ref.metadata_path = std::move(entry.metadata_path);
      refs.push_back(std::move(ref));
    }
    std::sort(refs.begin(), refs.end(),
              [](const OverworldGraphicsPreviewAssetRef& a,
                 const OverworldGraphicsPreviewAssetRef& b) {
                return a.path.string() < b.path.string();
              });
  } catch (const nlohmann::json::exception& e) {
    return absl::InvalidArgumentError(
        std::string("Invalid graphics preview: ") + e.what());
  }
  return refs;
}

}  // namespace yaze::core
#endif
