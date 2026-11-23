#include "core/custom_gfx_wall_kit.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "zelda3/graphics/project_graphics_asset_catalog.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;

bool HasSuffix(const std::string& text, const std::string& suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// Some registered kits keep their layout words with the Oracle wall profiles,
// separate from their editable graphics. Only an explicit, unambiguous
// profile binding can supply these words for a try-on.
void LoadRegisteredWords(const CustomGfxManifest& manifest,
                         const CustomGfxAsset& asset,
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
    if ((profile.kit == asset.id ||
         (profile.kit.empty() && profile.name == asset.id)) &&
        !profile.words_file.empty()) {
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

  for (size_t i = 0; i < asset.pages.size(); ++i) {
    const auto& page = asset.pages[i];
    zelda3::WallKitPageSheet sheet;
    sheet.slot = zelda3::ParseWallKitPageSlot(page.label).value_or(-1);
    sheet.remap_sheet = zelda3::ParseWallKitPageRemapSheet(page.label);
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
    LoadRegisteredWords(manifest, asset, source);
  }
  return source;
}

}  // namespace yaze::core
