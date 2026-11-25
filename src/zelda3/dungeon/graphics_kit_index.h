#ifndef YAZE_ZELDA3_DUNGEON_GRAPHICS_KIT_INDEX_H_
#define YAZE_ZELDA3_DUNGEON_GRAPHICS_KIT_INDEX_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace yaze {
class Rom;
}

namespace yaze::zelda3 {

class DungeonStyleManifest;
class ProjectWallKitResolver;
class Room;
struct DungeonWallKitMetadata;
struct GameData;

namespace abyss_gbc {
class Coverage;
class StyleConfig;
}  // namespace abyss_gbc

enum class GraphicsKitSourceKind : uint8_t {
  kVanilla = 0,
  kProjectWallKit = 1,
  kCompiledWkpm = 2,
  kAlternateStyle = 3,
};

enum GraphicsKitPartFlags : uint32_t {
  kPartNone = 0,
  kPartWalls = 1u << 0,
  kPartDoors = 1u << 1,
  kPartObjects = 1u << 2,
  kPartFloors = 1u << 3,
  kPartSheets = 1u << 4,
  kPartPalette = 1u << 5,
};

/**
 * @brief Unified metadata record for a dungeon graphics kit, compiled wall
 *        profile, or alternate overlay style.
 */
struct GraphicsKitRecord {
  std::string id;
  std::string display_name;
  std::string profile_name;
  GraphicsKitSourceKind source_kind = GraphicsKitSourceKind::kVanilla;
  uint32_t parts = kPartNone;
  std::optional<uint8_t> compiled_profile_id;
  std::vector<int> rooms;
  std::vector<uint16_t> overridden_sheets;

  bool HasPart(GraphicsKitPartFlags flag) const {
    return (parts & static_cast<uint32_t>(flag)) != 0;
  }
};

enum class RoomGraphicsSlotSource : uint8_t {
  kVanilla = 0,
  kKit = 1,
  kAlternateStyle = 2,
  kOverride = 3,
};

/**
 * @brief Resolved per-slot diagnostics for a dungeon room's 16 sheet slots.
 */
struct RoomGraphicsSlotInfo {
  int slot = 0;
  uint8_t sheet_id = 0;
  int bpp = 3;
  RoomGraphicsSlotSource source = RoomGraphicsSlotSource::kVanilla;
  std::string source_label;
  int shared_room_count = 0;
};

/**
 * @brief Bidirectional summary of a room's effective graphics blocks and kits.
 */
struct RoomGraphicsSummary {
  int room_id = -1;
  uint8_t main_blockset = 0;
  uint8_t room_blockset = 0;
  uint8_t effective_blockset = 0;
  uint8_t spriteset = 0;
  uint8_t palette = 0;
  std::vector<std::string> active_kit_ids;
  std::array<RoomGraphicsSlotInfo, 16> slots{};
};

/**
 * @brief Read-only associative index uniting wall-kit profiles, compiled WKPM
 *        metadata, alternate style configs, and vanilla blockset usage.
 */
class GraphicsKitIndex {
 public:
  struct Sources {
    const ProjectWallKitResolver* wall_kits = nullptr;
    const DungeonWallKitMetadata* wkpm = nullptr;
    const abyss_gbc::StyleConfig* alternate_styles = nullptr;
    const abyss_gbc::Coverage* alternate_coverage = nullptr;
    const DungeonStyleManifest* style_manifest = nullptr;
    const Rom* rom = nullptr;
    const GameData* game_data = nullptr;
  };

  static GraphicsKitIndex Build(const Sources& sources);

  const std::vector<GraphicsKitRecord>& ListKits() const { return kits_; }
  const GraphicsKitRecord* FindKit(std::string_view id) const;
  std::vector<const GraphicsKitRecord*> KitsForRoom(int room_id) const;
  std::vector<int> RoomsUsingSheet(uint8_t sheet_id) const;
  RoomGraphicsSummary SummarizeRoom(const Room& room) const;

 private:
  void RebuildLookups();

  std::vector<GraphicsKitRecord> kits_;
  std::map<std::string, size_t, std::less<>> id_to_index_;
  std::map<int, std::vector<size_t>> room_to_kits_;
  std::map<uint8_t, std::vector<int>> sheet_to_rooms_;
};

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_GRAPHICS_KIT_INDEX_H_
