#include "core/custom_gfx_manifest.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr uint64_t kMaxManifestBytes = 4 * 1024 * 1024;
constexpr size_t kBgr555PaletteBytes = 32;

absl::Status BadManifest(const std::string& message) {
  return absl::InvalidArgumentError("Custom graphics manifest: " + message);
}

absl::StatusOr<fs::path> ResolveCodeRoot(const project::YazeProject& project) {
  if (project.code_folder.empty()) {
    return absl::NotFoundError("Project has no code_folder configured");
  }
  std::error_code ec;
  const fs::path raw = project.GetAbsolutePath(project.code_folder);
  const fs::path canonical = fs::canonical(raw, ec);
  if (ec || !fs::is_directory(canonical, ec)) {
    return absl::NotFoundError("Project code_folder is unavailable: " +
                               raw.string());
  }
  return canonical;
}

absl::StatusOr<std::string> ReadTextFile(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return absl::NotFoundError("Manifest file not found: " + path.string());
  }
  const auto size = fs::file_size(path, ec);
  if (ec || size > kMaxManifestBytes) {
    return absl::ResourceExhaustedError(
        "Manifest file is unreadable or exceeds 4 MiB: " + path.string());
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::PermissionDeniedError("Cannot open manifest: " +
                                       path.string());
  }
  std::string content{std::istreambuf_iterator<char>(input), {}};
  if (input.bad()) {
    return absl::DataLossError("Incomplete read of manifest: " + path.string());
  }
  return content;
}

absl::Status ValidateRelativePathString(const std::string& value,
                                        const char* field_name) {
  if (value.empty() || value.find('\0') != std::string::npos) {
    return BadManifest(std::string("invalid ") + field_name + " path");
  }
  const fs::path rel(value);
  if (rel.is_absolute()) {
    return BadManifest(std::string(field_name) + " must be a relative path");
  }
  for (const auto& part : rel) {
    if (part == "..") {
      return BadManifest(std::string(field_name) +
                         " must not traverse outside code_folder");
    }
  }
  return absl::OkStatus();
}

std::string ReplaceAll(std::string text, std::string_view needle,
                       std::string_view replacement) {
  if (needle.empty()) {
    return text;
  }
  size_t pos = 0;
  while ((pos = text.find(needle, pos)) != std::string::npos) {
    text.replace(pos, needle.size(), replacement);
    pos += replacement.size();
  }
  return text;
}

absl::StatusOr<uint16_t> ParseAllowedIndexMask(const Json& guardrails,
                                               int bpp) {
  const uint16_t depth_mask = CustomGfxFullIndexMask(bpp);
  uint16_t mask = depth_mask;
  const int max_index = (1 << std::clamp(bpp, 2, 4)) - 1;

  if (guardrails.contains("allowed_indices")) {
    const auto& arr = guardrails.at("allowed_indices");
    if (!arr.is_array()) {
      return BadManifest("guardrails.allowed_indices must be an array");
    }
    mask = 0;
    for (const auto& item : arr) {
      if (!item.is_number_integer() || item.is_boolean()) {
        return BadManifest("guardrails.allowed_indices entries must be ints");
      }
      const int64_t idx = item.get<int64_t>();
      if (idx < 0 || idx > 15) {
        return BadManifest("guardrails.allowed_indices out of range 0..15");
      }
      if (idx <= max_index) {
        mask |= static_cast<uint16_t>(1u << idx);
      }
    }
  }

  if (guardrails.contains("forbidden_indices")) {
    const auto& arr = guardrails.at("forbidden_indices");
    if (!arr.is_array()) {
      return BadManifest("guardrails.forbidden_indices must be an array");
    }
    for (const auto& item : arr) {
      if (!item.is_number_integer() || item.is_boolean()) {
        return BadManifest("guardrails.forbidden_indices entries must be ints");
      }
      const int64_t idx = item.get<int64_t>();
      if (idx < 0 || idx > 15) {
        return BadManifest("guardrails.forbidden_indices out of range 0..15");
      }
      mask &= static_cast<uint16_t>(~(1u << idx));
    }
  }

  return mask;
}

}  // namespace

bool IsSafeCustomGfxAssetId(std::string_view id) {
  if (id.empty() || id.size() > 128) {
    return false;
  }
  return std::all_of(id.begin(), id.end(), [](unsigned char c) {
    return std::isalnum(c) || c == '_' || c == '-';
  });
}

bool IsCustomGfxIndexAllowed(uint16_t allowed_index_mask, int index) {
  if (index < 0 || index > 15) {
    return false;
  }
  return (allowed_index_mask & static_cast<uint16_t>(1u << index)) != 0;
}

bool IsCustomGfxIndexAllowed(const CustomGfxAsset& asset, int index) {
  if (index < 0 || index >= (1 << std::clamp(asset.bpp, 2, 4))) {
    return false;
  }
  return IsCustomGfxIndexAllowed(asset.allowed_index_mask, index);
}

uint16_t CustomGfxFullIndexMask(int bpp) {
  const unsigned colors = 1u << std::clamp(bpp, 2, 4);
  return static_cast<uint16_t>((1u << colors) - 1u);
}

std::string FormatAllowedIndexSummary(uint16_t allowed_index_mask, int bpp) {
  const int count = 1 << std::clamp(bpp, 2, 4);
  std::ostringstream out;
  bool first = true;
  int i = 0;
  while (i < count) {
    if (!IsCustomGfxIndexAllowed(allowed_index_mask, i)) {
      ++i;
      continue;
    }
    int start = i;
    while (i + 1 < count &&
           IsCustomGfxIndexAllowed(allowed_index_mask, i + 1)) {
      ++i;
    }
    if (!first) {
      out << ", ";
    }
    first = false;
    if (start == i) {
      out << start;
    } else {
      out << start << "-" << i;
    }
    ++i;
  }
  return first ? "none" : out.str();
}

absl::StatusOr<fs::path> ResolveCustomGfxAssetPath(
    const fs::path& code_root, const std::string& relative_path) {
  RETURN_IF_ERROR(ValidateRelativePathString(relative_path, "asset"));
  if (code_root.empty()) {
    return BadManifest("code_root is empty");
  }
  std::error_code ec;
  const fs::path canonical_root = fs::weakly_canonical(code_root, ec);
  if (ec) {
    return BadManifest("cannot canonicalize code_root: " + ec.message());
  }
  const fs::path combined = (canonical_root / fs::path(relative_path));
  const fs::path resolved = fs::weakly_canonical(combined, ec);
  if (ec) {
    return BadManifest("cannot resolve asset path: " + ec.message());
  }
  const fs::path rel = resolved.lexically_relative(canonical_root);
  if (rel.empty() || *rel.begin() == "..") {
    return BadManifest("asset path escapes code_folder: " + relative_path);
  }
  return resolved;
}

absl::StatusOr<fs::path> ResolveCustomGfxPalettePath(
    const CustomGfxManifest& manifest, const CustomGfxAsset& asset,
    const CustomGfxPage& page) {
  std::string chosen;
  if (!page.palette_key.empty() && page.palette_key != "primary") {
    auto it = asset.companion_pals.find(page.palette_key);
    if (it != asset.companion_pals.end() && !it->second.empty()) {
      chosen = it->second;
    }
  }
  if (chosen.empty()) {
    chosen = asset.yaze_pal;
  }
  if (chosen.empty()) {
    return absl::NotFoundError("No palette file configured for asset " +
                               asset.id);
  }
  return ResolveCustomGfxAssetPath(fs::path(manifest.code_root), chosen);
}

absl::StatusOr<std::array<uint16_t, 16>> LoadBgr555PaletteFile(
    const fs::path& pal_path) {
  std::error_code ec;
  if (!fs::is_regular_file(pal_path, ec) || ec) {
    return absl::NotFoundError("Palette file not found: " + pal_path.string());
  }
  const auto size = fs::file_size(pal_path, ec);
  if (ec || size != kBgr555PaletteBytes) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Palette file must be exactly %zu bytes (got %llu): %s",
        kBgr555PaletteBytes, static_cast<unsigned long long>(size),
        pal_path.string()));
  }
  std::ifstream input(pal_path, std::ios::binary);
  if (!input) {
    return absl::PermissionDeniedError("Cannot read palette file: " +
                                       pal_path.string());
  }
  std::array<uint8_t, kBgr555PaletteBytes> raw{};
  if (!input.read(reinterpret_cast<char*>(raw.data()), raw.size())) {
    return absl::DataLossError("Incomplete read of palette file: " +
                               pal_path.string());
  }
  std::array<uint16_t, 16> words{};
  for (size_t i = 0; i < 16; ++i) {
    const uint16_t lo = raw[i * 2];
    const uint16_t hi = raw[i * 2 + 1];
    words[i] = static_cast<uint16_t>((lo | (hi << 8)) & 0x7FFF);
  }
  return words;
}

absl::StatusOr<std::string> BuildCustomGfxSyncCommand(
    const CustomGfxManifest& manifest, const CustomGfxAsset& asset) {
  if (!IsSafeCustomGfxAssetId(asset.id)) {
    return absl::InvalidArgumentError(
        "Refusing sync command for unsafe asset id: " + asset.id);
  }
  std::string tmpl = asset.sync_command;
  if (tmpl.empty()) {
    tmpl = manifest.default_sync_command;
  }
  if (tmpl.empty()) {
    tmpl = CustomGfxManifest::kDefaultSyncCommandTemplate;
  }
  if (tmpl.find('\0') != std::string::npos ||
      tmpl.find_first_of("\r\n") != std::string::npos) {
    return absl::InvalidArgumentError("Sync command must be a single line");
  }
  return ReplaceAll(std::move(tmpl), "{id}", asset.id);
}

absl::StatusOr<fs::path> CustomGfxManifest::ResolveManifestPath(
    const project::YazeProject& project) {
  ASSIGN_OR_RETURN(const fs::path code_root, ResolveCodeRoot(project));
  if (!project.graphics_sheets.custom_gfx_manifest.empty()) {
    ASSIGN_OR_RETURN(
        const fs::path configured,
        ResolveCustomGfxAssetPath(code_root,
                                  project.graphics_sheets.custom_gfx_manifest));
    std::error_code ec;
    if (!fs::is_regular_file(configured, ec) || ec) {
      return absl::NotFoundError("Configured custom_gfx_manifest not found: " +
                                 configured.string());
    }
    return configured;
  }
  const fs::path candidate = code_root / fs::path(kDefaultRelativePath);
  std::error_code ec;
  if (fs::is_regular_file(candidate, ec) && !ec) {
    return fs::weakly_canonical(candidate, ec);
  }
  return absl::NotFoundError("No custom graphics manifest found in " +
                             code_root.string());
}

absl::StatusOr<CustomGfxManifest> CustomGfxManifest::Parse(
    const std::string& json_text, const fs::path& manifest_path,
    const fs::path& code_root) {
  Json root;
  try {
    root = Json::parse(json_text);
  } catch (const std::exception& e) {
    return BadManifest(std::string("JSON parse error: ") + e.what());
  }
  if (!root.is_object()) {
    return BadManifest("root must be a JSON object");
  }
  if (!root.contains("schema_version") ||
      !root.at("schema_version").is_number_integer() ||
      root.at("schema_version").is_boolean()) {
    return BadManifest("missing integer schema_version");
  }
  const int version = root.at("schema_version").get<int>();
  if (version != 1 && version != 2) {
    return BadManifest(
        absl::StrFormat("unsupported schema_version %d", version));
  }
  if (!root.contains("assets") || !root.at("assets").is_array()) {
    return BadManifest("missing assets array");
  }

  CustomGfxManifest manifest;
  manifest.schema_version = version;
  manifest.manifest_path = manifest_path.string();
  manifest.code_root = code_root.string();
  if (root.contains("description") && root.at("description").is_string()) {
    manifest.description = root.at("description").get<std::string>();
  }
  if (root.contains("default_sync_command") &&
      root.at("default_sync_command").is_string()) {
    manifest.default_sync_command =
        root.at("default_sync_command").get<std::string>();
  } else if (root.contains("sync_command") &&
             root.at("sync_command").is_string()) {
    manifest.default_sync_command = root.at("sync_command").get<std::string>();
  }

  std::set<std::string> seen_ids;
  for (const auto& entry : root.at("assets")) {
    if (!entry.is_object()) {
      return BadManifest("asset entry must be an object");
    }
    if (!entry.contains("id") || !entry.at("id").is_string()) {
      return BadManifest("asset entry missing string id");
    }
    CustomGfxAsset asset;
    asset.id = entry.at("id").get<std::string>();
    if (!IsSafeCustomGfxAssetId(asset.id)) {
      return BadManifest("invalid asset id: " + asset.id);
    }
    if (!seen_ids.insert(asset.id).second) {
      return BadManifest("duplicate asset id: " + asset.id);
    }
    asset.label = entry.contains("label") && entry.at("label").is_string()
                      ? entry.at("label").get<std::string>()
                      : asset.id;
    if (entry.contains("category") && entry.at("category").is_string()) {
      asset.category = entry.at("category").get<std::string>();
    }
    if (entry.contains("bpp")) {
      if (!entry.at("bpp").is_number_integer() ||
          entry.at("bpp").is_boolean()) {
        return BadManifest("asset bpp must be an integer: " + asset.id);
      }
      asset.bpp = entry.at("bpp").get<int>();
      if (asset.bpp < 2 || asset.bpp > 4) {
        return BadManifest("asset bpp must be 2, 3, or 4: " + asset.id);
      }
    }
    if (!entry.contains("yaze_4bpp_bin") ||
        !entry.at("yaze_4bpp_bin").is_string()) {
      return BadManifest("asset missing yaze_4bpp_bin: " + asset.id);
    }
    asset.yaze_4bpp_bin = entry.at("yaze_4bpp_bin").get<std::string>();
    RETURN_IF_ERROR(
        ValidateRelativePathString(asset.yaze_4bpp_bin, "yaze_4bpp_bin"));

    if (entry.contains("compiled_4bpp") &&
        entry.at("compiled_4bpp").is_string()) {
      asset.compiled_4bpp = entry.at("compiled_4bpp").get<std::string>();
      if (!asset.compiled_4bpp.empty()) {
        RETURN_IF_ERROR(
            ValidateRelativePathString(asset.compiled_4bpp, "compiled_4bpp"));
      }
    }
    if (entry.contains("editable_png") &&
        entry.at("editable_png").is_string()) {
      asset.editable_png = entry.at("editable_png").get<std::string>();
      if (!asset.editable_png.empty()) {
        RETURN_IF_ERROR(
            ValidateRelativePathString(asset.editable_png, "editable_png"));
      }
    }
    // Support both v1 `yaze_pal` and alias `yaze_palette`.
    if (entry.contains("yaze_pal") && entry.at("yaze_pal").is_string()) {
      asset.yaze_pal = entry.at("yaze_pal").get<std::string>();
    } else if (entry.contains("yaze_palette") &&
               entry.at("yaze_palette").is_string()) {
      asset.yaze_pal = entry.at("yaze_palette").get<std::string>();
    }
    if (!asset.yaze_pal.empty()) {
      RETURN_IF_ERROR(ValidateRelativePathString(asset.yaze_pal, "yaze_pal"));
    }
    if (entry.contains("companion_pals")) {
      if (!entry.at("companion_pals").is_object()) {
        return BadManifest("companion_pals must be an object: " + asset.id);
      }
      for (const auto& [pal_key, pal_val] :
           entry.at("companion_pals").items()) {
        if (!pal_val.is_string()) {
          return BadManifest("companion_pals value must be a string: " +
                             asset.id);
        }
        const std::string pal_rel = pal_val.get<std::string>();
        RETURN_IF_ERROR(ValidateRelativePathString(pal_rel, "companion_pals"));
        asset.companion_pals.emplace(pal_key, pal_rel);
      }
    }
    if (entry.contains("palette_spec") &&
        entry.at("palette_spec").is_object()) {
      const auto& pspec = entry.at("palette_spec");
      if (pspec.contains("label") && pspec.at("label").is_string()) {
        asset.palette_label = pspec.at("label").get<std::string>();
      }
      if (pspec.contains("editable_palette") &&
          pspec.at("editable_palette").is_boolean()) {
        asset.editable_palette = pspec.at("editable_palette").get<bool>();
      }
    }
    if (entry.contains("sync_command") &&
        entry.at("sync_command").is_string()) {
      asset.sync_command = entry.at("sync_command").get<std::string>();
    }
    if (entry.contains("tile_layout") && entry.at("tile_layout").is_object()) {
      const auto& layout = entry.at("tile_layout");
      if (layout.contains("sheet_width") &&
          layout.at("sheet_width").is_number_integer()) {
        asset.sheet_width = layout.at("sheet_width").get<int>();
      }
      if (layout.contains("sheet_height") &&
          layout.at("sheet_height").is_number_integer()) {
        asset.sheet_height = layout.at("sheet_height").get<int>();
      }
      if (layout.contains("pages")) {
        if (!layout.at("pages").is_array()) {
          return BadManifest("tile_layout.pages must be an array: " + asset.id);
        }
        for (const auto& page_json : layout.at("pages")) {
          if (!page_json.is_object()) {
            return BadManifest("tile_layout page must be an object: " +
                               asset.id);
          }
          if (!page_json.contains("offset") ||
              !page_json.at("offset").is_number_unsigned()) {
            return BadManifest("tile_layout page missing unsigned offset: " +
                               asset.id);
          }
          CustomGfxPage page;
          page.offset = page_json.at("offset").get<uint64_t>();
          page.hex =
              page_json.contains("hex") && page_json.at("hex").is_string()
                  ? page_json.at("hex").get<std::string>()
                  : absl::StrFormat("0x%04X", page.offset);
          page.palette_key = page_json.contains("palette") &&
                                     page_json.at("palette").is_string()
                                 ? page_json.at("palette").get<std::string>()
                                 : "primary";
          page.label =
              page_json.contains("label") && page_json.at("label").is_string()
                  ? page_json.at("label").get<std::string>()
                  : absl::StrFormat("Page %s", page.hex);
          asset.pages.push_back(std::move(page));
        }
      }
    }
    if (asset.pages.empty()) {
      const uint64_t page_bytes = static_cast<uint64_t>(64 * 8 * asset.bpp);
      const int page_count = std::max(1, asset.sheet_height / 32);
      for (int p = 0; p < page_count; ++p) {
        CustomGfxPage page;
        page.offset = static_cast<uint64_t>(p) * page_bytes;
        page.hex = absl::StrFormat("0x%04X", page.offset);
        page.palette_key = "primary";
        page.label = absl::StrFormat("Page %d (%s)", p, page.hex);
        asset.pages.push_back(std::move(page));
      }
    }
    asset.allowed_index_mask = CustomGfxFullIndexMask(asset.bpp);
    if (entry.contains("guardrails")) {
      if (!entry.at("guardrails").is_object()) {
        return BadManifest("guardrails must be an object: " + asset.id);
      }
      const auto& guardrails = entry.at("guardrails");
      if (guardrails.contains("max_bytes") &&
          guardrails.at("max_bytes").is_number_unsigned()) {
        asset.max_bytes = guardrails.at("max_bytes").get<uint64_t>();
      }
      if (guardrails.contains("dma_budget") &&
          guardrails.at("dma_budget").is_string()) {
        asset.dma_budget = guardrails.at("dma_budget").get<std::string>();
      }
      ASSIGN_OR_RETURN(asset.allowed_index_mask,
                       ParseAllowedIndexMask(guardrails, asset.bpp));
    }

    manifest.assets.push_back(std::move(asset));
  }

  return manifest;
}

absl::StatusOr<CustomGfxManifest> CustomGfxManifest::LoadFromFile(
    const fs::path& manifest_path, const fs::path& code_root) {
  ASSIGN_OR_RETURN(const std::string content, ReadTextFile(manifest_path));
  return Parse(content, manifest_path, code_root);
}

absl::StatusOr<CustomGfxManifest> CustomGfxManifest::Load(
    const project::YazeProject& project) {
  ASSIGN_OR_RETURN(const fs::path code_root, ResolveCodeRoot(project));
  ASSIGN_OR_RETURN(const fs::path manifest_path, ResolveManifestPath(project));
  return LoadFromFile(manifest_path, code_root);
}

}  // namespace yaze::core
