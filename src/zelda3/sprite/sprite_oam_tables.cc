#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_layouts.h"
#include "zelda3/sprite/sprite_requirements.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/gfx/util/compression.h"
#include "zelda3/game_data.h"

namespace yaze {
namespace zelda3 {

namespace {

bool IsOracleOfSecrets(std::string_view hack_name) {
  // Per call, never global state: switching projects cannot keep old art.
  return absl::StrContainsIgnoreCase(hack_name, "oracle of secrets");
}

const std::unordered_map<uint8_t, const SpriteOamLayout*>& GetLayoutMap() {
  static const auto layouts = [] {
    std::unordered_map<uint8_t, const SpriteOamLayout*> map;
    for (const auto& layout : VanillaPreviewLayouts())
      map.emplace(layout.sprite_id, &layout);
    return map;
  }();
  return layouts;
}

// Rooms of the Eon Abyss dungeons: Fortress of Secrets, Shrine of Power,
// Shrine of Courage and the Abyss.
bool IsEonRoom(uint16_t room) {
  static constexpr auto kRooms = std::to_array<uint16_t>({
      0x04, 0x07, 0x0C, 0x0D, 0x13, 0x14, 0x15, 0x17, 0x1C, 0x1D, 0x23,
      0x24, 0x2D, 0x32, 0x33, 0x3D, 0x43, 0x4C, 0x4D, 0x53, 0x5C, 0x5D,
      0x63, 0x6B, 0x6C, 0x6D, 0x73, 0x74, 0x75, 0x76, 0x7B, 0x7C, 0x7D,
      0x83, 0x84, 0x85, 0x86, 0x8B, 0x8C, 0x8D, 0x9B, 0x9C, 0x9D,
  });
  return std::binary_search(kRooms.begin(), kRooms.end(), room);
}

bool IsInEonAbyss(const SpritePreviewPlacement& placement) {
  if (!placement.location)
    return false;
  if (placement.scope == SpritePreviewScope::kOverworld)
    return *placement.location >= 0x40 && *placement.location < 0x80;
  return placement.scope == SpritePreviewScope::kDungeon &&
         IsEonRoom(*placement.location);
}

// How closely `preview` fits, or -1. A named place beats a subtype, and a
// subtype beats a world.
int MatchPreview(const ProjectSpritePreview& preview,
                 const SpritePreviewPlacement& placement) {
  int score = 0;
  if (preview.scope != SpritePreviewScope::kAny &&
      preview.scope != placement.scope) {
    return -1;
  }
  if (!preview.places.empty()) {
    if (!placement.location ||
        std::find(preview.places.begin(), preview.places.end(),
                  *placement.location) == preview.places.end()) {
      return -1;
    }
    score += 4;
  }
  if (preview.subtype != ProjectSpritePreview::kEverySubtype) {
    if (placement.subtype && preview.subtype != *placement.subtype)
      return -1;
    score += 2;
  }
  if (preview.world != SpritePreviewWorld::kEither) {
    if ((preview.world == SpritePreviewWorld::kEon) != IsInEonAbyss(placement))
      return -1;
    score += 1;
  }
  return score;
}

std::vector<uint8_t> ReadArtFile(const std::filesystem::path& path) {
  // The largest sheet any preview uses is well under this.
  constexpr std::streamoff kMaxBytes = 0x40000;
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file || file.tellg() <= 0 || file.tellg() > kMaxBytes)
    return {};
  std::vector<uint8_t> bytes(static_cast<size_t>(file.tellg()));
  file.seekg(0);
  if (!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
    return {};
  return bytes;
}

// Collects the db bytes after `label`, across any labels that follow, until
// another kind of statement ends the block.
std::vector<uint8_t> ReadInlineArt(const std::string& source,
                                   std::string_view label) {
  std::vector<uint8_t> bytes;
  std::istringstream lines(source);
  std::string raw;
  bool found = false;
  while (std::getline(lines, raw)) {
    std::string_view line = raw;
    line = absl::StripAsciiWhitespace(line.substr(0, line.find(';')));
    if (!found) {
      found =
          absl::ConsumePrefix(&line, label) && absl::ConsumePrefix(&line, ":");
      if (!found)
        continue;
      line = absl::StripAsciiWhitespace(line);
    }
    if (line.empty() || line.back() == ':')
      continue;
    if (!absl::ConsumePrefix(&line, "db "))
      break;
    for (std::string_view value : absl::StrSplit(line, ',')) {
      value = absl::StripAsciiWhitespace(value);
      uint32_t byte = 0;
      if (!absl::ConsumePrefix(&value, "$") ||
          !absl::SimpleHexAtoi(value, &byte) || byte > 0xFF) {
        return {};
      }
      bytes.push_back(static_cast<uint8_t>(byte));
    }
  }
  return bytes;
}

// The game's 3bpp transfer: planes 0-1, then plane 2 with an empty plane 3.
std::vector<uint8_t> Expand3bpp(const std::vector<uint8_t>& packed) {
  std::vector<uint8_t> tiles(packed.size() / 24 * 32, 0);
  for (size_t tile = 0; tile < tiles.size() / 32; ++tile) {
    const uint8_t* from = packed.data() + tile * 24;
    uint8_t* to = tiles.data() + tile * 32;
    std::copy_n(from, 16, to);
    for (size_t row = 0; row < 8; ++row)
      to[16 + row * 2] = from[16 + row];
  }
  return tiles;
}

std::vector<uint8_t> LoadArt(const std::filesystem::path& root,
                             std::string_view name) {
  const size_t hash = name.find('#');
  auto bytes = ReadArtFile(root / std::string(name.substr(0, hash)));
  if (bytes.empty())
    return {};
  const bool packed =
      absl::EndsWith(name, ".lz2") || absl::EndsWith(name, "#lz2");
  if (hash != std::string_view::npos && !packed)
    return ReadInlineArt({bytes.begin(), bytes.end()}, name.substr(hash + 1));
  if (packed) {
    const auto unpacked = gfx::lc_lz2::DecompressExact(
        bytes.data(), bytes.size(), 0, 0x1000, /*big_endian_copy=*/false);
    return unpacked.ok() ? Expand3bpp(unpacked->data) : std::vector<uint8_t>{};
  }
  return bytes;
}

// Concatenates every upload, or returns nothing if any part is missing.
std::vector<uint8_t> LoadUploads(
    const std::vector<SpriteArtUpload>& uploads,
    const std::vector<std::filesystem::path>& roots) {
  std::map<std::string_view, std::vector<uint8_t>> files;
  std::vector<uint8_t> art;
  for (const auto& upload : uploads) {
    const auto [file, added] = files.try_emplace(upload.path);
    for (auto root = roots.begin();
         added && file->second.empty() && root != roots.end(); ++root) {
      file->second = LoadArt(*root, upload.path);
    }
    const size_t begin = upload.source_tile * size_t{32};
    const size_t size = upload.count * size_t{32};
    if (file->second.size() < begin + size)
      return {};
    for (size_t i = 0; i < upload.count; ++i) {
      const size_t row = i / 16, column = i % 16;
      const size_t tile = upload.blocks ? (row / 2 * 8 + column / 2) * 4 +
                                              row % 2 * 2 + column % 2
                                        : i;
      if (tile >= upload.count)
        return {};
      const auto source = file->second.begin() + begin + tile * 32;
      art.insert(art.end(), source, source + 32);
    }
  }
  return art;
}

}  // namespace

const SpriteOamLayout* SpriteOamRegistry::GetLayout(uint8_t sprite_id) {
  const auto& layouts = GetLayoutMap();
  auto it = layouts.find(sprite_id);
  // Callers that count tiles or sheets need a real pose.
  if (it != layouts.end() && it->second->unavailable_reason == nullptr) {
    return it->second;
  }
  return nullptr;
}

const SpriteOamLayout* SpriteOamRegistry::GetProjectPreview(
    uint8_t sprite_id, std::string_view hack_name,
    const SpritePreviewPlacement& placement) {
  if (!IsOracleOfSecrets(hack_name))
    return nullptr;
  SpritePreviewPlacement actual = placement;
  // Oracle's prep routines keep a subtype the room sets and otherwise pick one
  // from the spot. Overworld records have no subtype to set.
  if (placement.subtype.value_or(0) == 0 && placement.location &&
      placement.tile) {
    if (const auto spot =
            OracleLookAt(sprite_id, placement.scope, *placement.location,
                         placement.tile->first, placement.tile->second)) {
      actual.subtype = spot;
    }
  }
  const SpriteOamLayout* best = nullptr;
  int best_score = -1;
  for (const auto& preview : OraclePreviewLayouts()) {
    if (preview.layout.sprite_id != sprite_id)
      continue;
    // The first of equally close entries wins.
    if (const int score = MatchPreview(preview, actual); score > best_score) {
      best = &preview.layout;
      best_score = score;
    }
  }
  return best;
}

const SpriteOamLayout* SpriteOamRegistry::ResolvePreviewLayout(
    uint8_t sprite_id, std::string_view hack_name,
    const SpritePreviewPlacement& placement) {
  if (const auto* project =
          GetProjectPreview(sprite_id, hack_name, placement)) {
    return project;
  }
  const auto& layouts = GetLayoutMap();
  const auto it = layouts.find(sprite_id);
  return it != layouts.end() ? it->second : nullptr;
}

bool SpriteOamRegistry::IsProjectPreview(const SpriteOamLayout* layout,
                                         std::string_view hack_name) {
  if (!layout || !IsOracleOfSecrets(hack_name))
    return false;
  const auto previews = OraclePreviewLayouts();
  return std::any_of(
      previews.begin(), previews.end(),
      [layout](const auto& preview) { return &preview.layout == layout; });
}

const SpriteOamLayout* SpriteOamRegistry::GetPreviewOverride(
    uint8_t sprite_id, std::string_view hack_name) {
  return GetProjectPreview(sprite_id, hack_name,
                           SpritePreviewScope::kOverworld);
}

const SpriteOamLayout* SpriteOamRegistry::GetDungeonPreviewOverride(
    uint8_t sprite_id, std::string_view hack_name) {
  return GetProjectPreview(sprite_id, hack_name, SpritePreviewScope::kDungeon);
}

size_t SpriteOamLayout::UploadBytes() const {
  size_t bytes = 0;
  for (const auto& upload : uploads)
    bytes += upload.count * size_t{32};
  return bytes;
}

uint64_t SpriteOamLayout::SheetRevision(const GameData* game_data) const {
  // Claiming or unclaiming a row need not rewrite any pixels. Reserve zero
  // for missing art so cached thumbnails follow availability in both directions.
  if (!graphics_sheet || !game_data ||
      !game_data->HasGraphicsSheet(*graphics_sheet) ||
      game_data->IsUnclaimedGraphicsSheet(*graphics_sheet)) {
    return 0;
  }
  return 1 + game_data->GraphicsSheetRevision(*graphics_sheet);
}

bool SpritePreviewResourceCache::SetContext(std::string_view project_path,
                                            std::string_view assets_path,
                                            std::string_view hack_name,
                                            std::string_view code_path) {
  if (project_path_ == project_path && assets_path_ == assets_path &&
      hack_name_ == hack_name && code_path_ == code_path) {
    return false;
  }
  project_path_ = project_path;
  assets_path_ = assets_path;
  hack_name_ = hack_name;
  code_path_ = code_path;
  graphics_.clear();
  return true;
}

std::span<const uint8_t> SpritePreviewResourceCache::GetGraphics(
    const SpriteOamLayout* layout, const GameData* game_data) {
  if (layout && layout->graphics_sheet) {
    const auto sheet = *layout->graphics_sheet;
    if (!layout->SheetRevision(game_data) ||
        !SpriteOamRegistry::IsProjectPreview(layout, hack_name_)) {
      return {};
    }
    const auto pixels = game_data->GraphicsSheetPixels(sheet);
    return {pixels.data(), pixels.size()};
  }
  if (layout == nullptr || project_path_.empty() ||
      (layout->graphics_resource == nullptr && layout->uploads.empty()) ||
      !SpriteOamRegistry::IsProjectPreview(layout, hack_name_)) {
    return {};
  }
  const auto [entry, added] = graphics_.try_emplace(layout);
  auto& graphics = entry->second;
  if (!added) {
    return graphics;
  }
  const std::filesystem::path assets(assets_path_);
  if (!layout->uploads.empty()) {
    std::vector<std::filesystem::path> roots;
    if (!code_path_.empty())
      roots.emplace_back(code_path_);
    if (!assets_path_.empty())
      roots.push_back(assets);
    graphics = LoadUploads(layout->uploads, roots);
    return graphics;
  }
  if (assets_path_.empty()) {
    return graphics;
  }
  // Match ApplyManhandlaGraphics' whole OBJ page transfer, not a partial file.
  // Read at most this small fixed payload; reject truncated or oversized files.
  constexpr size_t kObjPageBytes = 0x2000;
  auto path = assets / layout->graphics_resource;
  // Projects may point assets_folder at the sprite folder or its parent.
  // An existing direct asset owns the preview, even when malformed.
  std::error_code error;
  if (std::filesystem::symlink_status(path, error).type() ==
      std::filesystem::file_type::not_found) {
    path = assets / "Sprites" / layout->graphics_resource;
  }
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file || file.tellg() != static_cast<std::streamoff>(kObjPageBytes)) {
    return graphics;
  }
  file.seekg(0);
  graphics.resize(kObjPageBytes);
  if (!file.read(reinterpret_cast<char*>(graphics.data()), graphics.size()) ||
      file.peek() != std::char_traits<char>::eof()) {
    graphics.clear();
  }
  return graphics;
}

std::optional<std::array<uint8_t, 4>> SpriteOamRegistry::GetRequiredSheets(
    uint8_t sprite_id) {
  const auto* layout = GetLayout(sprite_id);
  if (layout) {
    return layout->required_sheets;
  }
  return std::nullopt;
}

std::optional<std::array<uint8_t, 4>> SpriteOamRegistry::GetRequiredSheets(
    uint8_t sprite_id, const SpriteRequirementsCatalog* project_overrides,
    const SpriteLocationContext* location) {
  if (project_overrides == nullptr ||
      !project_overrides->is_project_catalog()) {
    return GetRequiredSheets(sprite_id);
  }
  auto to_raw = [](uint8_t global_sheet) -> uint8_t {
    return global_sheet >= kSpriteBlocksetGlobalSheetBase
               ? static_cast<uint8_t>(global_sheet -
                                      kSpriteBlocksetGlobalSheetBase)
               : global_sheet;
  };
  if (location != nullptr) {
    const auto eval =
        EvaluateSpriteLocationLoad(sprite_id, *location, project_overrides);
    if (eval.status == SpriteLoadStatus::kExemptPage0 ||
        eval.status == SpriteLoadStatus::kExemptDynamic ||
        eval.status == SpriteLoadStatus::kExemptOverride) {
      return std::array<uint8_t, 4>{0, 0, 0, 0};
    }
    if (eval.expected_primary.has_value() && eval.expected_primary->slot < 4 &&
        !eval.expected_primary->allowed_sheets.empty()) {
      std::array<uint8_t, 4> sheets{};
      sheets[eval.expected_primary->slot] =
          to_raw(eval.expected_primary->allowed_sheets.front());
      if (eval.expected_alt.has_value() && eval.expected_alt->slot < 4 &&
          eval.expected_alt->slot != eval.expected_primary->slot &&
          !eval.expected_alt->allowed_sheets.empty()) {
        sheets[eval.expected_alt->slot] =
            to_raw(eval.expected_alt->allowed_sheets.front());
      }
      return sheets;
    }
    return std::nullopt;
  }

  const auto* entry = project_overrides->Find(sprite_id);
  if (entry == nullptr) {
    return GetRequiredSheets(sprite_id);
  }
  if (entry->kind == SpriteRequirementKind::kPage0 ||
      entry->kind == SpriteRequirementKind::kDynamicVram) {
    return std::array<uint8_t, 4>{0, 0, 0, 0};
  }
  if (entry->primary.has_value() && entry->primary->slot < 4 &&
      !entry->primary->allowed_sheets.empty()) {
    std::array<uint8_t, 4> sheets{};
    sheets[entry->primary->slot] =
        to_raw(entry->primary->allowed_sheets.front());
    if (entry->alt_slot.has_value() && entry->alt_slot->slot < 4 &&
        entry->alt_slot->slot != entry->primary->slot &&
        !entry->alt_slot->allowed_sheets.empty()) {
      sheets[entry->alt_slot->slot] =
          to_raw(entry->alt_slot->allowed_sheets.front());
    }
    return sheets;
  }
  return std::nullopt;
}

bool SpriteOamRegistry::HasLayout(uint8_t sprite_id) {
  const auto& layouts = GetLayoutMap();
  return layouts.find(sprite_id) != layouts.end();
}

std::vector<const SpriteOamLayout*> SpriteOamRegistry::GetAllLayouts() {
  std::vector<const SpriteOamLayout*> result;
  const auto& layouts = GetLayoutMap();
  result.reserve(layouts.size());
  for (const auto& [id, layout] : layouts) {
    if (layout->unavailable_reason == nullptr)
      result.push_back(layout);
  }
  return result;
}

}  // namespace zelda3
}  // namespace yaze
