#include "zelda3/dungeon/expanded_pattern_document.h"

#include <fstream>
#include <iterator>

#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"

namespace yaze::zelda3 {
namespace fs = std::filesystem;
absl::StatusOr<ExpandedPatternDocument> ExpandedPatternDocument::Open(
    const Rom& rom, const fs::path& code, uint16_t id, uint8_t param,
    uint8_t flags) {
  ExpandedEntityCatalog catalog;
  RETURN_IF_ERROR(catalog.LoadFromRom(rom));
  ExpandedPatternDocument doc;
  doc.catalog_path_ = code / "Data/dungeons/expanded_objects.json";
  std::ifstream catalog_input(doc.catalog_path_, std::ios::binary);
  if (!catalog_input)
    return absl::NotFoundError("Missing expanded object catalog: " +
                               doc.catalog_path_.string());
  doc.catalog_before_.assign(std::istreambuf_iterator<char>(catalog_input), {});
  if (catalog_input.bad())
    return absl::DataLossError("Unable to read expanded object catalog");
  if (!catalog.has_objects_table()) {
    RETURN_IF_ERROR(
        catalog.LoadObjectsJsonFromString(doc.catalog_before_, code));
    const auto doors_path = code / "Data/dungeons/expanded_doors.json";
    std::error_code ec;
    if (fs::exists(doors_path, ec))
      RETURN_IF_ERROR(catalog.LoadDoorsJsonFromFile(doors_path, code));
    doc.source_catalog_ =
        std::make_shared<ExpandedEntityCatalog>(std::move(catalog));
  }
  const auto& active = doc.source_catalog_ ? *doc.source_catalog_ : catalog;
  ASSIGN_OR_RETURN(const auto draw, active.ResolveObjectForDraw(id, param));
  const uint32_t bytecode_pc = draw.BytecodePc(param);
  if (!bytecode_pc && !doc.source_catalog_)
    return absl::FailedPreconditionError(
        "Expanded placement has no compiled bytecode");
  ASSIGN_OR_RETURN(const auto filename,
                   FindExpandedObjectAsset(doc.catalog_before_, draw, param));
  ASSIGN_OR_RETURN(const auto asset,
                   LoadCustomObjectAsset(code.string(), filename));
  std::vector<uint32_t> pcs;
  if (doc.source_catalog_) {
    ASSIGN_OR_RETURN(doc.preview_stamps_,
                     doc.source_catalog_->FindProjectAssetTilemaps(
                         doc.catalog_before_, filename));
    pcs.resize(asset.object.tiles.size(), 0);
  } else {
    ASSIGN_OR_RETURN(pcs,
                     ExpandedBytecodeWordAddresses(rom.vector(), bytecode_pc));
  }
  ASSIGN_OR_RETURN(doc.asset_offsets_,
                   ExpandedBytecodeWordAddresses(asset.source_bytes, 0));
  const auto& compiled = draw.tilemap->tiles;
  if (asset.object.tiles.size() != compiled.size() ||
      pcs.size() != compiled.size() ||
      doc.asset_offsets_.size() != compiled.size())
    return absl::FailedPreconditionError(
        "Expanded source and compiled stamp have different geometry");
  doc.asset_path = asset.resolved_path;
  doc.asset_before.assign(asset.source_bytes.begin(), asset.source_bytes.end());
  doc.grid.label = filename;
  doc.grid.cols = draw.width_tiles;
  doc.grid.rows = draw.height_tiles;
  doc.grid.column_major = false;
  doc.grid.note = "A zero word leaves the previous room tile visible.";
  const bool flip_h =
      draw.variant_h_flip != ((flags & kExpandedFlagHFlip) != 0);
  const bool flip_v =
      draw.variant_v_flip != ((flags & kExpandedFlagVFlip) != 0);
  doc.flip_mask_ = (flip_h ? 0x4000 : 0) | (flip_v ? 0x8000 : 0);
  doc.forced_bits_ =
      (draw.def->entry_flags & kExpandedEntryFlagSpritePage) ? 0x0300 : 0;
  for (size_t i = 0; i < compiled.size(); ++i) {
    const auto& tile = asset.object.tiles[i];
    if (tile.rel_x != compiled[i].rel_x || tile.rel_y != compiled[i].rel_y ||
        tile.rel_x >= doc.grid.cols || tile.rel_y >= doc.grid.rows)
      return absl::FailedPreconditionError(
          "Expanded source tile is outside its compiled placement");
    const int x = flip_h ? doc.grid.cols - 1 - tile.rel_x : tile.rel_x;
    const int y = flip_v ? doc.grid.rows - 1 - tile.rel_y : tile.rel_y;
    const uint16_t placed =
        tile.tile_data ? (tile.tile_data | doc.forced_bits_) ^ doc.flip_mask_
                       : 0;
    doc.grid.cells.push_back({x, y, pcs[i], placed, false});
    doc.original.push_back(placed);
  }
  return doc;
}

bool ExpandedPatternDocument::UsesAsset(const ExpandedEntityCatalog& catalog,
                                        uint16_t id, uint8_t param) const {
  auto draw = catalog.ResolveObjectForDraw(id, param);
  if (!draw.ok())
    return false;
  auto file = FindExpandedObjectAsset(catalog_before_, *draw, param);
  return file.ok() && *file == grid.label;
}

absl::StatusOr<std::vector<uint16_t>> ExpandedPatternDocument::SourceWords()
    const {
  std::vector<uint16_t> words;
  words.reserve(grid.cells.size());
  if (grid.cells.size() != asset_offsets_.size() ||
      original.size() != asset_offsets_.size())
    return absl::FailedPreconditionError("Expanded stamp size changed");
  for (size_t i = 0; i < grid.cells.size(); ++i) {
    const auto offset = asset_offsets_[i];
    if (offset + 1 >= asset_before.size())
      return absl::FailedPreconditionError(
          "Expanded source snapshot no longer matches the stamp");
    const auto before = static_cast<uint8_t>(asset_before[offset]) |
                        (static_cast<uint8_t>(asset_before[offset + 1]) << 8);
    const auto desired = grid.cells[i].word;
    uint16_t raw = before;
    if (desired != original[i]) {
      if (desired == 0)
        raw = 0;
      else {
        if ((desired & forced_bits_) != forced_bits_)
          return absl::InvalidArgumentError(
              "This expanded object requires the sprite character page");
        raw =
            ((desired ^ flip_mask_) & ~forced_bits_) | (before & forced_bits_);
        if (!raw) {
          // A raw zero skips drawing. Preserve a visible tile zero by using
          // a redundant forced bit when the sprite page supplies one.
          if (!forced_bits_)
            return absl::InvalidArgumentError(
                "This word encodes a transparent step in this orientation");
          raw = forced_bits_;
        }
      }
    }
    words.push_back(raw);
  }
  return words;
}

absl::StatusOr<const ExpandedEntityCatalog*>
ExpandedPatternDocument::PreviewCatalog() const {
  if (!source_catalog_)
    return absl::FailedPreconditionError(
        "This placement uses ROM word overrides");
  ASSIGN_OR_RETURN(auto words, SourceWords());
  for (auto* stamp : preview_stamps_) {
    if (stamp->tiles.size() != words.size())
      return absl::FailedPreconditionError("Expanded asset geometry changed");
    for (size_t i = 0; i < words.size(); ++i)
      stamp->tiles[i].tile_data = words[i];
  }
  return source_catalog_.get();
}

absl::StatusOr<std::map<uint32_t, uint16_t>>
ExpandedPatternDocument::PreviewWordOverrides() const {
  std::map<uint32_t, uint16_t> overrides;
  if (source_catalog_)
    return overrides;
  ASSIGN_OR_RETURN(const auto words, SourceWords());
  for (size_t i = 0; i < words.size(); ++i)
    overrides.emplace(grid.cells[i].pc_address, words[i]);
  return overrides;
}

absl::StatusOr<std::vector<core::SourceArtifactUpdate>>
ExpandedPatternDocument::Changes() const {
  ASSIGN_OR_RETURN(const auto words, SourceWords());
  std::string after = asset_before;
  for (size_t i = 0; i < grid.cells.size(); ++i) {
    const uint16_t word = words[i];
    const auto offset = asset_offsets_[i];
    after[offset] = static_cast<char>(word & 0xff);
    after[offset + 1] = static_cast<char>(word >> 8);
  }
  return std::vector<core::SourceArtifactUpdate>{
      {asset_path, asset_before, std::move(after)},
      {catalog_path_, catalog_before_, catalog_before_}};
}
}  // namespace yaze::zelda3
