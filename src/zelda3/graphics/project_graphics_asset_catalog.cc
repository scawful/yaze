#include "zelda3/graphics/project_graphics_asset_catalog.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3 {

namespace {

constexpr int kLegacySheetCount = 223;  // 0xDF is the first expanded sheet slot
constexpr size_t kMaxManifestBytes = 2 * 1024 * 1024;
constexpr size_t kMaxDiscoveredAssets = 1024;
constexpr int kMaxScanDepth = 4;

std::string ToLowerCopy(std::string value) {
  std::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool TryParseSheetIdJson(const nlohmann::json& value, int* out_id) {
  if (out_id == nullptr) {
    return false;
  }
  if (value.is_number_integer()) {
    const int v = value.get<int>();
    if (v >= 0 && v <= 0xFFFF) {
      *out_id = v;
      return true;
    }
    return false;
  }
  if (value.is_string()) {
    std::string text = value.get<std::string>();
    // Trim surrounding whitespace.
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
      return false;
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    text = text.substr(first, last - first + 1);
    int base = 10;
    if (text.size() > 2 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X')) {
      text = text.substr(2);
      base = 16;
    } else if (!text.empty() && text[0] == '$') {
      text = text.substr(1);
      base = 16;
    }
    if (text.empty()) {
      return false;
    }
    try {
      size_t consumed = 0;
      const unsigned long parsed = std::stoul(text, &consumed, base);
      if (consumed == text.size() && parsed <= 0xFFFF) {
        *out_id = static_cast<int>(parsed);
        return true;
      }
    } catch (...) {
      return false;
    }
  }
  return false;
}

ProjectGraphicsAssetFormat ClassifyAssetPath(
    const std::filesystem::path& path) {
  const std::string ext = ToLowerCopy(path.extension().string());
  if (ext == ".4bpp") {
    return ProjectGraphicsAssetFormat::kRaw4bpp;
  }
  if (ext == ".3bpp") {
    return ProjectGraphicsAssetFormat::kRaw3bpp;
  }
  if (ext == ".2bpp") {
    return ProjectGraphicsAssetFormat::kRaw2bpp;
  }
  if (ext == ".png") {
    return ProjectGraphicsAssetFormat::kPng;
  }
  if (ext == ".json") {
    const std::string stem = ToLowerCopy(path.stem().string());
    if (stem.find("sheet") != std::string::npos) {
      return ProjectGraphicsAssetFormat::kSheetManifestJson;
    }
  }
  return ProjectGraphicsAssetFormat::kUnknown;
}

bool ShouldSkipDirectory(const std::filesystem::path& dir) {
  const std::string name = ToLowerCopy(dir.filename().string());
  return name.empty() || name[0] == '.' || name == "build" ||
         name == "node_modules" || name == "third_party" ||
         name == "submodules" || name == "roms" || name == "__pycache__";
}

void ScanDirectoryBounded(const std::filesystem::path& root,
                          const std::filesystem::path& scan_root,
                          std::set<std::filesystem::path>& seen_paths,
                          std::vector<ProjectGraphicsAsset>& out) {
  std::error_code ec;
  if (!std::filesystem::exists(scan_root, ec) ||
      !std::filesystem::is_directory(scan_root, ec)) {
    return;
  }

  std::filesystem::recursive_directory_iterator it(
      scan_root, std::filesystem::directory_options::skip_permission_denied,
      ec);
  const std::filesystem::recursive_directory_iterator end;
  while (!ec && it != end && out.size() < kMaxDiscoveredAssets) {
    const int depth = it.depth();
    const auto& entry_path = it->path();
    std::error_code type_ec;
    if (it->is_directory(type_ec)) {
      if (depth >= kMaxScanDepth || ShouldSkipDirectory(entry_path)) {
        it.disable_recursion_pending();
      }
      it.increment(ec);
      continue;
    }

    if (it->is_regular_file(type_ec)) {
      const auto format = ClassifyAssetPath(entry_path);
      if (format != ProjectGraphicsAssetFormat::kUnknown) {
        const auto normalized = entry_path.lexically_normal();
        if (seen_paths.insert(normalized).second) {
          ProjectGraphicsAsset asset;
          asset.path = normalized;
          std::error_code rel_ec;
          const auto rel = std::filesystem::relative(normalized, root, rel_ec);
          asset.relative_path =
              rel_ec ? normalized.filename().string() : rel.generic_string();
          asset.name = normalized.filename().string();
          asset.format = format;
          std::error_code size_ec;
          asset.file_size = static_cast<size_t>(
              std::filesystem::file_size(normalized, size_ec));
          if (size_ec) {
            asset.file_size = 0;
          }

          const int bpp = BitsPerPixelForFormat(format);
          if (bpp > 0) {
            const size_t bytes_per_tile = static_cast<size_t>(bpp) * 8u;
            asset.tile_count =
                static_cast<int>(asset.file_size / bytes_per_tile);
          } else if (format == ProjectGraphicsAssetFormat::kSheetManifestJson &&
                     asset.file_size > 0 &&
                     asset.file_size <= kMaxManifestBytes) {
            std::ifstream in(normalized, std::ios::binary);
            if (in) {
              std::ostringstream ss;
              ss << in.rdbuf();
              (void)ParseSheetManifestSummary(ss.str(), &asset);
            }
          }
          out.push_back(std::move(asset));
        }
      }
    }
    it.increment(ec);
  }
}

}  // namespace

const char* ProjectGraphicsAssetFormatLabel(ProjectGraphicsAssetFormat format) {
  switch (format) {
    case ProjectGraphicsAssetFormat::kRaw4bpp:
      return "4bpp";
    case ProjectGraphicsAssetFormat::kRaw3bpp:
      return "3bpp";
    case ProjectGraphicsAssetFormat::kRaw2bpp:
      return "2bpp";
    case ProjectGraphicsAssetFormat::kSheetManifestJson:
      return "Sheet JSON";
    case ProjectGraphicsAssetFormat::kPng:
      return "PNG";
    case ProjectGraphicsAssetFormat::kUnknown:
    default:
      return "Unknown";
  }
}

int BitsPerPixelForFormat(ProjectGraphicsAssetFormat format) {
  switch (format) {
    case ProjectGraphicsAssetFormat::kRaw4bpp:
      return 4;
    case ProjectGraphicsAssetFormat::kRaw3bpp:
      return 3;
    case ProjectGraphicsAssetFormat::kRaw2bpp:
      return 2;
    default:
      return 0;
  }
}

absl::StatusOr<DecodedPlanarSheet> DecodePlanarSnesGraphics(
    std::span<const uint8_t> bytes, int bpp, int tiles_per_row) {
  if (bpp != 2 && bpp != 3 && bpp != 4) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unsupported SNES planar bit depth: %d (expected 2, 3, or 4)", bpp));
  }
  if (tiles_per_row <= 0 || tiles_per_row > 64) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid tiles_per_row: %d", tiles_per_row));
  }

  const size_t bytes_per_tile = static_cast<size_t>(bpp) * 8u;
  const int tile_count = static_cast<int>(bytes.size() / bytes_per_tile);
  if (tile_count <= 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Input has %zu bytes, smaller than one %dbpp tile (%zu bytes)",
        bytes.size(), bpp, bytes_per_tile));
  }

  const int cols = std::min(tile_count, tiles_per_row);
  const int rows = (tile_count + cols - 1) / cols;

  DecodedPlanarSheet out;
  out.width = cols * 8;
  out.height = rows * 8;
  out.tile_count = tile_count;
  out.bpp = bpp;
  out.pixels.assign(static_cast<size_t>(out.width) * out.height, 0);

  for (int tile_idx = 0; tile_idx < tile_count; ++tile_idx) {
    const uint8_t* tile =
        bytes.data() + static_cast<size_t>(tile_idx) * bytes_per_tile;
    const int tile_x = (tile_idx % cols) * 8;
    const int tile_y = (tile_idx / cols) * 8;

    for (int row = 0; row < 8; ++row) {
      const uint8_t bp0 = tile[row * 2];
      const uint8_t bp1 = tile[row * 2 + 1];
      const uint8_t bp2 = (bpp == 3)
                              ? tile[16 + row]
                              : ((bpp == 4) ? tile[16 + row * 2] : uint8_t{0});
      const uint8_t bp3 = (bpp == 4) ? tile[16 + row * 2 + 1] : uint8_t{0};

      const size_t dst_row =
          static_cast<size_t>(tile_y + row) * static_cast<size_t>(out.width) +
          static_cast<size_t>(tile_x);

      for (int col = 0; col < 8; ++col) {
        const int shift = 7 - col;
        const uint8_t pixel = static_cast<uint8_t>(
            ((bp0 >> shift) & 1u) | (((bp1 >> shift) & 1u) << 1u) |
            (((bp2 >> shift) & 1u) << 2u) | (((bp3 >> shift) & 1u) << 3u));
        out.pixels[dst_row + static_cast<size_t>(col)] = pixel;
      }
    }
  }

  return out;
}

absl::Status ParseSheetManifestSummary(std::string_view json_text,
                                       ProjectGraphicsAsset* out) {
  if (out == nullptr) {
    return absl::InvalidArgumentError("Output asset pointer cannot be null");
  }
  out->manifest_sheet_ids.clear();
  out->manifest_entries.clear();
  out->manifest_patch_count = 0;
  out->manifest_expanded_sheet_count = 0;
  out->manifest_encoding.clear();
  out->manifest_summary.clear();

  nlohmann::json root;
  try {
    root = nlohmann::json::parse(json_text.begin(), json_text.end());
  } catch (const std::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid sheet manifest JSON: %s", e.what()));
  }
  if (!root.is_object()) {
    return absl::InvalidArgumentError("Sheet manifest root must be an object");
  }

  if (root.contains("encoding") && root["encoding"].is_string()) {
    out->manifest_encoding = root["encoding"].get<std::string>();
  }

  std::set<int> unique_ids;
  auto record_sheet = [&](int id, bool is_sprite, const std::string& source,
                          const std::string& note) {
    const bool expanded = !is_sprite && id >= kLegacySheetCount;
    SheetManifestEntry entry;
    entry.sheet_id = id;
    entry.is_sprite_sheet = is_sprite;
    entry.is_expanded_slot = expanded;
    entry.source = source;
    entry.note = note;
    out->manifest_entries.push_back(std::move(entry));
    if (unique_ids.insert(id).second && expanded) {
      out->manifest_expanded_sheet_count++;
    }
  };

  if (root.contains("sheets") && root["sheets"].is_array()) {
    for (const auto& item : root["sheets"]) {
      int sheet_id = -1;
      bool is_sprite = false;
      std::string source;
      std::string note;
      if (item.is_object()) {
        if (item.contains("global_sheet") &&
            TryParseSheetIdJson(item["global_sheet"], &sheet_id)) {
          is_sprite = false;
        } else if (item.contains("sprite_sheet") &&
                   TryParseSheetIdJson(item["sprite_sheet"], &sheet_id)) {
          is_sprite = true;
        } else if (item.contains("sheet") &&
                   TryParseSheetIdJson(item["sheet"], &sheet_id)) {
          is_sprite = false;
        } else if (item.contains("sheet_id") &&
                   TryParseSheetIdJson(item["sheet_id"], &sheet_id)) {
          is_sprite = false;
        } else if (item.contains("id") &&
                   TryParseSheetIdJson(item["id"], &sheet_id)) {
          is_sprite = false;
        }
        if (item.contains("source") && item["source"].is_string()) {
          source = item["source"].get<std::string>();
        }
        if (item.contains("why") && item["why"].is_string()) {
          note = item["why"].get<std::string>();
        } else if (item.contains("description") &&
                   item["description"].is_string()) {
          note = item["description"].get<std::string>();
        }
      } else {
        TryParseSheetIdJson(item, &sheet_id);
      }
      if (sheet_id >= 0) {
        record_sheet(sheet_id, is_sprite, source, note);
      }
    }
  } else if (root.contains("global_sheet") || root.contains("sheet") ||
             root.contains("sprite_sheet")) {
    int sheet_id = -1;
    bool is_sprite = false;
    if (root.contains("global_sheet") &&
        TryParseSheetIdJson(root["global_sheet"], &sheet_id)) {
      is_sprite = false;
    } else if (root.contains("sprite_sheet") &&
               TryParseSheetIdJson(root["sprite_sheet"], &sheet_id)) {
      is_sprite = true;
    } else if (root.contains("sheet") &&
               TryParseSheetIdJson(root["sheet"], &sheet_id)) {
      is_sprite = false;
    }
    if (sheet_id >= 0) {
      std::string source = root.contains("source") && root["source"].is_string()
                               ? root["source"].get<std::string>()
                               : "";
      std::string note = root.contains("why") && root["why"].is_string()
                             ? root["why"].get<std::string>()
                             : "";
      record_sheet(sheet_id, is_sprite, source, note);
    }
  }

  if (root.contains("patches") && root["patches"].is_array()) {
    out->manifest_patch_count = static_cast<int>(root["patches"].size());
    for (const auto& patch : root["patches"]) {
      if (patch.is_object() && patch.contains("sheet")) {
        int sheet_id = -1;
        if (TryParseSheetIdJson(patch["sheet"], &sheet_id)) {
          if (unique_ids.insert(sheet_id).second &&
              sheet_id >= kLegacySheetCount) {
            out->manifest_expanded_sheet_count++;
          }
        }
      }
    }
  }

  out->manifest_sheet_ids.assign(unique_ids.begin(), unique_ids.end());

  std::vector<std::string> parts;
  if (!out->manifest_sheet_ids.empty()) {
    parts.push_back(
        absl::StrFormat("%zu sheet%s", out->manifest_sheet_ids.size(),
                        out->manifest_sheet_ids.size() == 1 ? "" : "s"));
  }
  if (out->manifest_expanded_sheet_count > 0) {
    parts.push_back(absl::StrFormat("%d expanded (>=$DF)",
                                    out->manifest_expanded_sheet_count));
  }
  if (out->manifest_patch_count > 0) {
    parts.push_back(
        absl::StrFormat("%d patch%s", out->manifest_patch_count,
                        out->manifest_patch_count == 1 ? "" : "es"));
  }
  if (!out->manifest_encoding.empty()) {
    parts.push_back(out->manifest_encoding);
  }
  out->manifest_summary =
      parts.empty() ? "Sheet manifest" : absl::StrJoin(parts, " | ");

  return absl::OkStatus();
}

std::vector<ProjectGraphicsAsset> DiscoverProjectGraphicsAssets(
    const std::filesystem::path& root) {
  std::vector<ProjectGraphicsAsset> assets;
  std::error_code ec;
  if (root.empty() || !std::filesystem::exists(root, ec) ||
      !std::filesystem::is_directory(root, ec)) {
    return assets;
  }

  std::set<std::filesystem::path> seen;
  const std::vector<std::filesystem::path> preferred_dirs = {
      root / "Menu" / "gfx",
      root / "menu" / "gfx",
      root / "Masks" / "gfx",
      root / "masks" / "gfx",
      root / "Items" / "gfx",
      root / "items" / "gfx",
      root / "Core" / "Generated",
      root / "core" / "generated",
      root / "Data" / "graphics",
      root / "data" / "graphics",
      root / "Graphics",
      root / "graphics",
      root / "Dungeons" / "Data",
      root / "Assets",
      root / "assets",
  };

  std::vector<std::filesystem::path> scanned_dirs;
  bool scanned_any_preferred = false;
  for (const auto& dir : preferred_dirs) {
    if (std::filesystem::exists(dir, ec) &&
        std::filesystem::is_directory(dir, ec)) {
      bool already_scanned = false;
      for (const auto& prev : scanned_dirs) {
        std::error_code eq_ec;
        if (std::filesystem::equivalent(dir, prev, eq_ec) && !eq_ec) {
          already_scanned = true;
          break;
        }
      }
      if (already_scanned) {
        continue;
      }
      scanned_dirs.push_back(dir);
      scanned_any_preferred = true;
      ScanDirectoryBounded(root, dir, seen, assets);
    }
  }

  // Fallback: if the user pointed directly at an asset directory (no
  // conventional subdirectories), scan `root` directly up to depth 4.
  if (!scanned_any_preferred) {
    ScanDirectoryBounded(root, root, seen, assets);
  }

  std::sort(assets.begin(), assets.end(),
            [](const ProjectGraphicsAsset& a, const ProjectGraphicsAsset& b) {
              if (a.format != b.format) {
                return static_cast<int>(a.format) < static_cast<int>(b.format);
              }
              return a.relative_path < b.relative_path;
            });

  return assets;
}

}  // namespace yaze::zelda3
