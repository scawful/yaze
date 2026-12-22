#ifndef YAZE_CORE_ORACLE_APOTHECARY_INDEX_H_
#define YAZE_CORE_ORACLE_APOTHECARY_INDEX_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/custom_gfx_manifest.h"
#include "hacks/oracle/oracle_progression.h"

namespace yaze {
class Rom;
namespace zelda3 {
struct GameData;
class Overworld;
class SpritePreviewResourceCache;
}  // namespace zelda3

namespace core {

enum class ApothecaryCategory {
  kAll,
  kBoss,
  kEnemy,
  kNpc,
  kObject,
  kItem,
};

enum class ApothecaryFormat {
  k4Bpp,
  k3Bpp,
  kCandidate,
};

struct ApothecaryRgba {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
  uint8_t a = 0;
};

// Decoded planar or CGRAM-indexed live bitmap pixels (zero disk PNGs for landed
// assets). Index 0 stays transparent.
struct ApothecaryPixelSheet {
  int width = 0;
  int height = 0;
  int bpp = 4;
  std::vector<uint8_t> indexed_pixels;
  std::vector<ApothecaryRgba> palette_rgba;
  std::vector<uint16_t> bgr555_words;
  std::string source_label;
  std::string palette_label;

  [[nodiscard]] bool valid() const {
    return width > 0 && height > 0 &&
           indexed_pixels.size() ==
               static_cast<size_t>(width) * static_cast<size_t>(height);
  }
  [[nodiscard]] std::vector<uint8_t> ToRgbaBytes() const;
};

struct ApothecaryBeatInfo {
  std::string id;
  std::string label;
  std::string summary;
};

struct ApothecaryPlacement {
  enum class Kind {
    kOverworld,
    kUnderworld,
    kChest,
  };

  Kind kind = Kind::kOverworld;
  int map_or_room_id = 0;  // OW: 0x00..0xBF, UW/Chest: descriptor room ID
  int phase = 0;           // OW phase 0..2, 0 for UW
  int x = 0;
  int y = 0;
  int sprite_id = -1;
  int subtype = 0;
  uint8_t chest_item_id = 0;
  bool big_chest = false;
  std::string world;   // "world0", "world1", "sky", "uw"
  std::string target;  // "ow:0x3A" or "room:0x04B"
  std::string label;
};

struct ApothecaryChestRecord {
  int room_id = 0;
  uint8_t item_id = 0;
  bool big_chest = false;
};

struct ApothecaryVariant {
  std::string name;
  std::string display_label;
  std::string world_scope;
  std::string room_scope;
  std::string subtype;
  std::string notes;
};

struct ApothecaryTrackerItem {
  std::string id;
  std::string name;
  std::string beat_id;
  std::string location;
  std::string receipt_hex;
  std::string sram_label;
  int room_id = -1;
  std::optional<uint8_t> rom_chest_item_id;
  bool reconciled_with_rom = false;
};

// Donor sheet / audition metadata ONLY for unlanded QUEUE.md candidates.
struct ApothecaryCandidate {
  std::string id;
  std::string title;
  std::string queue_status;
  std::string category;
  std::string note;
  std::string sheet_path;
  std::string preview_override_path;
  std::vector<std::string> match_ids;
  std::vector<std::string> worlds;
  std::vector<std::string> beat_ids;
};

struct ApothecaryFeedbackRecord {
  std::string verdict;
  std::string beat_id;
  std::string target_world;
  std::string note;
  std::string updated_at;
};

struct ApothecaryEntry {
  std::string id;
  std::string sprite_id;
  int numeric_sprite_id = -1;
  std::string title;
  std::string subtitle;
  ApothecaryCategory category = ApothecaryCategory::kNpc;
  ApothecaryFormat format = ApothecaryFormat::k3Bpp;
  std::string format_label;
  std::vector<std::string> worlds;
  std::vector<std::string> areas;
  std::vector<std::string> rooms;
  std::vector<ApothecaryPlacement> placements;
  std::vector<ApothecaryVariant> variants;
  std::vector<std::string> paths;
  std::string manifest_id;
  std::vector<std::string> beat_ids;
  std::vector<ApothecaryTrackerItem> tracker_items;
  std::string notes;
  std::string primary_target;
  bool live_rom_scanned = false;
  int default_sheet_id = -1;
  std::optional<ApothecaryCandidate> candidate;
  std::optional<ApothecaryFeedbackRecord> feedback;
};

struct ApothecaryCounts {
  int total = 0;
  int boss = 0;
  int enemy = 0;
  int npc = 0;
  int object = 0;
  int item = 0;
  int four_bpp = 0;
  int three_bpp = 0;
  int candidate_only = 0;
  int has_candidate = 0;
  int has_feedback = 0;
  int live_ow_placements = 0;
  int live_uw_placements = 0;
  int live_chests = 0;
};

struct ApothecaryRomScanResult {
  bool rom_loaded = false;
  std::string rom_title;
  int ow_maps_scanned = 0;
  int uw_rooms_scanned = 0;
  std::map<int, std::vector<ApothecaryPlacement>> placements_by_sprite;
  std::map<int, std::vector<ApothecaryChestRecord>> chests_by_room;
  std::vector<ApothecaryChestRecord> all_chests;
  int total_ow_placements = 0;
  int total_uw_placements = 0;
};

struct ApothecaryIndexLoadOptions {
  std::filesystem::path code_root;
  std::filesystem::path board_dir;
  std::filesystem::path queue_md_path;
  std::filesystem::path minish_dir;
  std::filesystem::path brain_media_dir;
  Rom* rom = nullptr;
  zelda3::GameData* game_data = nullptr;
  const zelda3::Overworld* cached_overworld = nullptr;
  bool scan_rom_placements = true;
  bool include_vanilla_rom_sprites = true;
};

struct ApothecaryIndex {
  std::string generated_at;
  bool rom_loaded = false;
  std::string rom_title;
  std::string code_root;
  std::string board_dir;
  CustomGfxManifest custom_gfx_manifest;
  std::vector<ApothecaryCandidate> queue_candidates;
  std::map<std::string, ApothecaryFeedbackRecord> feedback_by_id;
  std::vector<ApothecaryEntry> entries;
  ApothecaryCounts counts;
  std::vector<std::string> warnings;

  static absl::StatusOr<ApothecaryIndex> Load(
      const ApothecaryIndexLoadOptions& opts);

  void RecomputeCounts();
  [[nodiscard]] const ApothecaryEntry* FindEntry(std::string_view id) const;
  [[nodiscard]] ApothecaryEntry* FindMutableEntry(std::string_view id);
};

// Canonical metadata & predicates.
const std::vector<ApothecaryBeatInfo>& CanonicalApothecaryBeats();
bool IsApothecaryBeatSatisfied(std::string_view beat_id,
                               const OracleProgressionState& state);
const std::vector<std::string>& ValidApothecaryVerdicts();
std::string ApothecaryVerdictLabel(std::string_view verdict);
std::string ApothecaryCategoryName(ApothecaryCategory category);
ApothecaryCategory ParseApothecaryCategory(std::string_view value);
std::string ApothecaryFormatName(ApothecaryFormat format);

// Live ROM & asset decoding (zero static PNG screenshots for landed assets).
absl::StatusOr<ApothecaryPixelSheet> DecodeCustomGfxLiveSheet(
    const CustomGfxManifest& manifest, const CustomGfxAsset& asset,
    size_t page_index = 0);

absl::StatusOr<ApothecaryPixelSheet> DecodeRomSpriteLiveSheet(
    int sprite_id, Rom* rom, const zelda3::GameData* game_data,
    const ApothecaryPlacement* hint_placement = nullptr,
    const zelda3::Overworld* cached_overworld = nullptr,
    std::string_view hack_name = {},
    zelda3::SpritePreviewResourceCache* resources = nullptr);

absl::StatusOr<ApothecaryPixelSheet> DecodeRomItemSheet(
    uint8_t item_id, const zelda3::GameData* game_data);

// Live ROM placement & chest scanning.
absl::StatusOr<std::vector<ApothecaryChestRecord>> ScanRomChests(
    const Rom* rom);

absl::StatusOr<ApothecaryRomScanResult> ScanRomPlacements(
    Rom* rom, const zelda3::Overworld* cached_overworld = nullptr);

// Unlanded intake queue parser (`QUEUE.md` + donor candidate metadata).
absl::StatusOr<std::vector<ApothecaryCandidate>> ParseIntakeQueueMarkdown(
    const std::filesystem::path& queue_md_path,
    const std::filesystem::path& minish_dir = {},
    const std::filesystem::path& brain_media_dir = {},
    const std::filesystem::path& code_root = {});

// Feedback persistence & HTTP sync contract.
using ApothecaryHttpPostFn =
    std::function<absl::StatusOr<std::pair<int, std::string>>(
        const std::string& url, const std::string& json_body)>;

struct ApothecaryFeedbackSubmitResult {
  bool ok = false;
  bool synced_remote = false;
  bool saved_local = false;
  std::string message;
  ApothecaryFeedbackRecord record;
};

absl::Status ValidateApothecaryFeedback(std::string_view entry_id,
                                        const ApothecaryFeedbackRecord& record);

absl::StatusOr<std::map<std::string, ApothecaryFeedbackRecord>>
LoadApothecaryFeedback(const std::filesystem::path& feedback_path);

absl::Status SaveApothecaryFeedback(
    const std::filesystem::path& feedback_path,
    const std::map<std::string, ApothecaryFeedbackRecord>& records);

absl::Status AppendApothecaryUpdateJsonl(
    const std::filesystem::path& updates_path, std::string_view entry_id,
    const ApothecaryFeedbackRecord& record);

ApothecaryFeedbackSubmitResult SubmitApothecaryFeedback(
    const std::filesystem::path& board_dir, std::string_view entry_id,
    ApothecaryFeedbackRecord record, ApothecaryHttpPostFn http_post = nullptr,
    std::string_view base_url = "http://127.0.0.1:55260");

}  // namespace core
}  // namespace yaze

#endif  // YAZE_CORE_ORACLE_APOTHECARY_INDEX_H_
