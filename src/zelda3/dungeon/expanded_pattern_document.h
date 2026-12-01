#ifndef YAZE_ZELDA3_DUNGEON_EXPANDED_PATTERN_DOCUMENT_H_
#define YAZE_ZELDA3_DUNGEON_EXPANDED_PATTERN_DOCUMENT_H_

#include <memory>
#include "core/source_artifact_publisher.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"

namespace yaze::zelda3 {

// Cell words and coordinates are those of the selected facing. Publication and
// preview invert that facing before applying words to the shared binary asset.
struct ExpandedPatternDocument {
  static absl::StatusOr<ExpandedPatternDocument> Open(
      const Rom& rom, const std::filesystem::path& code, uint16_t id,
      uint8_t param, uint8_t flags);
  absl::StatusOr<std::map<uint32_t, uint16_t>> PreviewWordOverrides() const;
  bool UsesAsset(const ExpandedEntityCatalog& catalog, uint16_t id,
                 uint8_t param) const;
  bool uses_project_catalog() const { return source_catalog_ != nullptr; }
  absl::StatusOr<const ExpandedEntityCatalog*> PreviewCatalog() const;
  absl::StatusOr<std::vector<core::SourceArtifactUpdate>> Changes() const;

  ResolvedTilePatternGrid grid;
  std::vector<uint16_t> original;
  std::filesystem::path asset_path;
  std::string asset_before;

 private:
  absl::StatusOr<std::vector<uint16_t>> SourceWords() const;
  std::shared_ptr<ExpandedEntityCatalog> source_catalog_;
  std::vector<CustomObject*> preview_stamps_;
  std::filesystem::path catalog_path_;
  std::string catalog_before_;
  std::vector<uint32_t> asset_offsets_;
  uint16_t flip_mask_ = 0;
  uint16_t forced_bits_ = 0;
};
}  // namespace yaze::zelda3
#endif
