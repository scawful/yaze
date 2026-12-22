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

absl::StatusOr<std::vector<CustomGfxPreviewPiece>> ParsePreviewPieces(
    const Json& pieces_json, const CustomGfxAsset& asset, int width_px,
    int height_px) {
  if (!pieces_json.is_array() || pieces_json.empty()) {
    return BadManifest("preview_poses pieces must be a non-empty array: " +
                       asset.id);
  }
  std::vector<CustomGfxPreviewPiece> pieces;
  pieces.reserve(pieces_json.size());
  for (const auto& piece_json : pieces_json) {
    if (!piece_json.is_object()) {
      return BadManifest("preview_poses piece must be an object: " + asset.id);
    }
    CustomGfxPreviewPiece piece;
    const std::pair<const char*, int*> required[] = {{"tile", &piece.tile},
                                                     {"x", &piece.x},
                                                     {"y", &piece.y},
                                                     {"size", &piece.size}};
    for (const auto& [key, value] : required) {
      if (!piece_json.contains(key) ||
          !piece_json.at(key).is_number_integer()) {
        return BadManifest(absl::StrFormat(
            "preview_poses piece needs integer %s: %s", key, asset.id));
      }
      *value = piece_json.at(key).get<int>();
    }
    const std::pair<const char*, bool*> flips[] = {{"h_flip", &piece.h_flip},
                                                   {"v_flip", &piece.v_flip}};
    for (const auto& [key, value] : flips) {
      if (!piece_json.contains(key)) {
        continue;
      }
      if (!piece_json.at(key).is_boolean()) {
        return BadManifest(absl::StrFormat(
            "preview_poses piece %s must be boolean: %s", key, asset.id));
      }
      *value = piece_json.at(key).get<bool>();
    }
    if (piece_json.contains("page")) {
      if (!piece_json.at("page").is_number_integer() ||
          piece_json.at("page").get<int>() < -1) {
        return BadManifest(
            "preview_poses piece page must be an integer >= -1: " + asset.id);
      }
      piece.page = piece_json.at("page").get<int>();
    }
    if (piece_json.contains("palette")) {
      if (!piece_json.at("palette").is_string()) {
        return BadManifest("preview_poses piece palette must be a string: " +
                           asset.id);
      }
      piece.palette = piece_json.at("palette").get<std::string>();
      if (piece.palette != "primary" &&
          !asset.companion_pals.contains(piece.palette)) {
        return BadManifest(absl::StrFormat(
            "preview_poses piece palette \"%s\" is not in companion_pals: %s",
            piece.palette, asset.id));
      }
    }
    if (piece.size != 8 && piece.size != 16) {
      return BadManifest("preview_poses piece size must be 8 or 16: " +
                         asset.id);
    }
    const int span = piece.size / 8 - 1;
    if (piece.tile < 0 || piece.tile > 63 || piece.tile % 16 + span > 15 ||
        piece.tile / 16 + span > 3) {
      return BadManifest(
          absl::StrFormat("preview_poses piece tile %d does not fit a %dx%d "
                          "piece in the sheet: %s",
                          piece.tile, piece.size, piece.size, asset.id));
    }
    if (piece.x < 0 || piece.y < 0 || piece.x > width_px - piece.size ||
        piece.y > height_px - piece.size) {
      return BadManifest(absl::StrFormat(
          "preview_poses piece at (%d, %d) is outside the %dx%d pose: %s",
          piece.x, piece.y, width_px, height_px, asset.id));
    }
    pieces.push_back(std::move(piece));
  }
  return pieces;
}

absl::StatusOr<std::vector<CustomGfxPreviewPose>> ParsePreviewPoses(
    const Json& poses_json, const CustomGfxAsset& asset) {
  const std::string& asset_id = asset.id;
  if (!poses_json.is_array()) {
    return BadManifest("preview_poses must be an array: " + asset_id);
  }
  std::vector<CustomGfxPreviewPose> poses;
  poses.reserve(poses_json.size());

  for (const auto& pose_json : poses_json) {
    if (!pose_json.is_object()) {
      return BadManifest("preview_poses entry must be an object: " + asset_id);
    }
    if (!pose_json.contains("name") || !pose_json.at("name").is_string()) {
      return BadManifest("preview_poses entry missing string name: " +
                         asset_id);
    }
    CustomGfxPreviewPose pose;
    pose.name = pose_json.at("name").get<std::string>();
    if (pose.name.empty()) {
      return BadManifest("preview_poses entry name cannot be empty: " +
                         asset_id);
    }
    if (pose_json.contains("width_tiles")) {
      if (!pose_json.at("width_tiles").is_number_integer() ||
          pose_json.at("width_tiles").is_boolean()) {
        return BadManifest("preview_poses width_tiles must be integer: " +
                           asset_id);
      }
      pose.width_tiles = pose_json.at("width_tiles").get<int>();
    }
    if (pose_json.contains("height_tiles")) {
      if (!pose_json.at("height_tiles").is_number_integer() ||
          pose_json.at("height_tiles").is_boolean()) {
        return BadManifest("preview_poses height_tiles must be integer: " +
                           asset_id);
      }
      pose.height_tiles = pose_json.at("height_tiles").get<int>();
    }
    if (pose.width_tiles < 1 || pose.width_tiles > 8 || pose.height_tiles < 1 ||
        pose.height_tiles > 8) {
      return BadManifest("preview_poses dimensions must be 1..8 tiles: " +
                         asset_id);
    }
    if (!pose_json.contains("frames") || !pose_json.at("frames").is_array() ||
        pose_json.at("frames").empty()) {
      return BadManifest("preview_poses entry requires non-empty frames: " +
                         asset_id);
    }
    const size_t slot_count =
        static_cast<size_t>(pose.width_tiles * pose.height_tiles);

    for (const auto& frame_json : pose_json.at("frames")) {
      if (!frame_json.is_object()) {
        return BadManifest("preview_poses frame must be an object: " +
                           asset_id);
      }
      CustomGfxPreviewFrame frame;
      if (frame_json.contains("frame_ms")) {
        if (!frame_json.at("frame_ms").is_number_integer() ||
            frame_json.at("frame_ms").is_boolean()) {
          return BadManifest("preview_poses frame_ms must be integer: " +
                             asset_id);
        }
        frame.frame_ms = frame_json.at("frame_ms").get<int>();
        if (frame.frame_ms <= 0) {
          return BadManifest("preview_poses frame_ms must be > 0: " + asset_id);
        }
      }
      if (frame_json.contains("pieces")) {
        ASSIGN_OR_RETURN(
            frame.pieces,
            ParsePreviewPieces(frame_json.at("pieces"), asset,
                               pose.width_tiles * 8, pose.height_tiles * 8));
        // `tiles` beside `pieces` is the grid that older builds show.
        if (!frame_json.contains("tiles")) {
          pose.frames.push_back(std::move(frame));
          continue;
        }
      }
      if (!frame_json.contains("tiles") || !frame_json.at("tiles").is_array() ||
          frame_json.at("tiles").empty()) {
        return BadManifest("preview_poses frame requires non-empty tiles: " +
                           asset_id);
      }
      const auto& tiles_json = frame_json.at("tiles");
      if (tiles_json.size() > slot_count) {
        return BadManifest("preview_poses frame has too many tiles for grid: " +
                           asset_id);
      }
      frame.tiles.reserve(slot_count);
      for (const auto& cell_json : tiles_json) {
        CustomGfxPreviewCell cell;
        if (cell_json.is_number_integer() && !cell_json.is_boolean()) {
          cell.tile = cell_json.get<int>();
        } else if (cell_json.is_object()) {
          if (!cell_json.contains("tile") ||
              !cell_json.at("tile").is_number_integer() ||
              cell_json.at("tile").is_boolean()) {
            return BadManifest("preview_poses tile object missing int tile: " +
                               asset_id);
          }
          cell.tile = cell_json.at("tile").get<int>();
          if (cell_json.contains("h_flip")) {
            if (!cell_json.at("h_flip").is_boolean()) {
              return BadManifest("preview_poses h_flip must be boolean: " +
                                 asset_id);
            }
            cell.h_flip = cell_json.at("h_flip").get<bool>();
          }
          if (cell_json.contains("v_flip")) {
            if (!cell_json.at("v_flip").is_boolean()) {
              return BadManifest("preview_poses v_flip must be boolean: " +
                                 asset_id);
            }
            cell.v_flip = cell_json.at("v_flip").get<bool>();
          }
          if (cell_json.contains("page")) {
            if (!cell_json.at("page").is_number_integer() ||
                cell_json.at("page").is_boolean()) {
              return BadManifest("preview_poses page must be integer: " +
                                 asset_id);
            }
            cell.page = cell_json.at("page").get<int>();
            if (cell.page < -1) {
              return BadManifest("preview_poses page out of range: " +
                                 asset_id);
            }
          }
        } else {
          return BadManifest("preview_poses tile must be integer or object: " +
                             asset_id);
        }
        if (cell.tile < -1 || cell.tile > 63) {
          return BadManifest(
              "preview_poses tile index out of range (-1..63): " + asset_id);
        }
        frame.tiles.push_back(cell);
      }
      while (frame.tiles.size() < slot_count) {
        frame.tiles.push_back(CustomGfxPreviewCell{});
      }
      pose.frames.push_back(std::move(frame));
    }
    poses.push_back(std::move(pose));
  }
  return poses;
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
      if (pspec.contains("editable_keys")) {
        const auto& keys = pspec.at("editable_keys");
        if (!keys.is_array())
          return BadManifest("editable_keys must be an array: " + asset.id);
        asset.editable_palette_keys.emplace();
        for (const auto& key : keys) {
          if (!key.is_string())
            return BadManifest("editable_keys must contain strings: " +
                               asset.id);
          auto name = key.get<std::string>();
          if (name == "primary" ? asset.yaze_pal.empty()
                                : !asset.companion_pals.contains(name)) {
            return BadManifest("editable_keys names an unconfigured palette: " +
                               asset.id + "/" + name);
          }
          asset.editable_palette_keys->push_back(std::move(name));
        }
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
    if (entry.contains("wall_kit")) {
      const auto& binding = entry.at("wall_kit");
      if (!binding.is_object() || !binding.contains("name") ||
          !binding.at("name").is_string() ||
          !binding.contains("palette_owner") ||
          !binding.at("palette_owner").is_string() ||
          !binding.contains("pages") || !binding.at("pages").is_array() ||
          binding.at("pages").size() != asset.pages.size()) {
        return BadManifest("Invalid wall_kit descriptor or page count: " +
                           asset.id);
      }
      asset.wall_kit_name = binding.at("name").get<std::string>();
      asset.wall_kit_palette_owner =
          binding.at("palette_owner").get<std::string>();
      for (size_t i = 0; i < asset.pages.size(); ++i) {
        const auto& page = binding.at("pages")[i];
        if (!page.is_object() || !page.contains("owner") ||
            !page.at("owner").is_string())
          return BadManifest("Missing wall_kit page owner: " + asset.id);
        asset.pages[i].graphics_owner = page.at("owner").get<std::string>();
        if (page.contains("provider") && !page.at("provider").is_string())
          return BadManifest("wall_kit page provider must be a string: " +
                             asset.id);
        if (page.value("provider", std::string{}) == "oosg") {
          if (!page.contains("global_sheet") ||
              !page.at("global_sheet").is_number_unsigned() ||
              page.at("global_sheet").get<uint64_t>() > 255)
            return BadManifest("Missing OOSG global sheet number: " + asset.id);
          asset.pages[i].oosg_global_sheet =
              page.at("global_sheet").get<uint16_t>();
        }
        if (page.contains("editable_tiles")) {
          const auto& tiles = page.at("editable_tiles");
          if (!tiles.is_array())
            return BadManifest("editable_tiles must be an array: " + asset.id);
          uint64_t mask = 0;
          for (const auto& tile : tiles) {
            if (!tile.is_number_unsigned() || tile.get<uint64_t>() >= 64)
              return BadManifest(
                  "editable_tiles must contain page indices 0..63: " +
                  asset.id);
            mask |= uint64_t{1} << tile.get<unsigned>();
          }
          asset.pages[i].editable_tiles = mask;
        }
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
    if (entry.contains("preview_poses")) {
      ASSIGN_OR_RETURN(asset.preview_poses,
                       ParsePreviewPoses(entry.at("preview_poses"), asset));
    }
    if (entry.contains("associations") && !entry.at("associations").is_null()) {
      ASSIGN_OR_RETURN(
          asset.associations,
          ParseCustomGfxAssociationsJsonText(entry.at("associations").dump()));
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
