#ifndef YAZE_CORE_TERRAIN_CATALOG_H_
#define YAZE_CORE_TERRAIN_CATALOG_H_

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "nlohmann/json.hpp"

namespace yaze::core {

inline constexpr char kAlttpOverworldTile16Adapter[] =
    "alttp.overworld.tile16.v1";

// Browse-oriented summary for one Tile16 ID (tags may come from any binding
// that references the ID; fingerprint match is optional and separate).
struct TerrainTileAnnotation {
  std::string entry_id;
  std::string name;
  std::string category;
  std::string review_state;  // suggested | reviewed
  std::vector<std::string> tags;
};

// Game-independent project metadata. Adapters supply opaque, content-derived
// definition/profile fingerprints; the catalog never reads or writes ROMs.
class TerrainCatalog {
 public:
  static absl::StatusOr<TerrainCatalog> Parse(std::string_view text);
  static absl::StatusOr<TerrainCatalog> LoadFromFile(const std::string& path);
  const nlohmann::json& document() const { return document_; }
  nlohmann::json& mutable_document() { return document_; }
  std::vector<nlohmann::json> Resolve(std::string_view adapter, int tile_id,
                                      std::string_view definition,
                                      std::string_view profile) const;

  // Index entries by tile_id for inventory browse (ignores fingerprints).
  // When multiple entries bind the same ID, prefers reviewed and merges tags.
  std::map<int, TerrainTileAnnotation> IndexByTileId(
      std::string_view adapter = kAlttpOverworldTile16Adapter) const;

  // Upsert a material label binding for tile_id. Uses placeholder fingerprints
  // when none are supplied so inventory authoring can proceed without a full
  // terrain export; set review_state to "reviewed" after visual confirmation.
  absl::Status UpsertTileLabel(std::string_view adapter, int tile_id,
                               std::string_view entry_id, std::string_view name,
                               std::string_view category,
                               std::string_view review_state,
                               const std::vector<std::string>& tags,
                               std::string_view definition_fingerprint = {},
                               std::string_view profile_fingerprint = {});

  absl::Status SaveToFile(const std::string& path) const;

 private:
  nlohmann::json document_;
};

// Stable change detector, not a cryptographic integrity guarantee.
std::string TerrainFingerprint(std::string_view bytes);

}  // namespace yaze::core
#endif
