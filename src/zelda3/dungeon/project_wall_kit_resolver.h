#ifndef YAZE_ZELDA3_DUNGEON_PROJECT_WALL_KIT_RESOLVER_H_
#define YAZE_ZELDA3_DUNGEON_PROJECT_WALL_KIT_RESOLVER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

namespace yaze {
class Rom;
}

namespace yaze::zelda3 {

// Read-only project-source fallback resolver for dungeon wall-kit profiles on
// ROMs without compiled WKPM metadata. Reads:
//   <code_folder>/Dungeons/Data/wall_profiles/wall_profiles.json
//   <code_folder>/Dungeons/Data/wall_profiles/<words>.words.json
//   <code_folder>/Dungeons/Data/kits/<kit>.kit.json
// and their referenced 3bpp sheets/palettes without modifying ROM or project
// files. Groups tagged with `"world": "abyss"` take precedence only when
// loading the alternate world.
class ProjectWallKitResolver {
 public:
  static absl::StatusOr<std::optional<ProjectWallKitResolver>>
  LoadFromCodeFolder(const std::filesystem::path& code_folder,
                     bool abyss_world = false);

  bool empty() const {
    return room_to_profile_.empty() && profiles_.empty() && kit_ids_.empty();
  }
  bool HasRoom(int room_id) const;
  bool HasProfile(std::string_view profile_name) const;
  bool HasKit(std::string_view kit_id) const;
  std::string ProfileNameForRoom(int room_id) const;
  std::string KitNameForRoom(int room_id) const;
  struct RoomTileTypes {
    std::optional<uint8_t> base_blockset;
    std::map<uint16_t, uint8_t> overrides;
  };
  // The private row's original blockset and any per-character TILEATTR
  // replacements, applied before the room's object and door passes.
  absl::StatusOr<RoomTileTypes> TileTypesForRoom(int room_id) const;
  struct GraphicsRoute {
    int slot = -1;
    int source_sheet = -1;
    int expected_sheet = -1;
    int target_sheet = -1;
    int world = -1;
    std::string asset;
    bool global_bg_sheet = false;
  };
  absl::StatusOr<std::vector<GraphicsRoute>> GraphicsRoutes(
      std::string_view kit) const;
  absl::StatusOr<std::string> GraphicsSourceKitName(
      std::string_view kit_id) const;
  std::string KitNameForProfile(std::string_view profile_name) const;
  std::string ProfileNameForKit(std::string_view kit_id) const;
  std::string WordsFileForProfile(std::string_view profile_name) const;
  std::vector<int> RoomsForProfile(std::string_view profile_name) const;
  std::vector<std::string> ListProfiles() const;
  std::vector<std::string> ListKits() const;

  absl::StatusOr<std::optional<WallKitRoomProfile>> ResolveForRoom(
      int room_id, const Rom& rom) const;
  absl::StatusOr<std::optional<WallKitRoomProfile>> ResolveForProfile(
      std::string_view profile_name, const Rom& rom) const;
  absl::StatusOr<std::optional<WallKitRoomProfile>> ResolveForKit(
      std::string_view kit_id, const Rom& rom) const;

  std::filesystem::path KitJsonPath(std::string_view kit_id) const;
  const std::filesystem::path& code_folder() const { return code_folder_; }

 private:
  struct ProfileSpec {
    uint8_t id = 0;
    std::string name;
    std::string words;
    std::string kit;
    bool blank_column_caps = false;
    std::optional<std::array<uint8_t, 5>> diagonal_face_palettes;
  };

  struct PaletteSplice {
    size_t first = 0;
    std::vector<uint16_t> words;
  };

  struct PaletteSpec {
    std::optional<uint8_t> copy_of;
    std::optional<uint16_t> copy_offset;
    std::vector<PaletteSplice> splices;
  };

  struct CachedProfileAssets {
    uint8_t profile_id = 0;
    uint8_t sync_style = 0;
    uint64_t slot6_high_palette = 0;
    std::map<uint16_t, std::vector<uint16_t>> class_words;
    std::map<uint16_t, std::vector<uint8_t>> sheet_overrides;
    std::map<uint16_t, WallKitRoomProfile::SheetWindowRemap>
        sheet_window_remaps;
    std::optional<PaletteSpec> palette_spec;
    std::optional<DoorFramePatternSet> door_frames;
    std::set<int> native_grand_exit_rooms;
  };

  absl::Status LoadProfileWords(const ProfileSpec& spec,
                                CachedProfileAssets& assets) const;
  absl::StatusOr<const CachedProfileAssets*> LoadProfileAssets(
      const std::string& profile_name) const;
  absl::StatusOr<const CachedProfileAssets*> LoadKitAssets(
      const std::string& kit_id) const;
  absl::Status ApplyKitFileToAssets(const std::string& kit_id,
                                    CachedProfileAssets* assets) const;
  absl::StatusOr<WallKitRoomProfile> BuildWallKitRoomProfile(
      const CachedProfileAssets& assets, const Rom& rom) const;

  std::filesystem::path code_folder_;
  std::filesystem::path wall_profiles_dir_;
  std::filesystem::path kits_dir_;
  std::map<uint16_t, std::vector<uint8_t>> dungeon_base_sheets_;
  std::unordered_map<std::string, ProfileSpec> profiles_;
  std::set<std::string> kit_ids_;
  std::unordered_map<int, std::string> room_to_profile_;
  mutable std::unordered_map<std::string, CachedProfileAssets> cache_;
  mutable std::unordered_map<std::string, CachedProfileAssets> kit_cache_;
};

struct KitPaletteSplice {
  size_t first = 0;
  std::vector<uint16_t> words;
};

struct KitPaletteDocument {
  std::string kit_id;
  std::filesystem::path kit_json_path;
  std::string target_field = "expanded_palette";
  std::optional<uint8_t> palette_id;
  uint8_t copy_of = 0;
  uint16_t copy_offset = 0;
  std::array<uint16_t, DungeonWallKitMetadata::kExpandedPaletteWordCount>
      base_words{};
  std::array<uint16_t, DungeonWallKitMetadata::kExpandedPaletteWordCount>
      words{};
};

absl::StatusOr<KitPaletteDocument> LoadKitPaletteDocument(
    const std::filesystem::path& kit_json_path, const Rom& rom);

std::vector<KitPaletteSplice> BuildMinimalPaletteSplices(
    const std::array<uint16_t,
                     DungeonWallKitMetadata::kExpandedPaletteWordCount>&
        base_words,
    const std::array<uint16_t,
                     DungeonWallKitMetadata::kExpandedPaletteWordCount>& words);

absl::Status SaveKitPaletteDocument(const KitPaletteDocument& doc);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_PROJECT_WALL_KIT_RESOLVER_H_
