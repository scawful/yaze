#ifndef YAZE_CORE_TRADE_CHAIN_MANIFEST_H_
#define YAZE_CORE_TRADE_CHAIN_MANIFEST_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::project {
struct YazeProject;
}  // namespace yaze::project

namespace yaze::core {

enum class TradeLocationKind {
  kOverworld = 0,
  kRoom = 1,
};

std::string_view TradeLocationKindToString(TradeLocationKind kind);
absl::StatusOr<TradeLocationKind> ParseTradeLocationKind(std::string_view raw);

// One step in a manifest-driven trade/item progression chain.
struct TradeChainStep {
  int step_index = 1;
  std::string label;
  std::string icon_asset_id;
  std::string icon_source;
  std::vector<int> icon_tiles;
  int icon_palette = 0;
  int giver_sprite_id = -1;
  int giver_subtype = 0;
  std::string giver_asset_id;
  TradeLocationKind location_kind = TradeLocationKind::kOverworld;
  int location_id = 0;
  int dialogue_id = 0;
  int reward_item_id = -1;
  std::string notes;

  bool operator==(const TradeChainStep& other) const = default;
};

// One ordered trade/item chain backed by a progression save address.
struct TradeChainDefinition {
  std::string id;
  std::string title;
  uint32_t save_address = 0;
  int max_steps = 16;
  std::vector<TradeChainStep> steps;

  bool operator==(const TradeChainDefinition& other) const = default;
};

// Generic project manifest describing trade/item progression chains rooted
// under code_folder (default: Data/trade_chains.json).
struct TradeChainManifest {
  static constexpr const char* kDefaultRelativePath = "Data/trade_chains.json";
  static constexpr int kSchemaVersion = 1;
  static constexpr int kMinMaxSteps = 1;
  static constexpr int kMaxMaxSteps = 255;
  static constexpr int kMaxIconTileId = 0x3FF;     // 10-bit SNES tile ID.
  static constexpr size_t kMaxIconTileCount = 16;  // Up to 4x4 8x8 tiles.
  static constexpr int kMaxIconPalette = 7;        // SNES 2BPP/OAM bank 0..7.
  static constexpr int kMaxOverworldMapId = 0xBF;  // Maps $00..$BF.
  static constexpr int kMaxRoomId = 0x127;         // Rooms $000..$127.
  static constexpr int kMaxSpriteId = 0xFF;
  static constexpr int kMaxSpriteSubtype = 0xFF;
  static constexpr int kMaxDialogueId = 0xFFFF;
  static constexpr int kMaxRewardItemId = 0xFF;
  static constexpr uint32_t kMaxSaveAddress = 0xFFFFFFu;
  static constexpr size_t kMenuBannerMaxChars = 14;

  int schema_version = kSchemaVersion;
  std::string description;
  std::string manifest_path;
  std::string code_root;
  std::vector<TradeChainDefinition> chains;

  absl::Status Validate() const;
  std::string Serialize() const;

  // Resolves an existing <code_folder>/Data/trade_chains.json when present.
  static absl::StatusOr<std::filesystem::path> ResolveManifestPath(
      const project::YazeProject& project);

  // Returns the canonical default manifest path under <code_folder> even when
  // the file does not exist on disk yet.
  static absl::StatusOr<std::filesystem::path> DefaultManifestPath(
      const project::YazeProject& project);

  static absl::StatusOr<TradeChainManifest> Parse(
      const std::string& json_text,
      const std::filesystem::path& manifest_path = {},
      const std::filesystem::path& code_root = {});

  static absl::StatusOr<TradeChainManifest> LoadFromFile(
      const std::filesystem::path& manifest_path,
      const std::filesystem::path& code_root = {});

  static absl::StatusOr<TradeChainManifest> Load(
      const project::YazeProject& project);

  // Validates, serializes, and writes atomically via temp-file + rename.
  absl::Status SaveToFile(const std::filesystem::path& path) const;

  // CAS-protected atomic write verifying the on-disk bytes still match
  // `expected_bytes` (or that the target did not exist when nullopt).
  absl::Status SaveToFile(
      const std::filesystem::path& path,
      const std::optional<std::string>& expected_bytes) const;
};

// Returns true when `id` contains only [A-Za-z0-9_-], is non-empty, and is
// <= 128 characters.
bool IsSafeTradeChainId(std::string_view id);

// Rejects empty paths, NUL bytes, absolute paths, drive prefixes, and `..`
// traversal segments.
absl::Status ValidateTradeChainRelativePath(const std::string& value,
                                            const char* field_name);

// Resolves a manifest-relative path strictly inside `code_root`.
absl::StatusOr<std::filesystem::path> ResolveTradeChainAssetPath(
    const std::filesystem::path& code_root, const std::string& relative_path);

// Returns a 14-character banner preview string for compact menu displays.
std::string FormatTradeChainMenuBanner(
    std::string_view label,
    size_t max_chars = TradeChainManifest::kMenuBannerMaxChars);

// Swaps two steps' payloads while keeping monotonic step_index values aligned
// with their sequence positions.
bool SwapTradeChainSteps(TradeChainDefinition* chain, size_t index_a,
                         size_t index_b);

// Reassigns sequential step_index values (start_index, start_index + 1, ...).
bool ReindexTradeChainSteps(TradeChainDefinition* chain, int start_index = 1);

}  // namespace yaze::core

#endif  // YAZE_CORE_TRADE_CHAIN_MANIFEST_H_
