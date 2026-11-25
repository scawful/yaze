#include "core/palette_preset_library.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <system_error>

#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr size_t kMaxPresetJsonBytes = 2 * 1024 * 1024;

std::string ToLower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

std::string Slugify(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool prev_dash = false;
  for (unsigned char c : text) {
    if (std::isalnum(c)) {
      out.push_back(static_cast<char>(std::tolower(c)));
      prev_dash = false;
    } else if (!prev_dash && !out.empty()) {
      out.push_back('_');
      prev_dash = true;
    }
  }
  while (!out.empty() && out.back() == '_') {
    out.pop_back();
  }
  if (out.empty()) {
    out = "preset";
  }
  return out;
}

bool IsSafeRelativePath(const fs::path& rel) {
  if (rel.empty() || rel.is_absolute()) {
    return false;
  }
  for (const auto& part : rel) {
    const auto s = part.string();
    if (s == ".." || s.find('\0') != std::string::npos) {
      return false;
    }
  }
  return true;
}

bool ContainsInsensitive(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  return ToLower(haystack).find(ToLower(needle)) != std::string::npos;
}

std::string InferZoneFromSubdir(const fs::path& relative_pal) {
  const auto parent = relative_pal.parent_path();
  if (parent.empty() || parent == ".") {
    return "Custom";
  }
  const std::string top = parent.begin()->string();
  const std::string lower = ToLower(top);
  for (const char* zone : kDefaultPalettePresetZones) {
    if (lower == ToLower(zone)) {
      return zone;
    }
  }
  return top;
}

std::string NormalizeRelativePosix(const fs::path& rel) {
  std::string result = rel.generic_string();
  while (result.size() >= 2 && result[0] == '.' && result[1] == '/') {
    result.erase(0, 2);
  }
  return result;
}

}  // namespace

absl::StatusOr<std::vector<uint16_t>> ReadBgr555PalFile(
    const std::filesystem::path& pal_path) {
  std::error_code ec;
  if (!fs::is_regular_file(pal_path, ec) || ec) {
    return absl::NotFoundError("Palette file not found: " + pal_path.string());
  }
  const auto size = fs::file_size(pal_path, ec);
  if (ec || size < 2 || size > 512 || (size % 2) != 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "BGR555 palette file must be 2..512 even bytes (got %llu): %s",
        static_cast<unsigned long long>(size), pal_path.string()));
  }
  std::ifstream input(pal_path, std::ios::binary);
  if (!input) {
    return absl::PermissionDeniedError("Cannot read palette file: " +
                                       pal_path.string());
  }
  std::vector<uint8_t> raw(static_cast<size_t>(size));
  if (!input.read(reinterpret_cast<char*>(raw.data()),
                  static_cast<std::streamsize>(raw.size()))) {
    return absl::DataLossError("Incomplete read of palette file: " +
                               pal_path.string());
  }
  std::vector<uint16_t> words;
  words.reserve(raw.size() / 2);
  for (size_t i = 0; i < raw.size(); i += 2) {
    words.push_back(
        static_cast<uint16_t>((raw[i] | (raw[i + 1] << 8)) & 0x7FFF));
  }
  return words;
}

absl::Status WriteBgr555PalFile(const std::filesystem::path& pal_path,
                                const std::vector<uint16_t>& colors) {
  if (colors.empty() || colors.size() > 256) {
    return absl::InvalidArgumentError(
        "BGR555 palette must contain 1..256 colors");
  }
  if (!pal_path.parent_path().empty()) {
    std::error_code ec;
    fs::create_directories(pal_path.parent_path(), ec);
    if (ec) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Failed to create palette directory %s: %s",
                          pal_path.parent_path().string(), ec.message()));
    }
  }
  std::vector<uint8_t> raw(colors.size() * 2, 0);
  for (size_t i = 0; i < colors.size(); ++i) {
    const uint16_t word = colors[i] & 0x7FFF;
    raw[i * 2] = static_cast<uint8_t>(word & 0xFF);
    raw[i * 2 + 1] = static_cast<uint8_t>((word >> 8) & 0xFF);
  }
  std::ofstream out(pal_path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return absl::PermissionDeniedError("Cannot write palette file: " +
                                       pal_path.string());
  }
  out.write(reinterpret_cast<const char*>(raw.data()),
            static_cast<std::streamsize>(raw.size()));
  out.flush();
  if (!out) {
    return absl::DataLossError("Failed writing palette file: " +
                               pal_path.string());
  }
  return absl::OkStatus();
}

std::filesystem::path PalettePresetLibrary::DefaultDirectoryForProject(
    const std::filesystem::path& project_root) {
  if (project_root.empty()) {
    return {};
  }
  return project_root / "Data" / "palettes" / "presets";
}

std::filesystem::path PalettePresetLibrary::DefaultDirectoryForCodeFolder(
    const std::filesystem::path& code_root) {
  if (code_root.empty()) {
    return {};
  }
  return code_root / "Data" / "graphics" / "palette_presets";
}

std::vector<std::filesystem::path>
PalettePresetLibrary::CandidateDirectoriesForProject(
    const std::filesystem::path& project_root,
    const std::filesystem::path& code_root) {
  std::vector<std::filesystem::path> dirs;
  auto append_unique = [&](const fs::path& dir) {
    if (dir.empty()) {
      return;
    }
    const std::string normalized = dir.lexically_normal().generic_string();
    for (const auto& existing : dirs) {
      if (existing.lexically_normal().generic_string() == normalized) {
        return;
      }
    }
    dirs.push_back(dir);
  };
  if (!project_root.empty()) {
    append_unique(DefaultDirectoryForProject(project_root));
    append_unique(project_root / "assets" / "palettes" / "presets");
  }
  if (!code_root.empty()) {
    append_unique(DefaultDirectoryForCodeFolder(code_root));
  }
  return dirs;
}

absl::StatusOr<PalettePresetLibrary> PalettePresetLibrary::LoadFromDirectories(
    const std::vector<std::filesystem::path>& dirs) {
  PalettePresetLibrary merged;
  std::set<std::string> seen_ids;
  for (const auto& dir : dirs) {
    if (dir.empty()) {
      continue;
    }
    auto loaded = LoadFromDirectory(dir);
    if (!loaded.ok()) {
      return loaded.status();
    }
    for (auto& entry : loaded->entries_) {
      if (seen_ids.insert(entry.id).second) {
        merged.entries_.push_back(std::move(entry));
      }
    }
  }
  return merged;
}

absl::StatusOr<PalettePresetLibrary> PalettePresetLibrary::LoadFromDirectory(
    const std::filesystem::path& dir) {
  PalettePresetLibrary library;
  if (dir.empty()) {
    return library;
  }
  std::error_code ec;
  if (!fs::exists(dir, ec) || ec) {
    return library;
  }
  if (!fs::is_directory(dir, ec) || ec) {
    return absl::InvalidArgumentError(
        "Palette preset path is not a directory: " + dir.string());
  }

  std::set<std::string> indexed_pal_files;
  std::set<std::string> seen_ids;

  const fs::path index_path = dir / "presets.json";
  if (fs::is_regular_file(index_path, ec) && !ec) {
    const auto sz = fs::file_size(index_path, ec);
    if (ec || sz > kMaxPresetJsonBytes) {
      return absl::ResourceExhaustedError(
          "presets.json exceeds 2 MiB safety limit");
    }
    std::ifstream in(index_path);
    if (!in) {
      return absl::PermissionDeniedError("Cannot read " + index_path.string());
    }
    json doc;
    try {
      in >> doc;
    } catch (const std::exception& e) {
      return absl::InvalidArgumentError(std::string("Invalid presets.json: ") +
                                        e.what());
    }
    if (!doc.is_object() || !doc.contains("presets") ||
        !doc["presets"].is_array()) {
      return absl::InvalidArgumentError(
          "presets.json must contain a 'presets' array");
    }
    for (const auto& item : doc["presets"]) {
      if (!item.is_object()) {
        continue;
      }
      PalettePresetEntry entry;
      entry.id = item.value("id", "");
      entry.name = item.value("name", "");
      entry.zone = item.value("zone", "Custom");
      entry.group = item.value("group", "");
      entry.pal_file = item.value("pal_file", "");
      entry.notes = item.value("notes", "");
      if (item.contains("bgr555_words") && item["bgr555_words"].is_array()) {
        for (const auto& word : item["bgr555_words"]) {
          if (word.is_number_integer()) {
            entry.bgr555_colors.push_back(
                static_cast<uint16_t>(word.get<int>() & 0x7FFF));
          }
        }
      }
      if (!entry.pal_file.empty()) {
        const fs::path rel(entry.pal_file);
        if (!IsSafeRelativePath(rel)) {
          return absl::InvalidArgumentError(
              "Unsafe relative pal_file in presets.json: " + entry.pal_file);
        }
        const fs::path abs_pal = dir / rel;
        if (fs::is_regular_file(abs_pal, ec) && !ec) {
          auto loaded_words = ReadBgr555PalFile(abs_pal);
          if (!loaded_words.ok()) {
            return loaded_words.status();
          }
          entry.bgr555_colors = std::move(*loaded_words);
        }
        indexed_pal_files.insert(NormalizeRelativePosix(rel));
      }
      if (entry.name.empty() && !entry.id.empty()) {
        entry.name = entry.id;
      }
      if (entry.id.empty() && !entry.name.empty()) {
        entry.id = Slugify(entry.name);
      }
      if (!entry.id.empty() && !entry.bgr555_colors.empty() &&
          seen_ids.insert(entry.id).second) {
        library.entries_.push_back(std::move(entry));
      }
    }
  }

  // Discover any standalone .pal files under dir or dir/<Zone>/*.pal.
  std::vector<fs::path> discovered_pals;
  for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end;
       it.increment(ec)) {
    if (it.depth() > 2) {
      it.disable_recursion_pending();
      continue;
    }
    if (!it->is_regular_file(ec)) {
      continue;
    }
    if (ToLower(it->path().extension().string()) == ".pal") {
      discovered_pals.push_back(it->path());
    }
  }
  std::sort(discovered_pals.begin(), discovered_pals.end());

  for (const auto& pal_path : discovered_pals) {
    const fs::path rel = fs::relative(pal_path, dir, ec);
    if (ec || !IsSafeRelativePath(rel)) {
      continue;
    }
    const std::string rel_str = NormalizeRelativePosix(rel);
    if (indexed_pal_files.contains(rel_str)) {
      continue;
    }
    auto words = ReadBgr555PalFile(pal_path);
    if (!words.ok()) {
      continue;
    }
    PalettePresetEntry entry;
    entry.zone = InferZoneFromSubdir(rel);
    entry.name = pal_path.stem().string();
    std::string base_id = Slugify(entry.zone + "_" + entry.name);
    entry.id = base_id;
    int suffix = 2;
    while (seen_ids.contains(entry.id)) {
      entry.id = absl::StrFormat("%s_%d", base_id, suffix++);
    }
    seen_ids.insert(entry.id);
    entry.pal_file = rel_str;
    entry.bgr555_colors = std::move(*words);
    library.entries_.push_back(std::move(entry));
  }

  return library;
}

absl::Status PalettePresetLibrary::SaveToDirectory(
    const std::filesystem::path& dir) const {
  if (dir.empty()) {
    return absl::InvalidArgumentError("Preset directory path is required");
  }
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Failed to create palette preset directory %s: %s",
                        dir.string(), ec.message()));
  }

  json presets_array = json::array();
  for (const auto& entry : entries_) {
    if (entry.id.empty() || entry.bgr555_colors.empty()) {
      return absl::InvalidArgumentError(
          "Palette preset entries require an id and at least one color");
    }
    std::string pal_rel_str = entry.pal_file;
    if (pal_rel_str.empty()) {
      const std::string zone_slug =
          Slugify(entry.zone.empty() ? "custom" : entry.zone);
      pal_rel_str = zone_slug + "/" + Slugify(entry.id) + ".pal";
    }
    const fs::path pal_rel(pal_rel_str);
    if (!IsSafeRelativePath(pal_rel)) {
      return absl::InvalidArgumentError("Unsafe preset .pal relative path: " +
                                        pal_rel_str);
    }
    RETURN_IF_ERROR(WriteBgr555PalFile(dir / pal_rel, entry.bgr555_colors));

    json words_json = json::array();
    for (uint16_t w : entry.bgr555_colors) {
      words_json.push_back(static_cast<int>(w & 0x7FFF));
    }
    presets_array.push_back({
        {"id", entry.id},
        {"name", entry.name.empty() ? entry.id : entry.name},
        {"zone", entry.zone.empty() ? "Custom" : entry.zone},
        {"group", entry.group},
        {"pal_file", NormalizeRelativePosix(pal_rel)},
        {"notes", entry.notes},
        {"bgr555_words", std::move(words_json)},
    });
  }

  json doc = {
      {"schema_version", 1},
      {"presets", std::move(presets_array)},
  };
  const fs::path index_path = dir / "presets.json";
  std::ofstream out(index_path, std::ios::trunc);
  if (!out) {
    return absl::PermissionDeniedError("Cannot write " + index_path.string());
  }
  out << doc.dump(2) << '\n';
  out.flush();
  if (!out) {
    return absl::DataLossError("Failed writing " + index_path.string());
  }
  return absl::OkStatus();
}

absl::Status PalettePresetLibrary::SavePreset(const std::filesystem::path& dir,
                                              PalettePresetEntry entry) {
  if (entry.bgr555_colors.empty() || entry.bgr555_colors.size() > 256) {
    return absl::InvalidArgumentError(
        "Preset must contain between 1 and 256 BGR555 colors");
  }
  if (entry.zone.empty()) {
    entry.zone = "Custom";
  }
  if (entry.name.empty() && entry.id.empty()) {
    return absl::InvalidArgumentError("Preset name or id is required");
  }
  if (entry.name.empty()) {
    entry.name = entry.id;
  }
  if (entry.id.empty()) {
    entry.id = Slugify(entry.zone + "_" + entry.name);
  }
  if (entry.pal_file.empty()) {
    entry.pal_file = Slugify(entry.zone) + "/" + Slugify(entry.id) + ".pal";
  }

  bool replaced = false;
  for (auto& existing : entries_) {
    if (existing.id == entry.id) {
      existing = std::move(entry);
      replaced = true;
      break;
    }
  }
  if (!replaced) {
    entries_.push_back(std::move(entry));
  }
  return SaveToDirectory(dir);
}

absl::Status PalettePresetLibrary::RemovePreset(
    const std::filesystem::path& dir, std::string_view id) {
  const auto it =
      std::find_if(entries_.begin(), entries_.end(),
                   [&](const PalettePresetEntry& e) { return e.id == id; });
  if (it == entries_.end()) {
    return absl::NotFoundError("Palette preset not found: " + std::string(id));
  }
  entries_.erase(it);
  return SaveToDirectory(dir);
}

std::vector<const PalettePresetEntry*> PalettePresetLibrary::Filter(
    std::string_view zone, std::string_view query) const {
  std::vector<const PalettePresetEntry*> out;
  const std::string lower_zone = ToLower(zone);
  const bool match_all_zones = lower_zone.empty() || lower_zone == "all";
  for (const auto& entry : entries_) {
    if (!match_all_zones && ToLower(entry.zone) != lower_zone) {
      continue;
    }
    if (!query.empty() && !ContainsInsensitive(entry.name, query) &&
        !ContainsInsensitive(entry.zone, query) &&
        !ContainsInsensitive(entry.group, query) &&
        !ContainsInsensitive(entry.notes, query) &&
        !ContainsInsensitive(entry.id, query)) {
      continue;
    }
    out.push_back(&entry);
  }
  return out;
}

std::vector<std::string> PalettePresetLibrary::Zones(
    bool include_defaults) const {
  std::set<std::string> unique;
  if (include_defaults) {
    for (const char* zone : kDefaultPalettePresetZones) {
      unique.insert(zone);
    }
  }
  for (const auto& entry : entries_) {
    if (!entry.zone.empty()) {
      unique.insert(entry.zone);
    }
  }
  return std::vector<std::string>(unique.begin(), unique.end());
}

const PalettePresetEntry* PalettePresetLibrary::FindById(
    std::string_view id) const {
  for (const auto& entry : entries_) {
    if (entry.id == id) {
      return &entry;
    }
  }
  return nullptr;
}

}  // namespace yaze::core
