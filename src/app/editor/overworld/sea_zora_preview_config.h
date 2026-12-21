#ifndef YAZE_APP_EDITOR_OVERWORLD_SEA_ZORA_PREVIEW_CONFIG_H_
#define YAZE_APP_EDITOR_OVERWORLD_SEA_ZORA_PREVIEW_CONFIG_H_

// Read-only view of the project graphics-preview config (the same JSON the
// editor already loads) that keeps what OverworldMap drops: where each
// resident character lives on disk and which characters animate over how many
// project frames. Lets the inspector resolve resident origin and animation
// without the Project Graphics Source panel being open. Never writes.

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace yaze::editor::sea_zora {

struct PreviewTransfer {
  std::string path;  // as written in the config (relative to the config)
  size_t source_offset = 0;
  size_t byte_count = 0;
  int first_character = 0;
};

struct PreviewAnimation {
  int frame_count = 0;
  // character -> true when its 32 bytes differ in at least one frame.
  std::map<uint16_t, bool> characters;
  // character -> per-frame 32-byte hex digest strings (for signatures).
  std::map<uint16_t, std::vector<std::string>> frame_bytes;
  std::string metadata_path;
  std::map<uint16_t, size_t> slot_index;
};

struct PreviewConfigInfo {
  bool loaded = false;
  std::string error;  // why it is unavailable
  std::string config_path;
  int parent_map = -1;
  std::vector<PreviewTransfer> transfers;
  PreviewAnimation animation;
  std::filesystem::path metadata_file;
};

inline PreviewConfigInfo ReadPreviewConfig(const std::string& config_path,
                                           int parent_map) {
  PreviewConfigInfo out;
  out.config_path = config_path;
  out.parent_map = parent_map;
  if (config_path.empty()) {
    out.error = "No project graphics-preview config is bound.";
    return out;
  }
  try {
    std::ifstream in(config_path);
    if (!in) {
      out.error = "Cannot read graphics-preview config: " + config_path;
      return out;
    }
    const auto doc = nlohmann::json::parse(in);
    if (!doc.contains("areas") || !doc.at("areas").is_array()) {
      out.error = "Graphics-preview config has no areas.";
      return out;
    }
    for (const auto& area : doc.at("areas")) {
      if (area.value("parent_map", -1) != parent_map)
        continue;
      const int base = area.at("bg_character_base_word").get<int>();
      for (const auto& t : area.at("transfers")) {
        PreviewTransfer tr;
        tr.path = t.at("path").get<std::string>();
        tr.source_offset = t.value("source_offset", 0);
        tr.byte_count = t.at("byte_count").get<size_t>();
        tr.first_character = (t.at("vram_word_address").get<int>() - base) / 16;
        out.transfers.push_back(std::move(tr));
      }
      if (area.contains("metadata_path") && !area["metadata_path"].is_null()) {
        const auto rel = area["metadata_path"].get<std::string>();
        if (!rel.empty()) {
          const auto meta_path =
              std::filesystem::path(config_path).parent_path() / rel;
          out.metadata_file = meta_path;
          std::ifstream mi(meta_path);
          if (!mi) {
            out.error = "Cannot read preview metadata: " + meta_path.string();
            return out;
          }
          const auto meta = nlohmann::json::parse(mi);
          if (meta.contains("animation") && !meta["animation"].is_null()) {
            const auto& anim = meta["animation"];
            const auto& slots = anim.at("slots");
            const auto& frames = anim.at("frame_payloads");
            if (!slots.is_array() || slots.empty() || slots.size() > 1024 ||
                !frames.is_array() || frames.empty() ||
                (anim.contains("frame_count") &&
                 anim["frame_count"] != frames.size())) {
              out.error = "Invalid animation slots or frame count.";
              return out;
            }
            std::vector<std::string> payloads;
            for (const auto& frame : frames) {
              auto hex = frame.at("payload_hex").get<std::string>();
              if (hex.size() != slots.size() * 64 ||
                  hex.find_first_not_of("0123456789abcdefABCDEF") !=
                      std::string::npos ||
                  (frame.contains("byte_count") &&
                   frame["byte_count"] != slots.size() * 32)) {
                out.error = "Invalid animation frame payload.";
                return out;
              }
              for (char& c : hex)
                if (c >= 'A' && c <= 'F')
                  c += 'a' - 'A';
              payloads.push_back(std::move(hex));
            }
            out.animation.metadata_path = rel;
            out.animation.frame_count = static_cast<int>(frames.size());
            for (size_t i = 0; i < slots.size(); ++i) {
              if (!slots[i].is_number_integer() || slots[i] < 0 ||
                  slots[i] >= 1024) {
                out.error = "Invalid animation character.";
                return out;
              }
              const auto ch = static_cast<uint16_t>(slots[i].get<int>());
              if (!out.animation.slot_index.emplace(ch, i).second) {
                out.error = "Duplicate animation character.";
                return out;
              }
              for (const auto& t : out.transfers) {
                if (ch >= t.first_character &&
                    static_cast<size_t>(ch - t.first_character) <
                        t.byte_count / 32) {
                  out.error = "Animation overlaps a static transfer.";
                  return out;
                }
              }
              std::vector<std::string> per_frame;
              for (const auto& hex : payloads)
                per_frame.push_back(hex.substr(i * 64, 64));
              bool differs = false;
              for (const auto& s : per_frame)
                if (s != per_frame.front())
                  differs = true;
              out.animation.characters[ch] = differs;
              out.animation.frame_bytes[ch] = std::move(per_frame);
            }
          }
        }
      }
      out.loaded = true;
      return out;
    }
    out.error = "Config has no area for parent map $" +
                std::to_string(parent_map) + " (decimal).";
  } catch (const std::exception& e) {
    out.error = std::string("Invalid graphics-preview config: ") + e.what();
  }
  return out;
}

}  // namespace yaze::editor::sea_zora

#endif  // YAZE_APP_EDITOR_OVERWORLD_SEA_ZORA_PREVIEW_CONFIG_H_
