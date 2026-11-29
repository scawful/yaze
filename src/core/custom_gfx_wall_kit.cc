#include "core/custom_gfx_wall_kit.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>
#include <string_view>
#include <system_error>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "zelda3/graphics/project_graphics_asset_catalog.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;

bool HasSuffix(const std::string& text, const std::string& suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool ContainsCaseInsensitive(std::string_view haystack,
                             std::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  if (haystack.size() < needle.size()) {
    return false;
  }
  auto to_lower = [](char ch) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  };
  for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    bool match = true;
    for (size_t j = 0; j < needle.size(); ++j) {
      if (to_lower(haystack[i + j]) != to_lower(needle[j])) {
        match = false;
        break;
      }
    }
    if (match) {
      return true;
    }
  }
  return false;
}

std::optional<int> ParseJsonIntOrHex(const nlohmann::json& val) {
  if (val.is_number_integer()) {
    return static_cast<int>(val.get<int64_t>());
  }
  if (!val.is_string()) {
    return std::nullopt;
  }
  std::string s = val.get<std::string>();
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.erase(s.begin());
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.pop_back();
  }
  if (s.empty()) {
    return std::nullopt;
  }
  int base = 10;
  if (s[0] == '$') {
    s.erase(s.begin());
    base = 16;
  } else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    s.erase(0, 2);
    base = 16;
  }
  if (s.empty()) {
    return std::nullopt;
  }
  try {
    size_t consumed = 0;
    const int parsed = std::stoi(s, &consumed, base);
    if (consumed != s.size()) {
      return std::nullopt;
    }
    return parsed;
  } catch (...) {
    return std::nullopt;
  }
}

struct KitMetadataHints {
  struct SheetHint {
    std::optional<int> slot;
    std::optional<int> remap_sheet;
    std::string source_name;
  };
  std::vector<SheetHint> sheets;
  std::optional<int> splice_row;
  std::optional<std::string> profile_name;
};

std::optional<fs::path> FindMatchingKitJson(const CustomGfxManifest& manifest,
                                            const CustomGfxAsset& asset) {
  std::error_code ec;
  auto try_kit_id = [&](std::string_view kit_id) -> std::optional<fs::path> {
    if (kit_id.empty()) {
      return std::nullopt;
    }
    auto path_or = ResolveCustomGfxAssetPath(
        manifest.code_root,
        absl::StrCat("Dungeons/Data/kits/", kit_id, ".kit.json"));
    if (path_or.ok() && fs::is_regular_file(*path_or, ec)) {
      return *path_or;
    }
    return std::nullopt;
  };

  if (auto exact = try_kit_id(asset.id); exact.has_value()) {
    return exact;
  }

  const auto wp_or = ResolveCustomGfxAssetPath(
      manifest.code_root, "Dungeons/Data/wall_profiles/wall_profiles.json");
  if (wp_or.ok() && fs::is_regular_file(*wp_or, ec)) {
    const auto profiles = zelda3::DungeonStyleManifest::LoadFromFile(*wp_or);
    if (profiles.ok()) {
      for (const auto& profile : profiles->profiles()) {
        if (zelda3::WallKitIdMatchesProfile(asset.id, profile) &&
            !profile.kit.empty()) {
          if (auto matched = try_kit_id(profile.kit); matched.has_value()) {
            return matched;
          }
        }
      }
    }
  }

  const auto kits_dir_or =
      ResolveCustomGfxAssetPath(manifest.code_root, "Dungeons/Data/kits");
  if (kits_dir_or.ok() && fs::is_directory(*kits_dir_or, ec)) {
    for (fs::directory_iterator it(*kits_dir_or, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (!it->is_regular_file(ec)) {
        continue;
      }
      const std::string fname = it->path().filename().string();
      if (!HasSuffix(fname, ".kit.json")) {
        continue;
      }
      const std::string stem = fname.substr(0, fname.size() - 9);
      if (stem.empty()) {
        continue;
      }
      if ((asset.id.size() > stem.size() && HasSuffix(asset.id, "_" + stem)) ||
          (stem.size() > asset.id.size() && HasSuffix(stem, "_" + asset.id))) {
        return it->path();
      }
    }
  }
  return std::nullopt;
}

KitMetadataHints LoadKitMetadataHints(const CustomGfxManifest& manifest,
                                      const CustomGfxAsset& asset) {
  KitMetadataHints hints;
  const auto kit_path = FindMatchingKitJson(manifest, asset);
  if (!kit_path.has_value()) {
    return hints;
  }
  std::ifstream in(*kit_path, std::ios::binary);
  if (!in) {
    return hints;
  }
  const std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  const auto doc = nlohmann::json::parse(text, nullptr,
                                         /*allow_exceptions=*/false);
  if (!doc.is_object()) {
    return hints;
  }
  if (doc.contains("profile") && doc["profile"].is_string()) {
    hints.profile_name = doc["profile"].get<std::string>();
  }

  auto collect_entry = [&](const nlohmann::json& entry) {
    if (!entry.is_object()) {
      return;
    }
    KitMetadataHints::SheetHint hint;
    if (entry.contains("slot") && !entry["slot"].is_null()) {
      if (auto s = ParseJsonIntOrHex(entry["slot"]);
          s.has_value() && *s >= 0 && *s <= 7) {
        hint.slot = *s;
      }
    }
    if (entry.contains("remap_from") && !entry["remap_from"].is_null()) {
      hint.remap_sheet = ParseJsonIntOrHex(entry["remap_from"]);
    } else if (entry.contains("sheet") && !entry["sheet"].is_null()) {
      hint.remap_sheet = ParseJsonIntOrHex(entry["sheet"]);
    }
    if (entry.contains("source") && entry["source"].is_string()) {
      hint.source_name =
          fs::path(entry["source"].get<std::string>()).filename().string();
    }
    if (hint.slot.has_value() || hint.remap_sheet.has_value() ||
        !hint.source_name.empty()) {
      hints.sheets.push_back(std::move(hint));
    }
  };
  if (doc.contains("sheets") && doc["sheets"].is_array()) {
    for (const auto& entry : doc["sheets"]) {
      collect_entry(entry);
    }
  }
  if (doc.contains("oosg_remaps") && doc["oosg_remaps"].is_array()) {
    for (const auto& entry : doc["oosg_remaps"]) {
      collect_entry(entry);
    }
  }

  const nlohmann::json* pal_json = nullptr;
  if (doc.contains("expanded_palette") && doc["expanded_palette"].is_object()) {
    pal_json = &doc["expanded_palette"];
  } else if (doc.contains("palette") && doc["palette"].is_object()) {
    pal_json = &doc["palette"];
  }
  if (pal_json != nullptr && pal_json->contains("splices") &&
      (*pal_json)["splices"].is_array()) {
    for (const auto& sp : (*pal_json)["splices"]) {
      if (sp.is_object() && sp.contains("first") &&
          sp["first"].is_number_integer()) {
        const int64_t first = sp["first"].get<int64_t>();
        if (first >= 0 && first < 90) {
          hints.splice_row = 2 + static_cast<int>(first / 15);
          break;
        }
      }
    }
  }
  return hints;
}

int InferFallbackPaletteRow(std::string_view label,
                            std::string_view palette_key,
                            std::string_view pal_name,
                            std::optional<int> kit_splice_row) {
  if (ContainsCaseInsensitive(palette_key, "door") ||
      ContainsCaseInsensitive(label, "door") ||
      ContainsCaseInsensitive(pal_name, "door")) {
    return 2;
  }
  if (kit_splice_row.has_value() && *kit_splice_row >= 2 &&
      *kit_splice_row <= 7) {
    return *kit_splice_row;
  }
  return 5;
}

// Some registered kits keep their layout words with the Oracle wall profiles,
// separate from their editable graphics. Only an explicit, unambiguous
// profile binding can supply these words for a try-on.
void LoadRegisteredWords(const CustomGfxManifest& manifest,
                         const CustomGfxAsset& asset,
                         const KitMetadataHints& kit_hints,
                         WallKitPreviewSource& source) {
  const auto path = ResolveCustomGfxAssetPath(
      manifest.code_root, "Dungeons/Data/wall_profiles/wall_profiles.json");
  std::error_code ec;
  if (!path.ok() || !fs::is_regular_file(*path, ec))
    return;
  const auto profiles = zelda3::DungeonStyleManifest::LoadFromFile(*path);
  if (!profiles.ok()) {
    source.warnings.push_back(profiles.status().ToString());
    return;
  }
  std::set<std::string> words;
  for (const auto& profile : profiles->profiles()) {
    const bool id_match = zelda3::WallKitIdMatchesProfile(asset.id, profile) ||
                          (kit_hints.profile_name.has_value() &&
                           profile.name == *kit_hints.profile_name);
    if (id_match && !profile.words_file.empty()) {
      words.insert(profile.words_file);
    }
  }
  if (words.empty())
    return;
  if (words.size() > 1) {
    source.warnings.push_back("Multiple registered word files for kit " +
                              asset.id);
    return;
  }
  const auto file =
      ResolveCustomGfxAssetPath(path->parent_path(), *words.begin());
  if (file.ok() && fs::is_regular_file(*file, ec)) {
    source.words_file = *file;
  } else {
    source.warnings.push_back("Unavailable registered word file for kit " +
                              asset.id);
  }
}

}  // namespace

absl::StatusOr<WallKitPreviewSource> LoadWallKitPreviewSource(
    const CustomGfxManifest& manifest, const CustomGfxAsset& asset) {
  WallKitPreviewSource source;
  source.asset_id = asset.id;
  source.bpp = std::clamp(asset.bpp, 2, 4);

  auto bin_path = ResolveCustomGfxAssetPath(fs::path(manifest.code_root),
                                            asset.yaze_4bpp_bin);
  if (!bin_path.ok()) {
    return bin_path.status();
  }
  std::ifstream input(*bin_path, std::ios::binary);
  if (!input) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open %s", bin_path->string()));
  }
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                   std::istreambuf_iterator<char>());
  const size_t page_bytes = static_cast<size_t>(64 * 8 * source.bpp);
  const KitMetadataHints kit_hints = LoadKitMetadataHints(manifest, asset);

  // Reserve explicitly labeled slots first so fallback slot assignment never
  // collides with a named "Slot N" page.
  std::array<bool, 8> slot_used{};
  for (const auto& page : asset.pages) {
    if (const auto explicit_slot = zelda3::ParseWallKitPageSlot(page.label);
        explicit_slot.has_value() && *explicit_slot >= 0 &&
        *explicit_slot <= 7) {
      slot_used[static_cast<size_t>(*explicit_slot)] = true;
    }
  }
  constexpr std::array<int, 6> kFallbackSlotOrder = {3, 6, 0, 2, 5, 7};

  for (size_t i = 0; i < asset.pages.size(); ++i) {
    const auto& page = asset.pages[i];
    zelda3::WallKitPageSheet sheet;
    sheet.slot = zelda3::ParseWallKitPageSlot(page.label).value_or(-1);
    sheet.remap_sheet = zelda3::ParseWallKitPageRemapSheet(page.label);
    if (sheet.slot < 0) {
      if (sheet.remap_sheet.has_value()) {
        for (const auto& hint : kit_hints.sheets) {
          if (hint.remap_sheet == sheet.remap_sheet && hint.slot.has_value()) {
            sheet.slot = *hint.slot;
            break;
          }
        }
      }
      if (sheet.slot < 0 && i < kit_hints.sheets.size()) {
        const auto& hint = kit_hints.sheets[i];
        if (hint.slot.has_value() &&
            !slot_used[static_cast<size_t>(*hint.slot)]) {
          sheet.slot = *hint.slot;
        }
        if (!sheet.remap_sheet.has_value()) {
          sheet.remap_sheet = hint.remap_sheet;
        }
      }
      if (sheet.slot < 0) {
        for (const auto& hint : kit_hints.sheets) {
          if (hint.slot.has_value() &&
              !slot_used[static_cast<size_t>(*hint.slot)]) {
            sheet.slot = *hint.slot;
            if (!sheet.remap_sheet.has_value()) {
              sheet.remap_sheet = hint.remap_sheet;
            }
            break;
          }
        }
      }
      if (sheet.slot < 0) {
        for (int candidate : kFallbackSlotOrder) {
          if (!slot_used[static_cast<size_t>(candidate)]) {
            sheet.slot = candidate;
            break;
          }
        }
      }
      if (sheet.slot < 0) {
        for (int candidate = 0; candidate < 8; ++candidate) {
          if (!slot_used[static_cast<size_t>(candidate)]) {
            sheet.slot = candidate;
            break;
          }
        }
      }
      if (sheet.slot < 0) {
        sheet.slot = static_cast<int>(i % 8);
      }
      slot_used[static_cast<size_t>(sheet.slot)] = true;
    } else if (!sheet.remap_sheet.has_value()) {
      for (const auto& hint : kit_hints.sheets) {
        if (hint.slot == sheet.slot && hint.remap_sheet.has_value()) {
          sheet.remap_sheet = hint.remap_sheet;
          break;
        }
      }
    }
    source.page_labels.push_back(page.label.empty() ? page.hex : page.label);
    if (page.offset + page_bytes > bytes.size()) {
      source.warnings.push_back(
          absl::StrFormat("page %zu (%s) is past the end of %s", i + 1,
                          page.hex, bin_path->filename().string()));
      source.pages.push_back(std::move(sheet));
      continue;
    }
    auto decoded = zelda3::DecodePlanarSnesGraphics(
        std::span<const uint8_t>(bytes.data() + page.offset, page_bytes),
        source.bpp, 16);
    if (!decoded.ok()) {
      source.warnings.push_back(std::string(decoded.status().message()));
      source.pages.push_back(std::move(sheet));
      continue;
    }
    sheet.pixels = std::move(decoded->pixels);
    sheet.primary_palette = page.palette_key.empty() ||
                            page.palette_key == "primary" ||
                            !asset.companion_pals.contains(page.palette_key);
    auto pal_path = ResolveCustomGfxPalettePath(manifest, asset, page);
    if (pal_path.ok()) {
      sheet.palette_name = pal_path->filename().string();
      sheet.palette_row = zelda3::ParseWallKitPaletteRow(sheet.palette_name);
      if (!sheet.palette_row.has_value()) {
        sheet.palette_row =
            InferFallbackPaletteRow(page.label, page.palette_key,
                                    sheet.palette_name, kit_hints.splice_row);
      }
      auto words = LoadBgr555PaletteFile(*pal_path);
      if (words.ok()) {
        sheet.palette = *words;
        sheet.has_palette = true;
      } else {
        source.warnings.push_back(std::string(words.status().message()));
      }
    } else {
      source.warnings.push_back(
          absl::StrFormat("page %zu has no palette file", i + 1));
    }
    source.pages.push_back(std::move(sheet));
  }

  const fs::path kit_dir = bin_path->parent_path();
  std::error_code ec;
  std::vector<fs::path> words_candidates;
  for (fs::directory_iterator it(kit_dir, ec), end; !ec && it != end;
       it.increment(ec)) {
    if (!it->is_regular_file(ec)) {
      continue;
    }
    const fs::path& path = it->path();
    const std::string name = path.filename().string();
    if (path.extension() == ".pal") {
      WallKitPaletteFile pal;
      pal.path = path;
      pal.name = name;
      pal.row = zelda3::ParseWallKitPaletteRow(name);
      if (!pal.row.has_value()) {
        pal.row = InferFallbackPaletteRow("", "", name, kit_hints.splice_row);
      }
      auto words = LoadBgr555PaletteFile(path);
      if (words.ok()) {
        pal.words = *words;
        source.palette_files.push_back(std::move(pal));
      }
    } else if (HasSuffix(name, ".words.json")) {
      words_candidates.push_back(path);
    }
  }
  std::sort(source.palette_files.begin(), source.palette_files.end(),
            [](const auto& a, const auto& b) { return a.name < b.name; });

  const fs::path named = kit_dir / (asset.id + ".words.json");
  if (std::find(words_candidates.begin(), words_candidates.end(), named) !=
      words_candidates.end()) {
    source.words_file = named;
  } else if (words_candidates.size() == 1) {
    source.words_file = words_candidates.front();
  } else if (words_candidates.empty()) {
    LoadRegisteredWords(manifest, asset, kit_hints, source);
  }
  return source;
}

}  // namespace yaze::core
