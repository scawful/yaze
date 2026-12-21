#include "app/editor/graphics/catalog_tile_transfer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <set>
#include <string_view>
#include <utility>

#include "app/gfx/types/graphics_sheet_constants.h"
#include "app/gfx/types/snes_tile.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "util/platform_paths.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::editor {
namespace {

constexpr size_t kPixels = 128 * 32;
constexpr size_t kMaxCatalogBytes = 16 * 1024 * 1024;
constexpr size_t kMaxSheetPngBytes = 32 * 1024 * 1024;
constexpr size_t kMaxSheetPixels = 16 * 1024 * 1024;
constexpr size_t kMaxSources = 4096;
constexpr int kMaxAssetPages = 256;
constexpr int kMaxAssetDimension = 2048;
constexpr size_t kMaxAssetPixels = 1024 * 1024;

absl::Status ValidatePixels(const std::vector<uint8_t>& pixels) {
  if (pixels.size() != kPixels ||
      std::any_of(pixels.begin(), pixels.end(),
                  [](uint8_t pixel) { return pixel > 7; })) {
    return absl::InvalidArgumentError(
        "Catalog transfer requires 4096 pixels with indices 0-7");
  }
  return absl::OkStatus();
}

absl::Status ValidateDestination(uint16_t sheet) {
  if (sheet >= gfx::kGraphicsSheetCapacity) {
    return absl::InvalidArgumentError("Destination sheet is out of range");
  }
  if (zelda3::GetGfxSheetStorageKind(sheet) ==
      zelda3::GfxSheetStorageKind::kCompressed2bpp) {
    return absl::InvalidArgumentError(
        "Catalog transfer does not support 2bpp destination sheets");
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> ReadFile(const std::filesystem::path& path,
                                     bool sheet = false,
                                     size_t maximum = 64 * 1024 * 1024) {
  std::error_code error;
  const auto status = std::filesystem::status(path, error);
  if (error || !std::filesystem::exists(status)) {
    if (error == std::errc::permission_denied)
      return absl::PermissionDeniedError("Cannot inspect catalog asset: " +
                                         path.string());
    return absl::NotFoundError("Catalog asset is missing: " + path.string());
  }
  if (!std::filesystem::is_regular_file(status))
    return absl::FailedPreconditionError("Catalog asset is not a file: " +
                                         path.string());
  constexpr auto readable = std::filesystem::perms::owner_read |
                            std::filesystem::perms::group_read |
                            std::filesystem::perms::others_read;
  if ((status.permissions() & readable) == std::filesystem::perms::none)
    return absl::PermissionDeniedError("Catalog asset is unreadable: " +
                                       path.string());
  const auto size = std::filesystem::file_size(path, error);
  if (error) {
    return absl::PermissionDeniedError("Cannot inspect catalog asset size: " +
                                       path.string());
  }
  if ((sheet && size != 1536) || size > maximum) {
    return absl::InvalidArgumentError("Invalid catalog asset size: " +
                                      path.string());
  }
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return absl::PermissionDeniedError("Cannot open catalog asset: " +
                                       path.string());
  std::string bytes(static_cast<size_t>(size), '\0');
  if ((!bytes.empty() && !input.read(bytes.data(), bytes.size())) ||
      input.peek() != std::char_traits<char>::eof()) {
    return absl::DataLossError("Cannot read complete catalog asset: " +
                               path.string());
  }
  return bytes;
}

absl::Status CheckHash(const std::string& bytes, std::string expected) {
  if (expected.size() != 64 ||
      !std::all_of(expected.begin(), expected.end(),
                   [](unsigned char c) { return std::isxdigit(c); })) {
    return absl::InvalidArgumentError("Catalog SHA256 must have 64 hex digits");
  }
  std::transform(expected.begin(), expected.end(), expected.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  if (core::ComputeSourceArtifactSha256(bytes) != expected) {
    return absl::DataLossError("Catalog asset SHA256 mismatch");
  }
  return absl::OkStatus();
}

size_t PixelOffset(int tile, int x, int y) {
  return ((tile / 16) * 8 + y) * 128 + (tile % 16) * 8 + x;
}

using Json = nlohmann::json;

absl::StatusOr<std::string> Text(const Json& value) {
  if (!value.is_string() || value.get_ref<const std::string&>().empty() ||
      value.get_ref<const std::string&>().size() > 4096 ||
      value.get_ref<const std::string&>().find('\0') != std::string::npos)
    return absl::InvalidArgumentError("Invalid catalog text field");
  return value.get<std::string>();
}

absl::StatusOr<int> Integer(const Json& value, int minimum, int maximum) {
  if (!value.is_number_integer() || value < minimum || value > maximum)
    return absl::InvalidArgumentError("Catalog integer is outside its range");
  return value.get<int>();
}

// Research catalogs carry optional notes of varying shape; only usable text
// is retained.
std::string OptionalText(const Json& reference, const char* key) {
  if (!reference.contains(key))
    return {};
  auto text = Text(reference.at(key));
  return text.ok() ? *std::move(text) : std::string();
}

CatalogResourceKind ResolveResourceKind(const Json& reference,
                                        const std::string& category) {
  static constexpr std::pair<const char*, CatalogResourceKind> kNames[] = {
      {"overworld-tile", CatalogResourceKind::kOverworldTile},
      {"dungeon-tile", CatalogResourceKind::kDungeonTile},
      {"interior-tile", CatalogResourceKind::kInteriorTile},
      {"sprite-pose", CatalogResourceKind::kSpritePose},
      {"other-sheet", CatalogResourceKind::kOtherSheet}};
  static constexpr std::pair<const char*, CatalogResourceKind> kCategories[] = {
      {"overworld", CatalogResourceKind::kOverworldTile},
      {"dungeon", CatalogResourceKind::kDungeonTile},
      {"interior", CatalogResourceKind::kInteriorTile},
      {"sprite", CatalogResourceKind::kSpritePose}};
  const auto explicit_kind = OptionalText(reference, "resource_kind");
  for (const auto& [name, kind] : kNames)
    if (explicit_kind == name)
      return kind;
  for (const auto& [name, kind] : kCategories)
    if (category == name)
      return kind;
  return CatalogResourceKind::kOtherSheet;
}

absl::Status CheckResourcesUnbound(const Json& reference) {
  if (!reference.contains("resources_bound") ||
      reference.at("resources_bound").is_null())
    return absl::OkStatus();
  if (!reference.at("resources_bound").is_boolean())
    return absl::InvalidArgumentError(
        "Catalog resources_bound must be a boolean");
  if (reference.at("resources_bound").get<bool>())
    return absl::FailedPreconditionError(
        "Catalog art resources must remain unbound");
  return absl::OkStatus();
}

void ReadResearchProvenance(const Json& reference, CatalogSheetSource& source) {
  const std::pair<const char*, std::string*> fields[] = {
      {"notes", &source.notes},
      {"conversion", &source.conversion},
      {"behavior_status", &source.behavior_status},
      {"provenance_status", &source.provenance_status},
      {"identification_confidence", &source.identification_confidence},
      {"source_url", &source.source_url}};
  for (const auto& [key, target] : fields)
    *target = OptionalText(reference, key);
  source.color_reduction = reference.contains("color_reduction") &&
                           reference.at("color_reduction").is_boolean() &&
                           reference.at("color_reduction").get<bool>();
  source.resource_kind = ResolveResourceKind(reference, source.category);
}

absl::Status ReadCatalogAssociations(const Json& reference,
                                     CatalogSheetSource& source) {
  source.status = OptionalText(reference, "status");
  if (reference.contains("linked_maps") &&
      !reference.at("linked_maps").is_null()) {
    ASSIGN_OR_RETURN(source.linked_maps,
                     core::ParseAssociationLinksJsonText(
                         reference.at("linked_maps").dump(), 0xFFFF));
  }
  if (reference.contains("linked_rooms") &&
      !reference.at("linked_rooms").is_null()) {
    ASSIGN_OR_RETURN(source.linked_rooms,
                     core::ParseAssociationLinksJsonText(
                         reference.at("linked_rooms").dump(), 0xFFFF));
  }
  if (reference.contains("linked_sprites") &&
      !reference.at("linked_sprites").is_null()) {
    ASSIGN_OR_RETURN(source.linked_sprites,
                     core::ParseAssociationLinksJsonText(
                         reference.at("linked_sprites").dump(), 0xFFFF));
  }
  if (reference.contains("linked_sheets") &&
      !reference.at("linked_sheets").is_null()) {
    ASSIGN_OR_RETURN(source.linked_sheets,
                     core::ParseAssociationLinksJsonText(
                         reference.at("linked_sheets").dump(), 0xFFFF));
  }
  if (reference.contains("planning_targets") &&
      !reference.at("planning_targets").is_null()) {
    ASSIGN_OR_RETURN(source.planning_targets,
                     core::ParsePlanningTargetsJsonText(
                         reference.at("planning_targets").dump()));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::filesystem::path> ContainedPath(
    const std::filesystem::path& root, const std::string& name) {
  namespace fs = std::filesystem;
  const fs::path configured(name);
  if (name.empty() || name.find('\0') != std::string::npos ||
      (!configured.is_absolute() && (name.find('\\') != std::string::npos ||
                                     name.find(':') != std::string::npos)))
    return absl::InvalidArgumentError("Invalid catalog payload path");
  for (const auto& part : configured)
    if (part == "..")
      return absl::InvalidArgumentError(
          "Catalog payload path contains traversal");
  const auto candidate = (root / configured).lexically_normal();
  const auto lexical_mismatch = std::mismatch(
      root.begin(), root.end(), candidate.begin(), candidate.end());
  if (lexical_mismatch.first != root.end())
    return absl::InvalidArgumentError("Catalog payload escapes its asset root");
  std::error_code error;
  const auto path = fs::canonical(candidate, error);
  if (error) {
    if (error == std::errc::permission_denied)
      return absl::PermissionDeniedError("Cannot resolve catalog payload: " +
                                         name);
    return absl::NotFoundError("Catalog payload is missing: " + name);
  }
  const auto mismatch =
      std::mismatch(root.begin(), root.end(), path.begin(), path.end());
  if (mismatch.first != root.end())
    return absl::InvalidArgumentError("Catalog payload escapes its asset root");
  return path;
}

absl::Status ValidatePage(const CatalogSheetSource& source) {
  if ((source.bpp != 3 && source.bpp != 4) ||
      source.indexed_pixels.size() != kPixels ||
      std::any_of(source.indexed_pixels.begin(), source.indexed_pixels.end(),
                  [&](uint8_t pixel) { return pixel >= (1 << source.bpp); }))
    return absl::InvalidArgumentError("Invalid indexed catalog page/depth");
  if (!source.palette.empty() &&
      (source.palette.size() != static_cast<size_t>(1 << source.bpp) ||
       std::any_of(source.palette.begin(), source.palette.end(),
                   [](uint16_t color) { return color > 0x7fff; })))
    return absl::InvalidArgumentError("Invalid catalog page palette");
  return absl::OkStatus();
}

absl::Status ValidateAssembly(const CatalogSheetSource& source) {
  if (source.page_count < 1 || source.page_count > kMaxAssetPages ||
      source.pixel_width < 8 || source.pixel_width > kMaxAssetDimension ||
      source.pixel_height < 8 || source.pixel_height > kMaxAssetDimension ||
      source.pixel_width % 8 || source.pixel_height % 8 ||
      static_cast<size_t>(source.pixel_width) * source.pixel_height >
          kMaxAssetPixels)
    return absl::InvalidArgumentError("Invalid catalog asset dimensions/pages");
  if (source.assembly.empty()) {
    if (source.page_count != 1 || source.pixel_width != 128 ||
        source.pixel_height != 32)
      return absl::InvalidArgumentError(
          "Logical catalog asset requires assembly");
    return absl::OkStatus();
  }
  if (source.assembly.size() > kMaxAssetPixels / 64)
    return absl::InvalidArgumentError("Catalog assembly exceeds cell limit");
  std::set<std::pair<int, int>> positions;
  for (const auto& cell : source.assembly) {
    if (cell.x < 0 || cell.x >= source.pixel_width / 8 || cell.y < 0 ||
        cell.y >= source.pixel_height / 8 || cell.page < 0 ||
        cell.page >= source.page_count || cell.page_tile < 0 ||
        cell.page_tile >= 64 || !positions.insert({cell.x, cell.y}).second)
      return absl::InvalidArgumentError(
          "Invalid or duplicate catalog assembly cell");
  }
  return absl::OkStatus();
}

// The suffix never selects an encoding; the reference bpp does.
absl::Status CheckPlanarPage(const Json& page,
                             const std::filesystem::path& root,
                             CatalogSheetSource& source) {
  ASSIGN_OR_RETURN(auto name, Text(page.at("binary_path")));
  if (!page.contains("binary_sha256"))
    return absl::InvalidArgumentError(
        "Catalog planar page requires binary_sha256");
  ASSIGN_OR_RETURN(auto hash, Text(page.at("binary_sha256")));
  ASSIGN_OR_RETURN(auto path, ContainedPath(root, name));
  ASSIGN_OR_RETURN(auto bytes, ReadFile(path, false, kMaxCatalogBytes));
  RETURN_IF_ERROR(CheckHash(bytes, hash));
  const int bpp = source.bpp;
  if (bytes.size() != static_cast<size_t>(64 * 8 * bpp))
    return absl::InvalidArgumentError(
        "Catalog planar page must hold 64 tiles at " + std::to_string(bpp) +
        "bpp: " + path.string());
  const std::vector<uint8_t> planar(bytes.begin(), bytes.end());
  for (int tile = 0; tile < 64; ++tile) {
    const auto decoded = gfx::UnpackBppTile(planar, tile * 8 * bpp, bpp);
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        if (decoded.data[y * 8 + x] !=
            source.indexed_pixels[PixelOffset(tile, x, y)])
          return absl::DataLossError(
              "Catalog planar page differs from its indexed PNG at " +
              std::to_string(bpp) + "bpp: " + path.string());
  }
  source.binary_path = path.string();
  source.binary_sha256 = core::ComputeSourceArtifactSha256(bytes);
  return absl::OkStatus();
}

absl::Status LoadIndexedReference(const Json& reference,
                                  const std::filesystem::path& root,
                                  const std::string& id,
                                  const std::string& title,
                                  std::vector<CatalogSheetSource>& sources) {
  CatalogSheetSource base;
  base.asset_id = id;
  base.name = title;
  base.source_kind = "indexed-png";
  const std::pair<const char*, std::string*> fields[] = {
      {"group", &base.group},
      {"name", &base.name},
      {"category", &base.category},
      {"material", &base.material},
      {"game", &base.game},
      {"credit", &base.credit},
      {"source_origin", &base.source_origin},
      {"source_sha256", &base.source_sha256}};
  for (const auto& [key, target] : fields)
    if (reference.contains(key)) {
      ASSIGN_OR_RETURN(*target, Text(reference.at(key)));
    }
  if (!base.source_sha256.empty()) {
    // Validate provenance syntax without opening an external source hint.
    if (base.source_sha256.size() != 64 ||
        !std::all_of(base.source_sha256.begin(), base.source_sha256.end(),
                     [](unsigned char c) { return std::isxdigit(c); }))
      return absl::InvalidArgumentError("Invalid catalog source SHA256");
  }
  if (reference.contains("bpp")) {
    ASSIGN_OR_RETURN(base.bpp, Integer(reference.at("bpp"), 3, 4));
  }
  RETURN_IF_ERROR(CheckResourcesUnbound(reference));
  ReadResearchProvenance(reference, base);
  RETURN_IF_ERROR(ReadCatalogAssociations(reference, base));
  if (reference.contains("physical_binding") &&
      !reference.at("physical_binding").is_null() &&
      reference.at("physical_binding") != "UNBOUND")
    return absl::FailedPreconditionError(
        "Catalog art resources must remain UNBOUND");
  if (reference.contains("palette_bgr555")) {
    const auto& palette = reference.at("palette_bgr555");
    if (!palette.is_array() || palette.size() != size_t(1 << base.bpp))
      return absl::InvalidArgumentError(
          "Catalog palette does not match its depth");
    for (const auto& color : palette) {
      ASSIGN_OR_RETURN(int word, Integer(color, 0, 0x7fff));
      base.palette.push_back(static_cast<uint16_t>(word));
    }
  }
  Json pages;
  if (reference.contains("pages")) {
    pages = reference.at("pages");
    if (!pages.is_array() || pages.empty() || pages.size() > kMaxAssetPages)
      return absl::InvalidArgumentError("Catalog requires 1-256 indexed pages");
  } else {
    pages = Json::array({{{"path", reference.at("indexed_path")},
                          {"sha256", reference.at("indexed_sha256")}}});
  }
  base.page_count = static_cast<int>(pages.size());
  if (sources.size() + pages.size() > kMaxSources)
    return absl::ResourceExhaustedError("Catalog exceeds source page limit");
  if (reference.contains("pixel_size")) {
    const auto& size = reference.at("pixel_size");
    if (!size.is_array() || size.size() != 2)
      return absl::InvalidArgumentError(
          "Catalog pixel_size requires width/height");
    ASSIGN_OR_RETURN(base.pixel_width, Integer(size[0], 8, kMaxAssetDimension));
    ASSIGN_OR_RETURN(base.pixel_height,
                     Integer(size[1], 8, kMaxAssetDimension));
  }
  if (reference.contains("assembly")) {
    const auto& assembly = reference.at("assembly");
    if (!assembly.is_array() || assembly.size() > kMaxAssetPixels / 64)
      return absl::InvalidArgumentError("Invalid catalog assembly array");
    for (const auto& item : assembly) {
      CatalogAssemblyCell cell;
      ASSIGN_OR_RETURN(cell.x,
                       Integer(item.at("x"), 0, kMaxAssetDimension / 8));
      ASSIGN_OR_RETURN(cell.y,
                       Integer(item.at("y"), 0, kMaxAssetDimension / 8));
      ASSIGN_OR_RETURN(cell.page,
                       Integer(item.at("page"), 0, kMaxAssetPages - 1));
      ASSIGN_OR_RETURN(cell.page_tile, Integer(item.at("page_tile"), 0, 63));
      for (const auto& [key, target] :
           std::vector<std::pair<const char*, bool*>>{{"h", &cell.h},
                                                      {"v", &cell.v}}) {
        if (item.contains(key)) {
          if (!item.at(key).is_boolean())
            return absl::InvalidArgumentError("Catalog flips must be booleans");
          *target = item.at(key).get<bool>();
        }
      }
      base.assembly.push_back(cell);
    }
  }
  RETURN_IF_ERROR(ValidateAssembly(base));
  size_t retained_cells = base.assembly.size() * pages.size();
  for (const auto& source : sources)
    retained_cells += source.assembly.size();
  if (retained_cells > 256 * 1024)
    return absl::ResourceExhaustedError(
        "Catalog exceeds retained assembly cell limit");
  if (reference.contains("preview_path")) {
    ASSIGN_OR_RETURN(auto name, Text(reference.at("preview_path")));
    ASSIGN_OR_RETURN(auto path, ContainedPath(root, name));
    ASSIGN_OR_RETURN(auto bytes, ReadFile(path, false, kMaxCatalogBytes));
    if (reference.contains("preview_sha256")) {
      ASSIGN_OR_RETURN(auto hash, Text(reference.at("preview_sha256")));
      RETURN_IF_ERROR(CheckHash(bytes, hash));
    }
    ASSIGN_OR_RETURN(auto png, util::DecodePng(std::vector<uint8_t>(
                                   bytes.begin(), bytes.end())));
    if (static_cast<size_t>(png.width) * png.height > kMaxAssetPixels)
      return absl::InvalidArgumentError(
          "Catalog source preview exceeds pixel limit");
    base.preview_path = path.string();
  }
  std::vector<CatalogSheetSource> loaded;
  for (size_t page = 0; page < pages.size(); ++page) {
    ASSIGN_OR_RETURN(auto name, Text(pages[page].at("path")));
    ASSIGN_OR_RETURN(auto hash, Text(pages[page].at("sha256")));
    ASSIGN_OR_RETURN(auto path, ContainedPath(root, name));
    ASSIGN_OR_RETURN(auto bytes, ReadFile(path, false, kMaxCatalogBytes));
    RETURN_IF_ERROR(CheckHash(bytes, hash));
    ASSIGN_OR_RETURN(auto png, util::DecodePng(std::vector<uint8_t>(
                                   bytes.begin(), bytes.end())));
    if (!png.indexed || png.width != 128 || png.height != 32)
      return absl::InvalidArgumentError(
          "Catalog PNG page must be indexed 128x32");
    if (std::any_of(png.indices.begin(), png.indices.end(),
                    [&](uint8_t index) { return index >= png.palette.size(); }))
      return absl::InvalidArgumentError(
          "Catalog PNG pixel references an undefined palette entry");
    if (std::find(png.indices.begin(), png.indices.end(), 0) !=
            png.indices.end() &&
        png.palette[0][3] != 0)
      return absl::InvalidArgumentError(
          "Catalog PNG index0 must be transparent when used");
    CatalogSheetSource source = base;
    source.id =
        base.page_count == 1 ? id : id + ".page-" + std::to_string(page);
    source.title = base.page_count == 1
                       ? title
                       : title + " (page " + std::to_string(page + 1) + "/" +
                             std::to_string(base.page_count) + ")";
    source.source_path = path.string();
    source.page_sha256 = core::ComputeSourceArtifactSha256(bytes);
    source.page = static_cast<int>(page);
    source.indexed_pixels = std::move(png.indices);
    std::vector<uint16_t> png_palette(size_t(1 << source.bpp), 0);
    for (size_t i = 0; i < png_palette.size() && i < png.palette.size(); ++i) {
      const auto& color = png.palette[i];
      if ((i != 0 && color[3] != 255) ||
          (i == 0 && color[3] != 0 && color[3] != 255))
        return absl::InvalidArgumentError(
            "Catalog palette alpha must be binary index0 transparency");
      png_palette[i] = uint16_t((color[0] >> 3) | ((color[1] >> 3) << 5) |
                                ((color[2] >> 3) << 10));
    }
    if (!base.palette.empty() && base.palette != png_palette)
      return absl::InvalidArgumentError(
          "Catalog PNG palette differs from declared BGR555 palette");
    source.palette = std::move(png_palette);
    if (source.source_sha256.empty())
      source.source_sha256 = source.page_sha256;
    RETURN_IF_ERROR(ValidatePage(source));
    if (pages[page].contains("binary_path"))
      RETURN_IF_ERROR(CheckPlanarPage(pages[page], root, source));
    if (!loaded.empty() && loaded.front().palette != source.palette)
      return absl::InvalidArgumentError(
          "Catalog assembly pages use different palettes");
    loaded.push_back(std::move(source));
  }
  sources.insert(sources.end(), std::make_move_iterator(loaded.begin()),
                 std::make_move_iterator(loaded.end()));
  return absl::OkStatus();
}

bool ContainsFolded(std::string value, std::string needle) {
  const auto lower = [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  };
  std::transform(value.begin(), value.end(), value.begin(), lower);
  std::transform(needle.begin(), needle.end(), needle.begin(), lower);
  return value.find(needle) != std::string::npos;
}

// ---------------------------------------------------------------------------
// MCGFX & GBC Object Catalog v1 Helpers
// ---------------------------------------------------------------------------

constexpr std::array<const char*, 4> kValidSymmetryModes = {
    "full", "mirror_h_half", "mirror_v_half", "subtile_8px"};

bool IsValidSymmetryMode(const std::string& mode) {
  return std::find(kValidSymmetryModes.begin(), kValidSymmetryModes.end(),
                   mode) != kValidSymmetryModes.end();
}

const char* FindEntryContainerKey(const Json& doc) {
  if (!doc.is_object())
    return nullptr;
  for (const char* key : core::kMcgfxEntryKeys) {
    if (doc.contains(key) && doc.at(key).is_array())
      return key;
  }
  return nullptr;
}

template <typename JsonT>
const char* FindOrderedEntryContainerKey(const JsonT& doc) {
  if (!doc.is_object())
    return nullptr;
  for (const char* key : core::kMcgfxEntryKeys) {
    if (doc.contains(key) && doc.at(key).is_array())
      return key;
  }
  return nullptr;
}

bool IsMcgfxObjectCatalogDoc(const Json& doc) {
  if (!doc.is_object() || doc.contains("references"))
    return false;
  if (FindEntryContainerKey(doc) == nullptr)
    return false;
  return doc.contains("sheet_inventory") || doc.contains("schema") ||
         doc.contains("catalog_type") || doc.contains("catalog_name") ||
         doc.contains("schema_version");
}

CatalogResourceKind InferMcgfxResourceKind(const std::string& category,
                                           const std::string& catalog_hint) {
  const std::string cat = [&] {
    std::string out = category;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return out;
  }();
  if (cat.find("sprite") != std::string::npos)
    return CatalogResourceKind::kSpritePose;
  if (cat.find("overworld") != std::string::npos)
    return CatalogResourceKind::kOverworldTile;
  if (ContainsFolded(catalog_hint, "dungeon"))
    return CatalogResourceKind::kDungeonTile;
  if (ContainsFolded(catalog_hint, "interior") || cat == "furniture" ||
      cat == "banners" || cat == "carpets" || cat == "bookshelves" ||
      cat == "windows" || cat == "ladders")
    return CatalogResourceKind::kInteriorTile;
  if (cat == "walls" || cat == "wall_sets" || cat == "doors" ||
      cat == "doorways" || cat == "stairs" || cat == "staircases" ||
      cat == "switches" || cat == "blocks" || cat == "locks_blocks" ||
      cat == "rocks" || cat == "pillars" || cat == "arches" ||
      cat == "floors" || cat == "props")
    return CatalogResourceKind::kDungeonTile;
  return CatalogResourceKind::kOtherSheet;
}

struct DecodedSheetRgba {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
};

struct SheetCacheKey {
  std::string path;
  uintmax_t size = 0;
  int64_t mtime = 0;
  bool operator==(const SheetCacheKey& other) const = default;
};

absl::StatusOr<std::shared_ptr<const DecodedSheetRgba>> DecodeSheetRgba(
    const std::filesystem::path& path, bool use_cache) {
  std::error_code ec;
  const auto canonical = std::filesystem::weakly_canonical(path, ec);
  const std::string key_path =
      ec ? path.lexically_normal().string() : canonical.string();
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size == 0 || size > kMaxSheetPngBytes) {
    return absl::NotFoundError("Missing or oversized sheet PNG: " +
                               path.string());
  }
  const auto ftime = std::filesystem::last_write_time(path, ec);
  const int64_t mtime = ec ? 0 : ftime.time_since_epoch().count();
  const SheetCacheKey key{key_path, size, mtime};

  struct CacheEntry {
    SheetCacheKey key;
    std::shared_ptr<const DecodedSheetRgba> image;
  };
  static auto* cache_mutex = new std::mutex();
  static auto* cache = new std::list<CacheEntry>();
  constexpr size_t kMaxCachedSheets = 16;

  if (use_cache) {
    std::lock_guard<std::mutex> lock(*cache_mutex);
    for (auto it = cache->begin(); it != cache->end(); ++it) {
      if (it->key == key) {
        cache->splice(cache->begin(), *cache, it);
        return it->image;
      }
    }
  }

  ASSIGN_OR_RETURN(auto bytes, ReadFile(path, false, kMaxSheetPngBytes));
  std::vector<uint8_t> raw(bytes.begin(), bytes.end());
  ASSIGN_OR_RETURN(auto png, util::DecodePng(raw));
  if (png.width <= 0 || png.height <= 0 ||
      static_cast<uint64_t>(png.width) * png.height > kMaxSheetPixels) {
    return absl::InvalidArgumentError("Invalid PNG sheet dimensions: " +
                                      path.string());
  }

  auto decoded = std::make_shared<DecodedSheetRgba>();
  decoded->width = png.width;
  decoded->height = png.height;
  decoded->rgba.resize(static_cast<size_t>(png.width) * png.height * 4, 0);
  if (png.indexed) {
    const size_t pixel_count = static_cast<size_t>(png.width) * png.height;
    if (png.indices.size() != pixel_count) {
      return absl::InvalidArgumentError("Invalid indexed PNG buffer: " +
                                        path.string());
    }
    for (size_t i = 0; i < pixel_count; ++i) {
      const uint8_t idx = png.indices[i];
      if (idx >= png.palette.size()) {
        return absl::InvalidArgumentError(
            "Indexed PNG references undefined palette entry: " + path.string());
      }
      const auto& col = png.palette[idx];
      decoded->rgba[i * 4 + 0] = col[0];
      decoded->rgba[i * 4 + 1] = col[1];
      decoded->rgba[i * 4 + 2] = col[2];
      decoded->rgba[i * 4 + 3] = col[3];
    }
  } else {
    if (png.rgba.size() != decoded->rgba.size()) {
      return absl::InvalidArgumentError("Invalid RGBA PNG buffer: " +
                                        path.string());
    }
    decoded->rgba = std::move(png.rgba);
  }

  if (use_cache) {
    std::lock_guard<std::mutex> lock(*cache_mutex);
    cache->push_front({key, decoded});
    while (cache->size() > kMaxCachedSheets) {
      cache->pop_back();
    }
  }
  return decoded;
}

struct McgfxSheetResolver {
  std::filesystem::path catalog_dir;
  std::vector<std::filesystem::path> search_dirs;
  std::map<std::string, std::filesystem::path> inventory_paths;
  std::vector<std::pair<std::string, std::filesystem::path>> source_roots;

  // Only this named catalog token is supported. Do not expand arbitrary
  // variables or let a library reference fall through to a same-named file.
  static constexpr std::string_view kLibrary = "$OOS_REFERENCE_LIBRARY/";
  static std::filesystem::path LibraryPath(const std::string& value) {
    if (!value.starts_with(kLibrary))
      return value;
    const char* override_root = std::getenv("OOS_REFERENCE_LIBRARY");
    auto root = override_root && *override_root
                    ? std::filesystem::path(override_root)
                    : util::PlatformPaths::GetHomeDirectory() / "Zelda" /
                          "ReferenceLibrary";
    if (!root.is_absolute())
      return {};
    std::error_code ec;
    root = std::filesystem::canonical(root, ec);
    if (ec)
      return {};
    auto result = ContainedPath(root, value.substr(kLibrary.size()));
    return result.ok() ? *result : std::filesystem::path{};
  }

  void IndexInventoryPath(const std::string& key, const std::string& raw_path) {
    if (raw_path.empty())
      return;
    std::filesystem::path p = LibraryPath(raw_path);
    if (p.empty()) {
      if (!key.empty())
        inventory_paths[key].clear();
      return;
    }
    if (p.is_relative() && !std::filesystem::exists(p)) {
      const auto rel = (catalog_dir / p).lexically_normal();
      if (std::filesystem::exists(rel))
        p = rel;
    }
    std::error_code ec;
    if (std::filesystem::is_directory(p, ec)) {
      search_dirs.push_back(p);
      return;
    }
    if (!key.empty())
      inventory_paths[key] = p;
    inventory_paths[p.string()] = p;
    if (p.has_filename())
      inventory_paths[p.filename().string()] = p;
  }

  void InitFromDoc(const Json& doc, const std::filesystem::path& dir) {
    catalog_dir = dir;
    if (doc.contains("source_roots") && doc.at("source_roots").is_object()) {
      for (const auto& [prefix, val] : doc.at("source_roots").items()) {
        if (val.is_string() && !val.get<std::string>().empty()) {
          auto root = LibraryPath(val.get<std::string>());
          if (!root.empty() && root.is_relative())
            root = catalog_dir / root;
          source_roots.emplace_back(prefix, root);
          if (!root.empty())
            search_dirs.push_back(root);
        }
      }
    }
    if (doc.contains("sheet_inventory")) {
      const auto& inv = doc.at("sheet_inventory");
      if (inv.is_object()) {
        for (const auto& [key, val] : inv.items()) {
          if (val.is_object() && val.contains("path") &&
              val.at("path").is_string()) {
            IndexInventoryPath(key, val.at("path").get<std::string>());
          } else if (val.is_array()) {
            for (const auto& item : val) {
              if (item.is_object() && item.contains("path") &&
                  item.at("path").is_string()) {
                const std::string item_id =
                    (item.contains("id") && item.at("id").is_string())
                        ? item.at("id").get<std::string>()
                        : std::string();
                IndexInventoryPath(item_id, item.at("path").get<std::string>());
              }
            }
          }
        }
      } else if (inv.is_array()) {
        for (const auto& item : inv) {
          if (item.is_object() && item.contains("path") &&
              item.at("path").is_string()) {
            const std::string item_id =
                (item.contains("id") && item.at("id").is_string())
                    ? item.at("id").get<std::string>()
                    : std::string();
            IndexInventoryPath(item_id, item.at("path").get<std::string>());
          }
        }
      }
    }
    // Discover ReferenceLibrary roots from inventory paths if present.
    std::set<std::string> seen_dirs;
    for (const auto& [k, p] : inventory_paths) {
      const std::string ps = p.string();
      const auto pos = ps.find("ReferenceLibrary");
      if (pos != std::string::npos) {
        const auto ref_root = std::filesystem::path(ps.substr(0, pos + 16));
        for (const auto& sub :
             {ref_root,
              ref_root / "sources" / "documents-zelda" / "Graphics" / "MCGFX",
              ref_root / "sources" / "documents-zelda" / "SePH Folder" /
                  "Christmas_Present_2" / "_MC Style",
              ref_root / "sources" / "documents-zelda" / "Graphics" / "oracle",
              ref_root.parent_path() / "Zelda"}) {
          if (seen_dirs.insert(sub.string()).second &&
              std::filesystem::is_directory(sub)) {
            search_dirs.push_back(sub);
          }
        }
      }
    }
  }

  std::string Resolve(const std::string& sheet_ref) const {
    if (sheet_ref.empty() || sheet_ref.rfind("oracles-disasm:", 0) == 0)
      return {};
    auto is_file = [](const std::filesystem::path& p) {
      std::error_code ec;
      return std::filesystem::is_regular_file(p, ec);
    };
    const std::filesystem::path ref_path(sheet_ref);
    const std::string base = ref_path.filename().string();

    if (sheet_ref.starts_with(kLibrary)) {
      const auto resolved = LibraryPath(sheet_ref);
      return is_file(resolved) ? resolved.string() : std::string();
    }

    if (const auto it = inventory_paths.find(sheet_ref);
        it != inventory_paths.end()) {
      if (it->second.empty())
        return {};
      if (is_file(it->second))
        return it->second.lexically_normal().string();
    }
    if (!base.empty()) {
      if (const auto it = inventory_paths.find(base);
          it != inventory_paths.end() && is_file(it->second)) {
        return it->second.lexically_normal().string();
      }
    }
    for (const auto& [prefix, root] : source_roots) {
      if (sheet_ref.rfind(prefix + "/", 0) == 0) {
        if (root.empty())
          return {};
        std::error_code ec;
        const auto dir = std::filesystem::canonical(root, ec);
        if (ec)
          return {};
        auto cand = ContainedPath(dir, sheet_ref.substr(prefix.size() + 1));
        if (cand.ok() && is_file(*cand))
          return cand->string();
        return {};
      }
    }
    if (ref_path.is_absolute() && is_file(ref_path))
      return ref_path.lexically_normal().string();

    // Check catalog_dir and up to 4 ancestor directories (covers repo-relative
    // Data/graphics/... paths from Data/graphics/mcgfx_catalog).
    std::filesystem::path probe = catalog_dir;
    for (int depth = 0; depth < 5 && !probe.empty(); ++depth) {
      const auto cand = (probe / ref_path).lexically_normal();
      if (is_file(cand))
        return cand.string();
      if (probe == probe.parent_path())
        break;
      probe = probe.parent_path();
    }

    // Handle ReferenceLibrary/... or basename fallback in discovered search dirs.
    std::vector<std::string> rel_candidates;
    if (const auto pos = sheet_ref.find("ReferenceLibrary/");
        pos != std::string::npos) {
      rel_candidates.push_back(sheet_ref.substr(pos + 17));
    }
    if (!base.empty())
      rel_candidates.push_back(base);

    for (const auto& sdir : search_dirs) {
      for (const auto& rel : rel_candidates) {
        const auto cand = (sdir / rel).lexically_normal();
        if (is_file(cand))
          return cand.string();
      }
      if (!base.empty()) {
        const std::string stem = ref_path.stem().string();
        std::error_code ec;
        if (!stem.empty() && std::filesystem::is_directory(sdir, ec)) {
          for (const auto& entry :
               std::filesystem::directory_iterator(sdir, ec)) {
            if (!entry.is_regular_file(ec))
              continue;
            const std::string fname = entry.path().filename().string();
            if (fname.size() >= stem.size() + 4 &&
                fname.compare(fname.size() - 4, 4, ".png") == 0 &&
                fname.compare(fname.size() - 4 - stem.size(), stem.size(),
                              stem) == 0) {
              return entry.path().lexically_normal().string();
            }
          }
        }
      }
    }
    return {};
  }
};

using RgbKey = std::array<uint8_t, 3>;

bool HasRgbKey(const std::vector<RgbKey>& keys, uint8_t r, uint8_t g,
               uint8_t b) {
  for (const auto& k : keys) {
    if (k[0] == r && k[1] == g && k[2] == b)
      return true;
  }
  return false;
}

void FloodClearBorderRgba(std::vector<uint8_t>& rgba, int w, int h,
                          const std::vector<RgbKey>& keys) {
  if (w <= 0 || h <= 0)
    return;
  std::vector<uint8_t> seen(static_cast<size_t>(w) * h, 0);
  std::deque<std::pair<int, int>> q;
  for (int x = 0; x < w; ++x) {
    q.emplace_back(x, 0);
    q.emplace_back(x, h - 1);
  }
  for (int y = 0; y < h; ++y) {
    q.emplace_back(0, y);
    q.emplace_back(w - 1, y);
  }
  while (!q.empty()) {
    const auto [x, y] = q.front();
    q.pop_front();
    if (x < 0 || x >= w || y < 0 || y >= h)
      continue;
    const size_t idx = static_cast<size_t>(y) * w + x;
    if (seen[idx])
      continue;
    seen[idx] = 1;
    uint8_t* px = &rgba[idx * 4];
    if (px[3] > 0 && HasRgbKey(keys, px[0], px[1], px[2])) {
      px[0] = px[1] = px[2] = px[3] = 0;
      q.emplace_back(x + 1, y);
      q.emplace_back(x - 1, y);
      q.emplace_back(x, y + 1);
      q.emplace_back(x, y - 1);
    }
  }
}

void StripZebraFillerTiles(std::vector<uint8_t>& rgba, int w, int h) {
  static const std::vector<RgbKey> kFiller = {
      {248, 248, 168}, {248, 248, 248}, {248, 0, 248}};
  for (int ty = 0; ty + 8 <= h; ty += 8) {
    for (int tx = 0; tx + 8 <= w; tx += 8) {
      bool any_opaque = false;
      bool all_filler = true;
      for (int dy = 0; dy < 8 && all_filler; ++dy) {
        for (int dx = 0; dx < 8; ++dx) {
          const uint8_t* px =
              &rgba[(static_cast<size_t>(ty + dy) * w + (tx + dx)) * 4];
          if (px[3] > 0) {
            any_opaque = true;
            if (!HasRgbKey(kFiller, px[0], px[1], px[2])) {
              all_filler = false;
              break;
            }
          }
        }
      }
      if (any_opaque && all_filler) {
        for (int dy = 0; dy < 8; ++dy) {
          for (int dx = 0; dx < 8; ++dx) {
            uint8_t* px =
                &rgba[(static_cast<size_t>(ty + dy) * w + (tx + dx)) * 4];
            px[0] = px[1] = px[2] = px[3] = 0;
          }
        }
      }
    }
  }
}

void CleanMcgfxCropRgba(std::vector<uint8_t>& rgba, int w, int h,
                        const std::string& requested_mode,
                        const std::vector<RgbKey>& extra_keys) {
  if (w <= 0 || h <= 0 || rgba.size() != static_cast<size_t>(w) * h * 4)
    return;

  std::string bg_mode = requested_mode;
  if (bg_mode.empty()) {
    bool has_alpha_zero = false;
    bool has_255_magenta = false;
    bool has_248_magenta = false;
    bool has_white = false;
    for (size_t i = 0; i < rgba.size(); i += 4) {
      if (rgba[i + 3] == 0) {
        has_alpha_zero = true;
      } else if (rgba[i] == 255 && rgba[i + 1] == 0 && rgba[i + 2] == 255) {
        has_255_magenta = true;
      } else if (rgba[i] == 248 && rgba[i + 1] == 0 && rgba[i + 2] == 248) {
        has_248_magenta = true;
      } else if (rgba[i] == 255 && rgba[i + 1] == 255 && rgba[i + 2] == 255) {
        has_white = true;
      }
    }
    if (has_alpha_zero) {
      bg_mode = "alpha";
    } else if (has_255_magenta) {
      bg_mode = "magenta_exact";
    } else if (has_248_magenta) {
      bg_mode = "mcgfx_exact";
    } else if (has_white && rgba[0] == 255 && rgba[1] == 255 &&
               rgba[2] == 255) {
      bg_mode = "mdhc_flood";
    } else {
      bg_mode = "alpha";
    }
  }

  auto strip_exact = [&](const std::vector<RgbKey>& keys) {
    for (size_t i = 0; i < rgba.size(); i += 4) {
      if (rgba[i + 3] > 0 &&
          HasRgbKey(keys, rgba[i], rgba[i + 1], rgba[i + 2])) {
        rgba[i] = rgba[i + 1] = rgba[i + 2] = rgba[i + 3] = 0;
      }
    }
  };

  if (bg_mode == "alpha") {
    std::vector<RgbKey> keys = extra_keys;
    keys.push_back({248, 0, 248});
    strip_exact(keys);
  } else if (bg_mode == "magenta_exact") {
    std::vector<RgbKey> keys = extra_keys;
    keys.push_back({255, 0, 255});
    keys.push_back({248, 0, 248});
    strip_exact(keys);
  } else if (bg_mode == "magenta_flood") {
    std::vector<RgbKey> keys = extra_keys;
    keys.push_back({255, 0, 255});
    keys.push_back({248, 0, 248});
    FloodClearBorderRgba(rgba, w, h, keys);
  } else if (bg_mode == "mdhc_flood") {
    std::vector<RgbKey> keys = extra_keys;
    keys.push_back({255, 255, 255});
    keys.push_back({254, 254, 254});
    keys.push_back({168, 203, 177});
    keys.push_back({248, 248, 248});
    keys.push_back({248, 0, 248});
    FloodClearBorderRgba(rgba, w, h, keys);
  } else if (bg_mode == "mdhc_white") {
    std::vector<RgbKey> keys = extra_keys;
    keys.push_back({255, 255, 255});
    keys.push_back({254, 254, 254});
    keys.push_back({248, 0, 248});
    strip_exact(keys);
  } else if (bg_mode == "mcgfx_zebra_flood") {
    StripZebraFillerTiles(rgba, w, h);
    std::vector<RgbKey> keys = extra_keys;
    keys.push_back({248, 248, 168});
    keys.push_back({255, 0, 255});
    keys.push_back({248, 0, 248});
    FloodClearBorderRgba(rgba, w, h, keys);
    strip_exact({{248, 248, 168}, {255, 0, 255}, {248, 0, 248}});
  } else {
    // mcgfx_zebra_magenta, mcgfx_solid, mcgfx_exact, or unknown fallback.
    StripZebraFillerTiles(rgba, w, h);
    std::vector<RgbKey> keys = extra_keys;
    keys.push_back({248, 248, 168});
    keys.push_back({255, 0, 255});
    keys.push_back({248, 0, 248});
    strip_exact(keys);
  }
}

std::vector<uint8_t> CropRgbaRect(const DecodedSheetRgba& sheet, int x, int y,
                                  int w, int h) {
  std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4, 0);
  const int sx0 = std::max(0, x);
  const int sy0 = std::max(0, y);
  const int sx1 = std::min(sheet.width, x + w);
  const int sy1 = std::min(sheet.height, y + h);
  for (int sy = sy0; sy < sy1; ++sy) {
    const int dy = sy - y;
    for (int sx = sx0; sx < sx1; ++sx) {
      const int dx = sx - x;
      const size_t sidx = (static_cast<size_t>(sy) * sheet.width + sx) * 4;
      const size_t didx = (static_cast<size_t>(dy) * w + dx) * 4;
      out[didx + 0] = sheet.rgba[sidx + 0];
      out[didx + 1] = sheet.rgba[sidx + 1];
      out[didx + 2] = sheet.rgba[sidx + 2];
      out[didx + 3] = sheet.rgba[sidx + 3];
    }
  }
  return out;
}

void TransformRgbaInPlace(std::vector<uint8_t>& rgba, int& w, int& h,
                          bool hflip, bool vflip, int rotate_deg) {
  if (w <= 0 || h <= 0)
    return;
  if (hflip) {
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w / 2; ++x) {
        const size_t a = (static_cast<size_t>(y) * w + x) * 4;
        const size_t b = (static_cast<size_t>(y) * w + (w - 1 - x)) * 4;
        for (int c = 0; c < 4; ++c)
          std::swap(rgba[a + c], rgba[b + c]);
      }
    }
  }
  if (vflip) {
    for (int y = 0; y < h / 2; ++y) {
      for (int x = 0; x < w; ++x) {
        const size_t a = (static_cast<size_t>(y) * w + x) * 4;
        const size_t b = (static_cast<size_t>(h - 1 - y) * w + x) * 4;
        for (int c = 0; c < 4; ++c)
          std::swap(rgba[a + c], rgba[b + c]);
      }
    }
  }
  const int norm_rot = ((rotate_deg % 360) + 360) % 360;
  if (norm_rot == 90) {
    // Match PIL Image.rotate(90, expand=True): 90 degrees counter-clockwise.
    std::vector<uint8_t> rotated(rgba.size(), 0);
    const int new_w = h;
    const int new_h = w;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const int nx = y;
        const int ny = w - 1 - x;
        const size_t sidx = (static_cast<size_t>(y) * w + x) * 4;
        const size_t didx = (static_cast<size_t>(ny) * new_w + nx) * 4;
        std::copy_n(&rgba[sidx], 4, &rotated[didx]);
      }
    }
    rgba = std::move(rotated);
    w = new_w;
    h = new_h;
  } else if (norm_rot == 180) {
    TransformRgbaInPlace(rgba, w, h, true, true, 0);
  } else if (norm_rot == 270) {
    std::vector<uint8_t> rotated(rgba.size(), 0);
    const int new_w = h;
    const int new_h = w;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const int nx = h - 1 - y;
        const int ny = x;
        const size_t sidx = (static_cast<size_t>(y) * w + x) * 4;
        const size_t didx = (static_cast<size_t>(ny) * new_w + nx) * 4;
        std::copy_n(&rgba[sidx], 4, &rotated[didx]);
      }
    }
    rgba = std::move(rotated);
    w = new_w;
    h = new_h;
  }
}

void BlitRgbaOver(std::vector<uint8_t>& dst, int dst_w, int dst_h,
                  const std::vector<uint8_t>& src, int src_w, int src_h, int dx,
                  int dy, bool respect_alpha = true) {
  for (int y = 0; y < src_h; ++y) {
    const int ty = dy + y;
    if (ty < 0 || ty >= dst_h)
      continue;
    for (int x = 0; x < src_w; ++x) {
      const int tx = dx + x;
      if (tx < 0 || tx >= dst_w)
        continue;
      const size_t sidx = (static_cast<size_t>(y) * src_w + x) * 4;
      if (respect_alpha && src[sidx + 3] == 0)
        continue;
      const size_t didx = (static_cast<size_t>(ty) * dst_w + tx) * 4;
      std::copy_n(&src[sidx], 4, &dst[didx]);
    }
  }
}

void QuantizePreviewRgbaTo3bpp(CatalogAssetPreview& preview) {
  const size_t pixel_count =
      static_cast<size_t>(preview.width) * preview.height;
  preview.bpp = 3;
  preview.palette.assign(8, 0);
  preview.indexed_pixels.assign(pixel_count, 0);
  if (!preview.is_rgba || preview.rgba_pixels.size() != pixel_count * 4 ||
      pixel_count == 0) {
    return;
  }

  struct WeightedColor {
    uint8_t r, g, b;
    uint16_t bgr555;
    uint32_t count;
  };
  std::map<uint16_t, WeightedColor> hist;
  for (size_t i = 0; i < pixel_count; ++i) {
    const uint8_t* px = &preview.rgba_pixels[i * 4];
    if (px[3] < 128)
      continue;
    const uint16_t bgr = static_cast<uint16_t>(
        (px[0] >> 3) | ((px[1] >> 3) << 5) | ((px[2] >> 3) << 10));
    auto it = hist.find(bgr);
    if (it == hist.end()) {
      hist.emplace(
          bgr, WeightedColor{static_cast<uint8_t>((px[0] >> 3) * 8),
                             static_cast<uint8_t>((px[1] >> 3) * 8),
                             static_cast<uint8_t>((px[2] >> 3) * 8), bgr, 1});
    } else {
      ++it->second.count;
    }
  }
  if (hist.empty())
    return;

  std::vector<WeightedColor> palette_colors;
  if (hist.size() <= 7) {
    for (const auto& [bgr, wc] : hist)
      palette_colors.push_back(wc);
    std::sort(palette_colors.begin(), palette_colors.end(),
              [](const WeightedColor& a, const WeightedColor& b) {
                return a.count != b.count ? a.count > b.count
                                          : a.bgr555 < b.bgr555;
              });
  } else {
    std::vector<std::vector<WeightedColor>> buckets(1);
    buckets[0].reserve(hist.size());
    for (const auto& [bgr, wc] : hist)
      buckets[0].push_back(wc);
    while (buckets.size() < 7) {
      int best_idx = -1;
      int best_range = -1;
      int best_channel = 0;
      for (size_t bi = 0; bi < buckets.size(); ++bi) {
        const auto& b = buckets[bi];
        if (b.size() < 2)
          continue;
        uint8_t min_c[3] = {255, 255, 255};
        uint8_t max_c[3] = {0, 0, 0};
        for (const auto& wc : b) {
          min_c[0] = std::min(min_c[0], wc.r);
          max_c[0] = std::max(max_c[0], wc.r);
          min_c[1] = std::min(min_c[1], wc.g);
          max_c[1] = std::max(max_c[1], wc.g);
          min_c[2] = std::min(min_c[2], wc.b);
          max_c[2] = std::max(max_c[2], wc.b);
        }
        for (int c = 0; c < 3; ++c) {
          const int range = max_c[c] - min_c[c];
          if (range > best_range) {
            best_range = range;
            best_idx = static_cast<int>(bi);
            best_channel = c;
          }
        }
      }
      if (best_idx < 0 || best_range <= 0)
        break;
      auto& bucket = buckets[best_idx];
      std::sort(bucket.begin(), bucket.end(),
                [best_channel](const WeightedColor& a, const WeightedColor& b) {
                  const uint8_t av = best_channel == 0   ? a.r
                                     : best_channel == 1 ? a.g
                                                         : a.b;
                  const uint8_t bv = best_channel == 0   ? b.r
                                     : best_channel == 1 ? b.g
                                                         : b.b;
                  return av != bv ? av < bv : a.bgr555 < b.bgr555;
                });
      uint64_t total_w = 0;
      for (const auto& wc : bucket)
        total_w += wc.count;
      uint64_t acc = 0;
      size_t split = 1;
      for (; split + 1 < bucket.size(); ++split) {
        acc += bucket[split - 1].count;
        if (acc * 2 >= total_w)
          break;
      }
      std::vector<WeightedColor> right(
          std::make_move_iterator(bucket.begin() + split),
          std::make_move_iterator(bucket.end()));
      bucket.erase(bucket.begin() + split, bucket.end());
      buckets.push_back(std::move(right));
    }
    for (const auto& b : buckets) {
      uint64_t sr = 0, sg = 0, sb = 0, sw = 0;
      for (const auto& wc : b) {
        sr += static_cast<uint64_t>(wc.r) * wc.count;
        sg += static_cast<uint64_t>(wc.g) * wc.count;
        sb += static_cast<uint64_t>(wc.b) * wc.count;
        sw += wc.count;
      }
      if (sw == 0)
        continue;
      const uint8_t r = static_cast<uint8_t>(sr / sw);
      const uint8_t g = static_cast<uint8_t>(sg / sw);
      const uint8_t bl = static_cast<uint8_t>(sb / sw);
      const uint16_t bgr =
          static_cast<uint16_t>((r >> 3) | ((g >> 3) << 5) | ((bl >> 3) << 10));
      palette_colors.push_back(
          WeightedColor{r, g, bl, bgr, static_cast<uint32_t>(sw)});
    }
  }

  for (size_t i = 0; i < palette_colors.size() && i < 7; ++i) {
    preview.palette[i + 1] = palette_colors[i].bgr555;
  }
  const size_t pal_count = std::min<size_t>(7, palette_colors.size());
  for (size_t i = 0; i < pixel_count; ++i) {
    const uint8_t* px = &preview.rgba_pixels[i * 4];
    if (px[3] < 128)
      continue;
    int best_slot = 1;
    int best_dist = std::numeric_limits<int>::max();
    for (size_t p = 0; p < pal_count; ++p) {
      const int dr = static_cast<int>(px[0]) - palette_colors[p].r;
      const int dg = static_cast<int>(px[1]) - palette_colors[p].g;
      const int db = static_cast<int>(px[2]) - palette_colors[p].b;
      const int dist = dr * dr + dg * dg + db * db;
      if (dist < best_dist) {
        best_dist = dist;
        best_slot = static_cast<int>(p + 1);
      }
    }
    preview.indexed_pixels[i] = static_cast<uint8_t>(best_slot);
  }
}

absl::Status LoadLegacyReferencesCatalog(
    const Json& catalog, const std::filesystem::path& filename,
    std::vector<CatalogSheetSource>& sources, std::set<std::string>& ids) {
  if (!catalog.is_object() || !catalog.contains("schema_version") ||
      !catalog.at("schema_version").is_number_integer() ||
      catalog.at("schema_version") != 1 || !catalog.contains("references") ||
      !catalog.at("references").is_array() ||
      catalog.at("references").size() > kMaxSources) {
    return absl::InvalidArgumentError("Expected schema_version 1 references");
  }
  const auto parent = std::filesystem::absolute(filename).parent_path();
  const auto canonical_parent = std::filesystem::canonical(parent);
  auto asset_root = canonical_parent;
  if (catalog.contains("asset_root")) {
    ASSIGN_OR_RETURN(auto name, Text(catalog.at("asset_root")));
    ASSIGN_OR_RETURN(asset_root, ContainedPath(canonical_parent, name));
    if (!std::filesystem::is_directory(asset_root))
      return absl::InvalidArgumentError(
          "Catalog asset_root is not a directory");
  }
  auto resolve = [&parent](const std::string& path) {
    return (parent / std::filesystem::path(path)).lexically_normal();
  };
  std::map<std::filesystem::path, std::string> source_hashes;
  for (const auto& reference : catalog.at("references")) {
    if (!reference.is_object())
      continue;
    if (reference.contains("role") && reference.at("role") != "source-sheet")
      continue;
    const bool indexed =
        reference.contains("pages") || reference.contains("indexed_path");
    if (reference.contains("source_kind") &&
        reference.at("source_kind") == "indexed-png" && !indexed)
      return absl::InvalidArgumentError(
          "Indexed catalog reference has no pages");
    if (!reference.contains("raw_path") && !indexed)
      continue;
    if (reference.contains("raw_path") && indexed)
      return absl::InvalidArgumentError(
          "Catalog reference has ambiguous payloads");
    ASSIGN_OR_RETURN(auto id, Text(reference.at("id")));
    ASSIGN_OR_RETURN(auto title,
                     Text(reference.contains("title") ? reference.at("title")
                                                      : reference.at("name")));
    if (!ids.insert(id).second)
      return absl::InvalidArgumentError("Duplicate catalog asset ID");
    if (indexed) {
      if (!reference.contains("source_kind") ||
          reference.at("source_kind") != "indexed-png")
        return absl::InvalidArgumentError(
            "Indexed catalog requires source_kind indexed-png");
      RETURN_IF_ERROR(
          LoadIndexedReference(reference, asset_root, id, title, sources));
      continue;
    }
    if ((reference.contains("bpp") && reference.at("bpp") != 3) ||
        (reference.contains("source_kind") &&
         reference.at("source_kind") != "snes-3bpp"))
      return absl::InvalidArgumentError("Raw catalog sheets require SNES 3bpp");
    const auto raw_name = reference.at("raw_path").get<std::string>();
    const auto source_name =
        reference.contains("source_rom")
            ? reference.at("source_rom").get<std::string>()
            : reference.at("local_hint").get<std::string>();
    if (raw_name.empty() || source_name.empty() ||
        raw_name.find('\0') != std::string::npos ||
        source_name.find('\0') != std::string::npos) {
      return absl::InvalidArgumentError(
          "Malformed catalog sheet identity/path");
    }
    ASSIGN_OR_RETURN(auto raw, ReadFile(resolve(raw_name), /*sheet=*/true));
    RETURN_IF_ERROR(
        CheckHash(raw, reference.at("decoded_sha256").get<std::string>()));
    const auto source_path = resolve(source_name);
    if (!source_hashes.contains(source_path)) {
      ASSIGN_OR_RETURN(auto rom, ReadFile(source_path));
      source_hashes.emplace(source_path,
                            core::ComputeSourceArtifactSha256(rom));
    }
    auto expected = reference.at("source_sha256").get<std::string>();
    if (expected.size() != 64 ||
        !std::all_of(expected.begin(), expected.end(),
                     [](unsigned char c) { return std::isxdigit(c); })) {
      return absl::InvalidArgumentError("Invalid catalog source SHA256");
    }
    std::transform(expected.begin(), expected.end(), expected.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if (source_hashes.at(source_path) != expected) {
      return absl::DataLossError("Catalog source ROM SHA256 mismatch: " +
                                 source_path.string());
    }
    const std::vector<uint8_t> native(raw.begin(), raw.end());
    auto pixels = gfx::SnesTo8bppSheet(native, /*bpp=*/3);
    RETURN_IF_ERROR(ValidatePixels(pixels));
    CatalogSheetSource source{id, title, source_path.string(),
                              std::move(pixels)};
    source.asset_id = id;
    source.name = title;
    source.source_kind = "snes-3bpp";
    source.source_sha256 = expected;
    source.page_sha256 = core::ComputeSourceArtifactSha256(raw);
    const std::pair<const char*, std::string*> metadata[] = {
        {"group", &source.group},
        {"name", &source.name},
        {"category", &source.category},
        {"material", &source.material},
        {"game", &source.game},
        {"credit", &source.credit},
        {"source_origin", &source.source_origin}};
    for (const auto& [key, target] : metadata)
      if (reference.contains(key)) {
        ASSIGN_OR_RETURN(*target, Text(reference.at(key)));
      }
    RETURN_IF_ERROR(CheckResourcesUnbound(reference));
    ReadResearchProvenance(reference, source);
    RETURN_IF_ERROR(ReadCatalogAssociations(reference, source));
    if (reference.contains("palette_bgr555")) {
      const auto& palette = reference.at("palette_bgr555");
      if (!palette.is_array() || palette.size() != 8)
        return absl::InvalidArgumentError(
            "Raw catalog palette requires eight BGR555 colors");
      for (const auto& color : palette) {
        ASSIGN_OR_RETURN(int word, Integer(color, 0, 0x7fff));
        source.palette.push_back(static_cast<uint16_t>(word));
      }
    }
    sources.push_back(std::move(source));
    if (sources.size() > kMaxSources)
      return absl::ResourceExhaustedError("Catalog exceeds source page limit");
  }
  return absl::OkStatus();
}

absl::Status LoadMcgfxCatalogFile(const Json& doc,
                                  const std::filesystem::path& file_path,
                                  std::vector<CatalogSheetSource>& sources,
                                  std::set<std::string>& global_ids) {
  if (doc.contains("schema_version")) {
    if (!doc.at("schema_version").is_number_integer() ||
        doc.at("schema_version") != 1) {
      return absl::InvalidArgumentError(
          "Expected mcgfx_catalog schema_version 1");
    }
  }
  if (doc.contains("schema") && doc.at("schema").is_string()) {
    const std::string schema = doc.at("schema").get<std::string>();
    if (schema.rfind("oos.mcgfx_object_catalog.v1", 0) != 0) {
      return absl::InvalidArgumentError("Unsupported mcgfx_catalog schema: " +
                                        schema);
    }
  }
  const char* container_key = FindEntryContainerKey(doc);
  if (!container_key) {
    return absl::InvalidArgumentError(
        "MCGFX catalog requires an object entries array");
  }
  const auto& entries = doc.at(container_key);
  if (sources.size() + entries.size() > kMaxSources) {
    return absl::ResourceExhaustedError("Catalog exceeds source entry limit");
  }

  std::error_code ec;
  const auto abs_file = std::filesystem::absolute(file_path, ec);
  const auto canonical_file = std::filesystem::weakly_canonical(abs_file, ec);
  const std::string catalog_path_str =
      (ec ? abs_file.lexically_normal() : canonical_file).string();
  const auto catalog_dir =
      (ec ? abs_file.lexically_normal() : canonical_file).parent_path();

  std::string catalog_hint;
  for (const auto* key : core::kMcgfxHintKeys) {
    catalog_hint = OptionalText(doc, key);
    if (!catalog_hint.empty())
      break;
  }
  if (catalog_hint.empty())
    catalog_hint = file_path.stem().string();

  McgfxSheetResolver resolver;
  resolver.InitFromDoc(doc, catalog_dir);

  std::set<std::string> local_ids;
  std::map<std::string, std::string> sheet_hashes;

  for (const auto& entry : entries) {
    if (!entry.is_object())
      continue;
    ASSIGN_OR_RETURN(auto entry_id, Text(entry.at("id")));
    if (!local_ids.insert(entry_id).second) {
      return absl::InvalidArgumentError("Duplicate MCGFX catalog entry ID: " +
                                        entry_id);
    }

    CatalogSheetSource source;
    source.is_mcgfx_entry = true;
    source.catalog_entry_id = entry_id;
    source.catalog_file_path = catalog_path_str;
    std::string unique_id = entry_id;
    if (!global_ids.insert(unique_id).second) {
      unique_id = file_path.stem().string() + "::" + entry_id;
      if (!global_ids.insert(unique_id).second) {
        return absl::InvalidArgumentError("Duplicate catalog entry ID: " +
                                          unique_id);
      }
    }
    source.id = unique_id;
    source.asset_id = unique_id;
    source.name = OptionalText(entry, "name");
    if (source.name.empty())
      source.name = OptionalText(entry, "title");
    if (source.name.empty())
      source.name = entry_id;
    source.title = source.name;

    source.category = OptionalText(entry, "category");
    if (source.category.empty())
      source.category = OptionalText(entry, "class");

    source.system = OptionalText(entry, "system");
    source.group = OptionalText(entry, "group");
    if (source.group.empty())
      source.group = source.system.empty() ? catalog_hint : source.system;
    source.game = core::kMcgfxGameLabel;
    const auto game = OptionalText(entry, "game");
    if (!game.empty())
      source.game = game;
    source.material = OptionalText(entry, "material");
    source.credit = OptionalText(entry, "credit");
    const auto title = OptionalText(entry, "title");
    if (!title.empty())
      source.title = title;
    source.source_kind = "mcgfx-rgba";
    source.bpp = 3;
    source.page = 0;
    source.page_count = 1;
    source.resources_bound = false;

    source.source_origin = OptionalText(entry, "source_sheet");
    source.resolved_source_sheet_path = resolver.Resolve(source.source_origin);
    source.source_path = source.resolved_source_sheet_path.empty()
                             ? source.source_origin
                             : source.resolved_source_sheet_path;

    if (!source.resolved_source_sheet_path.empty()) {
      const auto& filename = source.resolved_source_sheet_path;
      auto [digest, inserted] = sheet_hashes.try_emplace(filename);
      if (inserted) {
        ASSIGN_OR_RETURN(auto bytes,
                         ReadFile(filename, false, kMaxSheetPngBytes));
        const auto end = bytes.begin() + std::min<size_t>(bytes.size(), 32);
        const std::vector<uint8_t> head(bytes.begin(), end);
        int sw = 0, sh = 0;
        if (!util::ReadPngHeaderSize(head, sw, sh) || sw <= 0 || sh <= 0)
          return absl::InvalidArgumentError("Invalid MCGFX sheet PNG header: " +
                                            filename);
        digest->second = core::ComputeSourceArtifactSha256(bytes);
      }
      source.source_sha256 = digest->second;
      const auto inventory = doc.find("sheet_inventory");
      if (inventory != doc.end() && inventory->is_object()) {
        const auto entry_sheet = inventory->find(source.source_origin);
        if (entry_sheet != inventory->end() && entry_sheet->is_object()) {
          auto expected = OptionalText(*entry_sheet, "sha256");
          std::transform(expected.begin(), expected.end(), expected.begin(),
                         [](unsigned char c) { return std::tolower(c); });
          if (!expected.empty() && expected != source.source_sha256)
            return absl::DataLossError("MCGFX inventory SHA256 mismatch: " +
                                       filename);
        }
      }
    }

    const std::string rebuilt = OptionalText(entry, "rebuilt_png");
    if (!rebuilt.empty()) {
      const auto resolved_rebuilt = resolver.Resolve(rebuilt);
      if (!resolved_rebuilt.empty())
        source.preview_path = resolved_rebuilt;
    }

    if (!entry.contains("bbox") || !entry.at("bbox").is_array() ||
        entry.at("bbox").size() != 4) {
      return absl::InvalidArgumentError("MCGFX entry requires 4-int bbox: " +
                                        entry_id);
    }
    const auto& bbox_json = entry.at("bbox");
    ASSIGN_OR_RETURN(source.source_bbox.x, Integer(bbox_json[0], 0, 65535));
    ASSIGN_OR_RETURN(source.source_bbox.y, Integer(bbox_json[1], 0, 65535));
    ASSIGN_OR_RETURN(source.source_bbox.width,
                     Integer(bbox_json[2], 1, kMaxAssetDimension));
    ASSIGN_OR_RETURN(source.source_bbox.height,
                     Integer(bbox_json[3], 1, kMaxAssetDimension));
    source.pixel_width = source.source_bbox.width;
    source.pixel_height = source.source_bbox.height;

    source.symmetry_mode = OptionalText(entry, "symmetry_mode");
    if (source.symmetry_mode.empty())
      source.symmetry_mode = "full";
    if (!IsValidSymmetryMode(source.symmetry_mode)) {
      return absl::InvalidArgumentError("Unknown symmetry_mode '" +
                                        source.symmetry_mode + "' in " +
                                        entry_id);
    }
    source.alignment_note = OptionalText(entry, "alignment_note");
    source.notes = OptionalText(entry, "notes");
    if (entry.contains("h_sym") && entry.at("h_sym").is_number())
      source.h_sym = entry.at("h_sym").get<double>();
    if (entry.contains("v_sym") && entry.at("v_sym").is_number())
      source.v_sym = entry.at("v_sym").get<double>();

    if (entry.contains("alttp_target_classes") &&
        entry.at("alttp_target_classes").is_array()) {
      for (const auto& item : entry.at("alttp_target_classes")) {
        if (item.is_string()) {
          source.alttp_target_classes.push_back(item.get<std::string>());
        } else if (item.is_number_integer()) {
          source.alttp_target_classes.push_back(
              std::to_string(item.get<int>()));
        }
      }
    }

    if (entry.contains("rebuild_spec") &&
        entry.at("rebuild_spec").is_object()) {
      source.rebuild_spec_json = entry.at("rebuild_spec").dump();
    }
    if (entry.contains("assembly_parts") &&
        entry.at("assembly_parts").is_array()) {
      Json parts = entry.at("assembly_parts");
      for (auto& part : parts) {
        if (part.is_object() && part.contains("sheet") &&
            part.at("sheet").is_string()) {
          const std::string resolved_part =
              resolver.Resolve(part.at("sheet").get<std::string>());
          if (!resolved_part.empty()) {
            part["resolved_path"] = resolved_part;
          }
        }
      }
      source.assembly_parts_json = parts.dump();
    }

    source.resource_kind =
        InferMcgfxResourceKind(source.category, catalog_hint);
    if (source.resolved_source_sheet_path.empty() &&
        source.preview_path.empty()) {
      source.status = source.source_origin.rfind("oracles-disasm:", 0) == 0
                          ? "Virtual disassembly sheet"
                          : "Source sheet unavailable on disk";
    }

    sources.push_back(std::move(source));
  }
  return absl::OkStatus();
}

}  // namespace

const char* CatalogResourceKindName(CatalogResourceKind kind) {
  switch (kind) {
    case CatalogResourceKind::kOverworldTile:
      return "Overworld tile motif";
    case CatalogResourceKind::kDungeonTile:
      return "Dungeon tile motif";
    case CatalogResourceKind::kInteriorTile:
      return "Interior tile motif";
    case CatalogResourceKind::kSpritePose:
      return "Sprite family poses";
    case CatalogResourceKind::kOtherSheet:
      break;
  }
  return "Other source sheet";
}

bool CatalogSourceMatches(const CatalogSheetSource& source,
                          const CatalogSourceFilter& filter) {
  return CatalogSourceMatches(source, filter,
                              core::CatalogSearch(filter.search));
}

bool CatalogSourceMatches(const CatalogSheetSource& source,
                          const CatalogSourceFilter& filter,
                          const core::CatalogSearch& search) {
  if (filter.kind && source.resource_kind != *filter.kind)
    return false;
  if (filter.palettes_only && source.palette.empty())
    return false;
  if (!filter.group.empty() && source.group != filter.group)
    return false;
  if (!filter.category.empty() && source.category != filter.category)
    return false;
  if (search.empty())
    return true;
  std::string haystack = source.title + " " + source.name + " " + source.id +
                         " " + source.material + " " + source.game + " " +
                         source.group + " " + source.category + " " +
                         source.credit + " " + source.notes + " " +
                         source.symmetry_mode + " " + source.alignment_note +
                         " " + source.source_origin + " " + source.system;
  for (const auto& target : source.alttp_target_classes) {
    haystack.push_back(' ');
    haystack += target;
  }
  return search.Matches(std::move(haystack));
}

absl::Status ValidateCatalogSourceForRomSheet(
    const CatalogSheetSource& source) {
  if (source.bpp != 3)
    return absl::FailedPreconditionError(
        "This " + std::to_string(source.bpp) +
        "bpp page cannot be written into a 3bpp ROM sheet; IDs and palette "
        "rows do not convert implicitly");
  return absl::OkStatus();
}

absl::StatusOr<std::vector<CatalogSheetSource>> LoadCatalogSheetSources(
    const std::string& filename) {
  if (filename.empty() || filename.find('\0') != std::string::npos)
    return absl::InvalidArgumentError("Select a catalog file");
  try {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path target(filename);
    const auto st = fs::status(target, ec);
    if (ec || !fs::exists(st)) {
      if (ec == std::errc::permission_denied)
        return absl::PermissionDeniedError("Cannot inspect catalog: " +
                                           filename);
      return absl::NotFoundError("Catalog asset is missing: " + filename);
    }

    std::vector<CatalogSheetSource> sources;
    std::set<std::string> ids;

    if (fs::is_directory(st)) {
      std::vector<fs::path> json_files;
      for (const auto& entry : fs::directory_iterator(target, ec)) {
        if (ec)
          return absl::PermissionDeniedError("Cannot read catalog directory: " +
                                             filename);
        if (entry.is_regular_file(ec) && entry.path().extension() == ".json") {
          json_files.push_back(entry.path());
        }
      }
      std::sort(json_files.begin(), json_files.end());
      size_t loaded_catalogs = 0;
      for (const auto& file : json_files) {
        ASSIGN_OR_RETURN(auto bytes, ReadFile(file, false, kMaxCatalogBytes));
        const auto doc = nlohmann::json::parse(bytes);
        if (doc.is_object() && doc.contains("references")) {
          RETURN_IF_ERROR(LoadLegacyReferencesCatalog(doc, file, sources, ids));
          ++loaded_catalogs;
        } else if (IsMcgfxObjectCatalogDoc(doc)) {
          RETURN_IF_ERROR(LoadMcgfxCatalogFile(doc, file, sources, ids));
          ++loaded_catalogs;
        }
      }
      if (loaded_catalogs == 0) {
        return absl::InvalidArgumentError(
            "No graphics catalogs found in directory: " + filename);
      }
      std::set<std::string> page_ids;
      for (const auto& source : sources)
        if (!page_ids.insert(source.id).second)
          return absl::InvalidArgumentError("Duplicate catalog source page ID");
      return sources;
    }

    ASSIGN_OR_RETURN(auto bytes, ReadFile(target, false, kMaxCatalogBytes));
    const auto doc = nlohmann::json::parse(bytes);
    if (doc.is_object() && !doc.contains("references") &&
        FindEntryContainerKey(doc) == nullptr &&
        ((doc.contains("catalogs") && doc.at("catalogs").is_array()) ||
         (doc.contains("files") && doc.at("files").is_array()))) {
      const auto& list =
          doc.contains("catalogs") ? doc.at("catalogs") : doc.at("files");
      const auto parent = fs::canonical(fs::absolute(target).parent_path());
      for (const auto& rel_val : list) {
        ASSIGN_OR_RETURN(auto rel_path, Text(rel_val));
        ASSIGN_OR_RETURN(auto sub_path, ContainedPath(parent, rel_path));
        ASSIGN_OR_RETURN(auto sub_bytes,
                         ReadFile(sub_path, false, kMaxCatalogBytes));
        const auto sub_doc = nlohmann::json::parse(sub_bytes);
        if (sub_doc.is_object() && sub_doc.contains("references")) {
          RETURN_IF_ERROR(
              LoadLegacyReferencesCatalog(sub_doc, sub_path, sources, ids));
        } else if (IsMcgfxObjectCatalogDoc(sub_doc)) {
          RETURN_IF_ERROR(
              LoadMcgfxCatalogFile(sub_doc, sub_path, sources, ids));
        } else {
          return absl::InvalidArgumentError(
              "Unsupported catalog format in index: " + sub_path.string());
        }
      }
    } else if (doc.is_object() && IsMcgfxObjectCatalogDoc(doc)) {
      RETURN_IF_ERROR(LoadMcgfxCatalogFile(doc, target, sources, ids));
    } else {
      RETURN_IF_ERROR(LoadLegacyReferencesCatalog(doc, target, sources, ids));
    }

    std::set<std::string> page_ids;
    for (const auto& source : sources)
      if (!page_ids.insert(source.id).second)
        return absl::InvalidArgumentError("Duplicate catalog source page ID");
    return sources;
  } catch (const nlohmann::json::exception& error) {
    return absl::InvalidArgumentError(std::string("Malformed catalog sheet: ") +
                                      error.what());
  } catch (const std::filesystem::filesystem_error& error) {
    return absl::InvalidArgumentError(error.what());
  }
}

absl::Status SaveCatalogEntryBbox(const std::string& catalog_file_path,
                                  const std::string& entry_id,
                                  const CatalogArtRect& new_bbox,
                                  const std::string& symmetry_mode) {
  if (catalog_file_path.empty() || entry_id.empty()) {
    return absl::InvalidArgumentError(
        "Catalog file path and entry ID are required");
  }
  if (new_bbox.x < 0 || new_bbox.y < 0 || new_bbox.width <= 0 ||
      new_bbox.height <= 0 || new_bbox.width > kMaxAssetDimension ||
      new_bbox.height > kMaxAssetDimension) {
    return absl::InvalidArgumentError(
        "Catalog bbox must have non-negative origin and positive size");
  }
  if (!symmetry_mode.empty() && !IsValidSymmetryMode(symmetry_mode)) {
    return absl::InvalidArgumentError("Invalid symmetry_mode: " +
                                      symmetry_mode);
  }
  ASSIGN_OR_RETURN(auto bytes,
                   ReadFile(catalog_file_path, false, kMaxCatalogBytes));
  try {
    auto doc = nlohmann::ordered_json::parse(bytes);
    const char* container_key = FindOrderedEntryContainerKey(doc);
    if (!container_key) {
      return absl::InvalidArgumentError(
          "Catalog file does not contain an editable object entries array");
    }
    bool updated = false;
    for (auto& entry : doc.at(container_key)) {
      if (!entry.is_object() || !entry.contains("id") ||
          !entry.at("id").is_string()) {
        continue;
      }
      if (entry.at("id").get<std::string>() != entry_id)
        continue;
      entry["bbox"] = nlohmann::ordered_json::array(
          {new_bbox.x, new_bbox.y, new_bbox.width, new_bbox.height});
      if (entry.contains("tile_dims") && entry.at("tile_dims").is_array() &&
          new_bbox.width % 8 == 0 && new_bbox.height % 8 == 0) {
        entry["tile_dims"] = nlohmann::ordered_json::array(
            {new_bbox.width / 8, new_bbox.height / 8});
      }
      if (!symmetry_mode.empty()) {
        entry["symmetry_mode"] = symmetry_mode;
      }
      updated = true;
      break;
    }
    if (!updated) {
      return absl::NotFoundError("Catalog entry not found: " + entry_id);
    }

    int indent = 2;
    const auto nl = bytes.find('\n');
    if (nl != std::string::npos) {
      size_t spaces = 0;
      while (nl + 1 + spaces < bytes.size() && bytes[nl + 1 + spaces] == ' ')
        ++spaces;
      if (spaces == 4)
        indent = 4;
    }
    std::string serialized = doc.dump(indent);
    if (bytes.empty() || bytes.back() == '\n')
      serialized.push_back('\n');
    std::ofstream out(catalog_file_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::PermissionDeniedError("Cannot write catalog file: " +
                                         catalog_file_path);
    }
    out.write(serialized.data(),
              static_cast<std::streamsize>(serialized.size()));
    out.flush();
    if (!out) {
      return absl::DataLossError("Failed writing catalog file: " +
                                 catalog_file_path);
    }
    return absl::OkStatus();
  } catch (const nlohmann::json::exception& error) {
    return absl::InvalidArgumentError(std::string("Malformed catalog JSON: ") +
                                      error.what());
  }
}

void ApplyCatalogPreviewMirror(CatalogAssetPreview& preview, bool mirror_h,
                               bool mirror_v) {
  if (preview.width <= 0 || preview.height <= 0)
    return;
  const size_t pixels = static_cast<size_t>(preview.width) * preview.height;
  const bool has_rgba =
      preview.is_rgba && preview.rgba_pixels.size() == pixels * 4;
  const bool has_idx = preview.indexed_pixels.size() == pixels;

  if (mirror_h && preview.width >= 2) {
    const int half_w = preview.width / 2;
    for (int y = 0; y < preview.height; ++y) {
      for (int x = 0; x < half_w; ++x) {
        const int dst_x = preview.width - 1 - x;
        const size_t sidx = static_cast<size_t>(y) * preview.width + x;
        const size_t didx = static_cast<size_t>(y) * preview.width + dst_x;
        if (has_rgba) {
          std::copy_n(&preview.rgba_pixels[sidx * 4], 4,
                      &preview.rgba_pixels[didx * 4]);
        }
        if (has_idx) {
          preview.indexed_pixels[didx] = preview.indexed_pixels[sidx];
        }
      }
    }
  }
  if (mirror_v && preview.height >= 2) {
    const int half_h = preview.height / 2;
    for (int y = 0; y < half_h; ++y) {
      const int dst_y = preview.height - 1 - y;
      for (int x = 0; x < preview.width; ++x) {
        const size_t sidx = static_cast<size_t>(y) * preview.width + x;
        const size_t didx = static_cast<size_t>(dst_y) * preview.width + x;
        if (has_rgba) {
          std::copy_n(&preview.rgba_pixels[sidx * 4], 4,
                      &preview.rgba_pixels[didx * 4]);
        }
        if (has_idx) {
          preview.indexed_pixels[didx] = preview.indexed_pixels[sidx];
        }
      }
    }
  }
}

std::optional<std::pair<int, int>> InspectMcgfxSourceSheetSize(
    const CatalogSheetSource& source) {
  const std::string& path_str = source.resolved_source_sheet_path.empty()
                                    ? source.preview_path
                                    : source.resolved_source_sheet_path;
  if (path_str.empty())
    return std::nullopt;
  std::ifstream input(path_str, std::ios::binary);
  std::vector<uint8_t> head(32, 0);
  if (!input ||
      !input.read(reinterpret_cast<char*>(head.data()), head.size())) {
    return std::nullopt;
  }
  int w = 0, h = 0;
  if (!util::ReadPngHeaderSize(head, w, h) || w <= 0 || h <= 0)
    return std::nullopt;
  return std::make_pair(w, h);
}

static absl::StatusOr<CatalogAssetPreview> BuildMcgfxPreviewImpl(
    const CatalogSheetSource& source, const CatalogArtRect& bbox,
    const std::string& symmetry_mode, bool use_assembly_parts, bool use_cache) {
  if (bbox.x < 0 || bbox.y < 0 || bbox.width <= 0 || bbox.height <= 0 ||
      bbox.width > kMaxAssetDimension || bbox.height > kMaxAssetDimension ||
      static_cast<size_t>(bbox.width) * bbox.height > kMaxAssetPixels) {
    return absl::InvalidArgumentError(
        "MCGFX preview bbox is out of valid bounds");
  }
  if (!symmetry_mode.empty() && !IsValidSymmetryMode(symmetry_mode)) {
    return absl::InvalidArgumentError("Unsupported symmetry_mode: " +
                                      symmetry_mode);
  }

  const std::string active_mode =
      symmetry_mode.empty()
          ? (source.symmetry_mode.empty() ? "full" : source.symmetry_mode)
          : symmetry_mode;

  CatalogAssetPreview preview;
  preview.width = bbox.width;
  preview.height = bbox.height;
  preview.bpp = 3;
  preview.is_rgba = true;
  preview.rgba_pixels.assign(static_cast<size_t>(bbox.width) * bbox.height * 4,
                             0);

  const bool matches_original = (bbox == source.source_bbox);

  // Extract optional rebuild_spec metadata (bg_mode + extra_keys) for both
  // initial assemblies and nudged re-crops.
  std::string bg_mode;
  std::vector<RgbKey> extra_keys;
  std::optional<Json> rebuild_spec;
  if (!source.rebuild_spec_json.empty()) {
    try {
      rebuild_spec = Json::parse(source.rebuild_spec_json);
      if (rebuild_spec->is_object()) {
        if (rebuild_spec->contains("bg_mode") &&
            rebuild_spec->at("bg_mode").is_string()) {
          bg_mode = rebuild_spec->at("bg_mode").get<std::string>();
        }
        if (rebuild_spec->contains("extra_keys") &&
            rebuild_spec->at("extra_keys").is_array()) {
          for (const auto& k : rebuild_spec->at("extra_keys")) {
            if (k.is_array() && k.size() >= 3 && k[0].is_number_integer() &&
                k[1].is_number_integer() && k[2].is_number_integer()) {
              extra_keys.push_back(
                  {static_cast<uint8_t>(std::clamp(k[0].get<int>(), 0, 255)),
                   static_cast<uint8_t>(std::clamp(k[1].get<int>(), 0, 255)),
                   static_cast<uint8_t>(std::clamp(k[2].get<int>(), 0, 255))});
            }
          }
        }
      }
    } catch (const nlohmann::json::exception&) {
      rebuild_spec.reset();
    }
  }

  bool assembled = false;
  if (use_assembly_parts && matches_original &&
      !source.assembly_parts_json.empty() &&
      (active_mode == source.symmetry_mode || source.symmetry_mode.empty())) {
    try {
      const auto parts = Json::parse(source.assembly_parts_json);
      if (parts.is_array() && !parts.empty()) {
        bool all_parts_ok = true;
        for (const auto& part : parts) {
          if (!part.is_object() || !part.contains("bbox") ||
              !part.contains("dst") || !part.at("bbox").is_array() ||
              part.at("bbox").size() != 4 || !part.at("dst").is_array() ||
              part.at("dst").size() != 2) {
            all_parts_ok = false;
            break;
          }
          std::string part_path;
          if (part.contains("resolved_path") &&
              part.at("resolved_path").is_string()) {
            part_path = part.at("resolved_path").get<std::string>();
          }
          if (part_path.empty())
            part_path = source.resolved_source_sheet_path;
          if (part_path.empty()) {
            all_parts_ok = false;
            break;
          }
          auto sheet_or = DecodeSheetRgba(part_path, use_cache);
          if (!sheet_or.ok()) {
            all_parts_ok = false;
            break;
          }
          const auto& pb = part.at("bbox");
          int pw = std::max(1, pb[2].get<int>());
          int ph = std::max(1, pb[3].get<int>());
          auto patch = CropRgbaRect(*sheet_or.value(), pb[0].get<int>(),
                                    pb[1].get<int>(), pw, ph);
          CleanMcgfxCropRgba(patch, pw, ph, bg_mode, extra_keys);
          const bool hflip = part.value("hflip", false);
          const bool vflip = part.value("vflip", false);
          const int rot = part.value("rotate", 0);
          TransformRgbaInPlace(patch, pw, ph, hflip, vflip, rot);
          BlitRgbaOver(preview.rgba_pixels, preview.width, preview.height,
                       patch, pw, ph, part.at("dst")[0].get<int>(),
                       part.at("dst")[1].get<int>(), true);
        }
        assembled = all_parts_ok;
      }
    } catch (const nlohmann::json::exception&) {
      assembled = false;
    }
  }

  if (!assembled && use_assembly_parts && matches_original &&
      rebuild_spec.has_value() && rebuild_spec->is_object() &&
      !source.resolved_source_sheet_path.empty()) {
    const std::string assembly = rebuild_spec->value("assembly", "crop");
    if (assembly == "subtile_center" && rebuild_spec->contains("subtile_box") &&
        rebuild_spec->at("subtile_box").is_array() &&
        rebuild_spec->at("subtile_box").size() == 4) {
      ASSIGN_OR_RETURN(
          auto sheet,
          DecodeSheetRgba(source.resolved_source_sheet_path, use_cache));
      const auto& sb = rebuild_spec->at("subtile_box");
      const int sw = std::max(1, sb[2].get<int>());
      const int sh = std::max(1, sb[3].get<int>());
      auto sub =
          CropRgbaRect(*sheet, sb[0].get<int>(), sb[1].get<int>(), sw, sh);
      CleanMcgfxCropRgba(sub, sw, sh, bg_mode, extra_keys);
      const int ox = std::max(0, (preview.width - sw) / 2);
      const int oy = std::max(0, (preview.height - sh) / 2);
      BlitRgbaOver(preview.rgba_pixels, preview.width, preview.height, sub, sw,
                   sh, ox, oy, true);
      assembled = true;
    } else if (assembly == "paste_slices" && rebuild_spec->contains("slices") &&
               rebuild_spec->at("slices").is_array()) {
      ASSIGN_OR_RETURN(
          auto sheet,
          DecodeSheetRgba(source.resolved_source_sheet_path, use_cache));
      for (const auto& sl : rebuild_spec->at("slices")) {
        if (!sl.is_object() || !sl.contains("box") || !sl.contains("dest") ||
            sl.at("box").size() != 4 || sl.at("dest").size() != 2) {
          continue;
        }
        const auto& b = sl.at("box");
        int sw = std::max(1, b[2].get<int>());
        int sh = std::max(1, b[3].get<int>());
        auto part =
            CropRgbaRect(*sheet, b[0].get<int>(), b[1].get<int>(), sw, sh);
        CleanMcgfxCropRgba(part, sw, sh, bg_mode, extra_keys);
        const int rot =
            sl.contains("rot") ? sl.value("rot", 0) : sl.value("rotate", 0);
        TransformRgbaInPlace(part, sw, sh, sl.value("flip_h", false),
                             sl.value("flip_v", false), rot);
        BlitRgbaOver(preview.rgba_pixels, preview.width, preview.height, part,
                     sw, sh, sl.at("dest")[0].get<int>(),
                     sl.at("dest")[1].get<int>(), true);
        assembled = true;
      }
    }
  }

  if (!assembled) {
    const std::string& sheet_path = source.resolved_source_sheet_path.empty()
                                        ? source.preview_path
                                        : source.resolved_source_sheet_path;
    if (!sheet_path.empty()) {
      std::error_code ec;
      if (std::filesystem::is_regular_file(sheet_path, ec)) {
        ASSIGN_OR_RETURN(auto sheet, DecodeSheetRgba(sheet_path, use_cache));
        if (source.resolved_source_sheet_path.empty() &&
            !source.preview_path.empty()) {
          // Preview fallback holds the pre-cropped rebuilt PNG directly.
          preview.rgba_pixels =
              CropRgbaRect(*sheet, 0, 0, preview.width, preview.height);
        } else {
          preview.rgba_pixels = CropRgbaRect(*sheet, bbox.x, bbox.y,
                                             preview.width, preview.height);
        }
        CleanMcgfxCropRgba(preview.rgba_pixels, preview.width, preview.height,
                           bg_mode, extra_keys);
        assembled = true;
      }
    }
  }

  if (active_mode == "mirror_h_half") {
    ApplyCatalogPreviewMirror(preview, /*mirror_h=*/true, /*mirror_v=*/false);
  } else if (active_mode == "mirror_v_half") {
    ApplyCatalogPreviewMirror(preview, /*mirror_h=*/false, /*mirror_v=*/true);
  }

  preview.rgba_source_loaded = assembled;
  QuantizePreviewRgbaTo3bpp(preview);
  return preview;
}

absl::StatusOr<CatalogAssetPreview> BuildMcgfxAssetPreview(
    const CatalogSheetSource& source, const CatalogArtRect& bbox,
    const std::string& symmetry_mode, bool use_assembly_parts) {
  return BuildMcgfxPreviewImpl(source, bbox, symmetry_mode, use_assembly_parts,
                               /*use_cache=*/true);
}

absl::Status CheckCatalogCopySource(const std::string& path,
                                    const CatalogSheetSource& selected,
                                    const CatalogAssetPreview* image,
                                    const CatalogArtRect& bbox,
                                    const std::string& symmetry, bool mirror_h,
                                    bool mirror_v) {
  const auto stale = absl::FailedPreconditionError(
      "Catalog art changed. Reload the catalog and preview again.");
  ASSIGN_OR_RETURN(auto pages, LoadCatalogSheetSources(path));
  const CatalogSheetSource* current = nullptr;
  for (const auto& page : pages) {
    if (page.id != selected.id)
      continue;
    if (current)
      return stale;
    current = &page;
  }
  if (!current || current->asset_id != selected.asset_id ||
      current->source_path != selected.source_path ||
      current->source_sha256 != selected.source_sha256 ||
      current->page != selected.page || current->bpp != selected.bpp ||
      current->page_count != selected.page_count ||
      current->is_mcgfx_entry != selected.is_mcgfx_entry ||
      current->indexed_pixels != selected.indexed_pixels ||
      current->palette != selected.palette ||
      current->assembly != selected.assembly)
    return stale;
  if (!image)
    return current->is_mcgfx_entry ? stale : absl::OkStatus();

  CatalogAssetPreview fresh;
  if (current->is_mcgfx_entry) {
    if (current->source_bbox != selected.source_bbox ||
        current->symmetry_mode != selected.symmetry_mode ||
        current->resolved_source_sheet_path !=
            selected.resolved_source_sheet_path)
      return stale;
    const bool both = mirror_h && mirror_v;
    ASSIGN_OR_RETURN(
        fresh, BuildMcgfxPreviewImpl(*current, bbox, both ? "full" : symmetry,
                                     /*use_assembly_parts=*/true,
                                     /*use_cache=*/false));
    if (!fresh.rgba_source_loaded)
      return stale;
    if (both)
      ApplyCatalogPreviewMirror(fresh, true, true);
  } else {
    const auto& id =
        selected.asset_id.empty() ? selected.id : selected.asset_id;
    ASSIGN_OR_RETURN(fresh, AssembleCatalogAsset(pages, id));
    if (mirror_h || mirror_v)
      ApplyCatalogPreviewMirror(fresh, mirror_h, mirror_v);
  }
  if (fresh.width != image->width || fresh.height != image->height ||
      fresh.bpp != image->bpp || fresh.palette != image->palette ||
      fresh.indexed_pixels != image->indexed_pixels ||
      fresh.rgba_pixels != image->rgba_pixels ||
      fresh.page_ids != image->page_ids ||
      fresh.source_cells != image->source_cells)
    return stale;
  return absl::OkStatus();
}

absl::StatusOr<CatalogAssetPreview> ReadCatalogAssetForReview(
    const std::string& filename, const std::string& asset_id) {
  if (filename.empty() || asset_id.empty())
    return absl::InvalidArgumentError("Missing catalog or source ID");
  ASSIGN_OR_RETURN(auto sources, LoadCatalogSheetSources(filename));
  for (const auto& source : sources) {
    if ((source.asset_id.empty() ? source.id : source.asset_id) != asset_id)
      continue;
    if (source.is_mcgfx_entry) {
      ASSIGN_OR_RETURN(auto preview,
                       BuildMcgfxPreviewImpl(source, source.source_bbox,
                                             source.symmetry_mode,
                                             /*use_assembly_parts=*/true,
                                             /*use_cache=*/false));
      if (!preview.rgba_source_loaded)
        return absl::FailedPreconditionError("Reconnect the source sheet.");
      return preview;
    }
    break;
  }
  return AssembleCatalogAsset(sources, asset_id);
}

absl::StatusOr<CatalogAssetPreview> AssembleCatalogAsset(
    const std::vector<CatalogSheetSource>& sources,
    const std::string& asset_id) {
  if (asset_id.empty())
    return absl::InvalidArgumentError("Select a catalog asset ID");
  std::vector<const CatalogSheetSource*> selected;
  for (const auto& source : sources)
    if ((source.asset_id.empty() ? source.id : source.asset_id) == asset_id)
      selected.push_back(&source);
  if (selected.empty())
    return absl::NotFoundError("Catalog asset was not found");
  const auto& first = *selected.front();
  if (first.is_mcgfx_entry) {
    return BuildMcgfxAssetPreview(first, first.source_bbox, first.symmetry_mode,
                                  /*use_assembly_parts=*/true);
  }
  RETURN_IF_ERROR(ValidateAssembly(first));
  if (selected.size() != static_cast<size_t>(first.page_count))
    return absl::InvalidArgumentError("Catalog assembly is missing a page");
  std::vector<const CatalogSheetSource*> pages(first.page_count, nullptr);
  for (const auto* source : selected) {
    RETURN_IF_ERROR(ValidatePage(*source));
    if (source->page < 0 || source->page >= first.page_count ||
        pages[source->page] || source->page_count != first.page_count ||
        source->bpp != first.bpp || source->pixel_width != first.pixel_width ||
        source->pixel_height != first.pixel_height ||
        source->assembly != first.assembly ||
        source->palette != first.palette || source->resources_bound)
      return absl::InvalidArgumentError(
          "Catalog assembly page metadata differs");
    pages[source->page] = source;
  }
  CatalogAssetPreview preview;
  preview.width = first.pixel_width;
  preview.height = first.pixel_height;
  preview.bpp = first.bpp;
  preview.palette = first.palette;
  for (const auto* page : pages)
    preview.page_ids.push_back(page->id);
  preview.source_cells = first.assembly;
  if (first.assembly.empty()) {
    preview.indexed_pixels = first.indexed_pixels;
    return preview;
  }
  preview.indexed_pixels.assign(
      static_cast<size_t>(preview.width) * preview.height, 0);
  for (const auto& cell : first.assembly) {
    const auto& pixels = pages[cell.page]->indexed_pixels;
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        preview
            .indexed_pixels[(cell.y * 8 + y) * preview.width + cell.x * 8 + x] =
            pixels[PixelOffset(cell.page_tile, cell.h ? 7 - x : x,
                               cell.v ? 7 - y : y)];
  }
  return preview;
}

absl::StatusOr<CatalogTileTransferPlan> PreviewCatalogTileTransfer(
    uint16_t destination_sheet, const std::vector<uint8_t>& destination_pixels,
    const std::vector<uint8_t>& source_pixels,
    const std::vector<int>& source_tiles, int first_destination_tile,
    bool preserve_layout) {
  RETURN_IF_ERROR(ValidateDestination(destination_sheet));
  RETURN_IF_ERROR(ValidatePixels(destination_pixels));
  RETURN_IF_ERROR(ValidatePixels(source_pixels));
  if (source_tiles.empty() || first_destination_tile < 0 ||
      first_destination_tile >= 64 ||
      source_tiles.size() > static_cast<size_t>(64 - first_destination_tile)) {
    return absl::InvalidArgumentError("Catalog tile selection exceeds sheet");
  }
  int min_x = 15, min_y = 3, max_x = 0, max_y = 0;
  for (int source : source_tiles) {
    if (source < 0 || source >= 64)
      return absl::InvalidArgumentError("Catalog source tile is out of range");
    min_x = std::min(min_x, source % 16);
    max_x = std::max(max_x, source % 16);
    min_y = std::min(min_y, source / 16);
    max_y = std::max(max_y, source / 16);
  }
  if (preserve_layout && (first_destination_tile % 16 + max_x - min_x >= 16 ||
                          first_destination_tile / 16 + max_y - min_y >= 4)) {
    return absl::InvalidArgumentError(
        "Selected tile layout exceeds destination sheet");
  }
  std::array<bool, 64> seen{};
  CatalogTileTransferPlan plan{
      destination_sheet, destination_pixels, destination_pixels, {}};
  int destination = first_destination_tile;
  for (int source : source_tiles) {
    if (source < 0 || source >= 64 || seen[source]) {
      return absl::InvalidArgumentError(
          "Invalid or duplicate catalog source tile");
    }
    seen[source] = true;
    if (preserve_layout) {
      destination = first_destination_tile + (source / 16 - min_y) * 16 +
                    source % 16 - min_x;
    }
    bool changed = false;
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        const auto value = source_pixels[PixelOffset(source, x, y)];
        const auto offset = PixelOffset(destination, x, y);
        changed |= plan.after_pixels[offset] != value;
        plan.after_pixels[offset] = value;
      }
    }
    if (changed)
      plan.changed_tiles.push_back(destination);
    ++destination;
  }
  return plan;
}

absl::Status ValidateCatalogTilePlan(const CatalogTileTransferPlan& plan) {
  RETURN_IF_ERROR(ValidateDestination(plan.sheet_id));
  RETURN_IF_ERROR(ValidatePixels(plan.before_pixels));
  RETURN_IF_ERROR(ValidatePixels(plan.after_pixels));
  std::array<bool, 64> reported{};
  for (int tile : plan.changed_tiles) {
    if (tile < 0 || tile >= 64 || reported[tile])
      return absl::InvalidArgumentError("Invalid tile in copy preview.");
    reported[tile] = true;
  }
  for (int tile = 0; tile < 64; ++tile) {
    bool differs = false;
    for (int y = 0; y < 8 && !differs; ++y) {
      for (int x = 0; x < 8; ++x) {
        const auto pos = PixelOffset(tile, x, y);
        if (plan.before_pixels[pos] != plan.after_pixels[pos]) {
          differs = true;
          break;
        }
      }
    }
    if (reported[tile] != differs)
      return absl::FailedPreconditionError(
          "Tile changes differ from the preview. Preview again.");
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<int>> CatalogOccupiedChanges(
    const CatalogTileTransferPlan& plan) {
  RETURN_IF_ERROR(ValidateCatalogTilePlan(plan));
  std::vector<int> occupied;
  for (int tile : plan.changed_tiles) {
    bool painted = false;
    for (int y = 0; y < 8 && !painted; ++y)
      for (int x = 0; x < 8; ++x)
        painted |= plan.before_pixels[PixelOffset(tile, x, y)] != 0;
    if (painted)
      occupied.push_back(tile);
  }
  return occupied;
}

}  // namespace yaze::editor
