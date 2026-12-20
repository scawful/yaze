#pragma once
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "core/project.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
struct RegionalPreset {
  std::string name;
  bool enemies = false;
  int source_map = 0;
  int world = -1;
  std::array<int, 8> sheets{};
  int animated_gfx = -1;  // Legacy presets leave animation unchanged.
  int main_palette = 0, area_palette = 0, backdrop = 0;
  std::array<int, 3> sprite_graphics{}, sprite_palettes{};
};

// Shared by the two preset lists. Editing a library never edits a map.
class RegionalPresets {
  using Json = nlohmann::json;
  using Entries = std::vector<RegionalPreset>;
  using Bytes = std::optional<std::string>;
  static constexpr size_t kLimit = 1024 * 1024;

 public:
  const Entries& entries() const { return entries_; }
  absl::Status Load(const std::string& project_filepath) {
    if (project_filepath == project_ && loaded_)
      return absl::OkStatus();
    entries_.clear();
    loaded_ = false;
    project_ = project_filepath;
    saved_.reset();
    if (project_.empty())
      return absl::FailedPreconditionError("Open a project to use presets");
    std::filesystem::path p(project_);
    path_ = (p.extension() == ".yazeproj" ? p : p.parent_path()) /
            "overworld_regional_presets.json";
    auto status = Read(saved_);
    if (!status.ok())
      return status;
    if (saved_) {
      const auto doc = Json::parse(*saved_, nullptr, false);
      if (!doc.is_object() || !doc.contains("version") || doc["version"] != 1 ||
          !doc.contains("sets") || !doc["sets"].is_array() ||
          doc["sets"].size() > 512)
        return absl::DataLossError("Invalid regional preset library");
      Entries parsed;
      for (const auto& row : doc["sets"]) {
        RegionalPreset v;
        if (!Decode(row, v) || Find(parsed, v.name, v.enemies) != parsed.end())
          return absl::DataLossError("Invalid or duplicate regional preset");
        parsed.push_back(v);
      }
      entries_ = std::move(parsed);
    }
    loaded_ = true;
    return absl::OkStatus();
  }
  absl::Status Save(const RegionalPreset& item, bool replace) {
    if (!loaded_)
      return absl::FailedPreconditionError("Load a project first");
    RegionalPreset v;
    if (!Decode(Encode(item), v))
      return absl::InvalidArgumentError("Invalid name or preset values");
    Entries next = entries_;
    auto it = Find(next, v.name, v.enemies);
    if (it == next.end()) {
      if (next.size() >= 512)
        return absl::ResourceExhaustedError("Preset library full");
      next.push_back(v);
    } else if (replace)
      *it = v;
    else
      return absl::AlreadyExistsError("Preset already exists");
    return Commit(next);
  }
  absl::Status Rename(const std::string& old_name, bool enemy,
                      const std::string& name) {
    if (!loaded_)
      return absl::FailedPreconditionError("Load a project first");
    Entries next = entries_;
    auto it = Find(next, old_name, enemy);
    if (it == next.end())
      return absl::NotFoundError("Preset not found");
    if (Find(next, name, enemy) != next.end())
      return absl::AlreadyExistsError("Name in use");
    it->name = name;
    RegionalPreset check;
    if (!Decode(Encode(*it), check))
      return absl::InvalidArgumentError("Invalid preset name");
    return Commit(next);
  }
  absl::Status Remove(const std::string& name, bool enemies) {
    if (!loaded_)
      return absl::FailedPreconditionError("Load a project first");
    Entries next = entries_;
    auto it = Find(next, name, enemies);
    if (it == next.end())
      return absl::NotFoundError("Preset not found");
    next.erase(it);
    return Commit(next);
  }

 private:
  static Entries::iterator Find(Entries& list, const std::string& name,
                                bool enemy) {
    return std::find_if(list.begin(), list.end(), [&](const RegionalPreset& v) {
      return v.enemies == enemy && v.name == name;
    });
  }
  static Json Encode(const RegionalPreset& v) {
    Json j = {{"name", v.name},
              {"kind", v.enemies ? "enemies" : "background"},
              {"source", v.source_map},
              {"world", v.world}};
    if (v.enemies) {
      j["graphics"] = v.sprite_graphics;
      j["palettes"] = v.sprite_palettes;
    } else {
      j["sheets"] = v.sheets;
      if (v.animated_gfx >= 0)
        j["animated_gfx"] = v.animated_gfx;
      j["main"] = v.main_palette;
      j["area"] = v.area_palette;
      j["backdrop"] = v.backdrop;
    }
    return j;
  }
  static bool Decode(const Json& j, RegionalPreset& v) {
    if (!j.is_object() || !j.contains("name") || !j["name"].is_string() ||
        !j.contains("kind") ||
        (j["kind"] != "enemies" && j["kind"] != "background"))
      return false;
    v.name = j["name"].get<std::string>();
    if (v.name.size() > 96 || absl::StripAsciiWhitespace(v.name).empty() ||
        v.name.find("##") != std::string::npos ||
        std::any_of(v.name.begin(), v.name.end(),
                    [](unsigned char c) { return c < 32; }))
      return false;
    v.enemies = j["kind"] == "enemies";
    const auto number = [](const Json& n, int& dest, int lo, int hi) {
      if (!n.is_number_integer() || n < lo || n > hi)
        return false;
      dest = n.get<int>();
      return true;
    };
    const auto field = [&](const char* key, int& d, int lo, int hi) {
      return j.contains(key) && number(j[key], d, lo, hi);
    };
    const auto array = [&](const char* key, auto& ids) {
      if (!j.contains(key) || !j[key].is_array() || j[key].size() != ids.size())
        return false;
      for (size_t i = 0; i < ids.size(); ++i)
        if (!number(j[key][i], ids[i], 0, 255))
          return false;
      return true;
    };
    if (!field("source", v.source_map, 0, 255) ||
        !field("world", v.world, -1, 4))
      return false;
    if (v.enemies)
      return array("graphics", v.sprite_graphics) &&
             array("palettes", v.sprite_palettes);
    v.animated_gfx = -1;
    if (j.contains("animated_gfx") &&
        !field("animated_gfx", v.animated_gfx, 0, 255))
      return false;
    return array("sheets", v.sheets) && field("main", v.main_palette, 0, 255) &&
           field("area", v.area_palette, 0, 255) &&
           field("backdrop", v.backdrop, 0, 65535);
  }
  absl::Status Read(Bytes& data) const {
    std::error_code ec;
    data.reset();
    if (!std::filesystem::exists(path_, ec) && !ec)
      return absl::OkStatus();
    if (ec || !std::filesystem::is_regular_file(path_, ec) || ec)
      return absl::FailedPreconditionError("Cannot access regional presets");
    const auto size = std::filesystem::file_size(path_, ec);
    if (ec || size > kLimit)
      return absl::DataLossError("Unreadable or oversized regional presets");
    std::ifstream in(path_, std::ios::binary);
    std::string bytes(size, ' ');
    if (!in.read(bytes.data(), size) ||
        in.peek() != std::char_traits<char>::eof() || in.bad())
      return absl::DataLossError("Cannot read regional presets");
    data = std::move(bytes);
    return absl::OkStatus();
  }
  absl::Status Commit(Entries& next) {
    Bytes now;
    auto status = Read(now);
    if (!status.ok())
      return status;
    if (now != saved_) {
      loaded_ = false;
      return absl::AbortedError(
          "Preset library changed on disk. Reload before saving.");
    }
    Json doc = {{"version", 1}, {"sets", Json::array()}};
    for (const auto& entry : next)
      doc["sets"].push_back(Encode(entry));
    auto bytes = doc.dump(2) + '\n';
    if (bytes.size() > kLimit)
      return absl::ResourceExhaustedError("Preset library full");
    status = project::WriteProjectFileAtomically(path_.string(), bytes,
                                                 now.has_value());
    if (status.ok()) {
      entries_.swap(next);
      saved_ = std::move(bytes);
    }
    return status;
  }
  std::string project_;
  std::filesystem::path path_;
  Entries entries_;
  Bytes saved_;
  bool loaded_ = false;
};
}  // namespace yaze::editor
