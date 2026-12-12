#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROJECT_WALL_KIT_CONTROLS_H
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROJECT_WALL_KIT_CONTROLS_H

#include <cstdint>
#include <filesystem>
#include <optional>
#include <unordered_map>

#include "absl/status/status.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}  // namespace project
namespace zelda3 {
class Room;
}  // namespace zelda3

namespace editor {
class DungeonAbyssGbcController;

// Applies project-source wall-kit profiles (wall_profiles.json + kits/*.kit.json)
// as a read-only fallback on rooms when the loaded ROM does not have compiled
// WKPM metadata. Compiled ROM profiles always take precedence automatically.
class DungeonProjectWallKitController {
 public:
  void SetProject(const project::YazeProject* project,
                  DungeonAbyssGbcController* worlds = nullptr);

  bool available();
  bool enabled() const { return enabled_; }
  void set_enabled(bool enabled);
  const std::optional<zelda3::ProjectWallKitResolver>& resolver() {
    EnsureLoaded();
    return resolver_;
  }
  const std::optional<zelda3::ProjectWallKitResolver>& resolver() const {
    return resolver_;
  }

  void Reload();
  void ApplyToRoom(zelda3::Room& room);
  void DrawRoomControls(zelda3::Room& room);
  void SetLivePaletteOverride(
      int room_id, std::optional<std::vector<uint16_t>> expanded_palette_words);
  void ClearAllLivePaletteOverrides();

 private:
  struct Applied {
    uint64_t generation = 0;
    bool abyss = false;
    const Rom* rom = nullptr;
    absl::Status status;
    std::optional<zelda3::WallKitRoomProfile> profile;
  };

  void EnsureLoaded();

  const project::YazeProject* project_ = nullptr;
  DungeonAbyssGbcController* worlds_ = nullptr;
  std::filesystem::path code_folder_;
  bool loaded_ = false;
  absl::Status load_status_;
  std::optional<zelda3::ProjectWallKitResolver> resolver_;
  std::optional<zelda3::ProjectWallKitResolver> abyss_resolver_;
  absl::Status abyss_status_;
  bool enabled_ = true;
  uint64_t generation_ = 1;
  std::unordered_map<int, Applied> applied_;
  std::unordered_map<int, std::vector<uint16_t>> live_palette_overrides_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROJECT_WALL_KIT_CONTROLS_H
