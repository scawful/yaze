#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_ABYSS_GBC_CONTROLS_H
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_ABYSS_GBC_CONTROLS_H

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"
#include "hacks/oracle/abyss_gbc_style.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}  // namespace project
namespace zelda3 {
class Room;
}  // namespace zelda3

namespace editor {

// Oracle of Secrets "Eon Abyss" GBC styles in the Dungeon editor.
//
// Reads <code_folder>/Dungeons/Data/abyss_gbc/{styles,coverage}.json from the
// active project. It can:
//   1. switch the room canvas between the Kalyxo (SNES) look and the Eon Abyss
//      GBC look, by substituting the room style's generated sheets and palette
//      in memory (room data, header and ROM stay unchanged);
//   2. show and change which style a room uses, by editing styles.json.
// Regenerating the ROM-side data stays a manual step (kRegenerateCommand),
// because it needs the built ROM and Oracle's donor art.
class DungeonAbyssGbcController {
 public:
  void SetProject(const project::YazeProject* project);

  // false when the project has no Abyss GBC data; the UI then stays hidden.
  bool available();

  bool UsesAbyssWorld(int room_id);
  void SetWorldOverride(std::optional<bool> abyss);

  const std::optional<zelda3::abyss_gbc::StyleConfig>& config() {
    EnsureLoaded();
    return config_;
  }
  const std::optional<zelda3::abyss_gbc::Coverage>& coverage() {
    EnsureLoaded();
    return coverage_;
  }
  absl::Status ApplyNamedStylePreview(zelda3::Room& room,
                                      std::string_view style_name);

  // Call before compositing `room`: applies or removes the GBC substitution
  // when the wanted state differs from what this controller last applied.
  void ApplyToRoom(zelda3::Room& room);

  // The "Eon Abyss GBC" section of the room header.
  void DrawRoomControls(zelda3::Room& room, bool read_only);

 private:
  struct Applied {
    uint64_t generation = 0;
    const Rom* rom = nullptr;
    std::shared_ptr<const zelda3::abyss_gbc::StyleView> view;
  };

  void EnsureLoaded();
  void Reload();
  // nullptr when the style's sheets cannot be built; the error is kept.
  std::shared_ptr<const zelda3::abyss_gbc::StyleView> ViewForStyle(
      const std::string& name);
  std::string GeneratedStyleForRoom(int room_id) const;

  const project::YazeProject* project_ = nullptr;
  std::filesystem::path data_dir_;
  bool loaded_ = false;
  absl::Status load_status_;
  std::optional<zelda3::abyss_gbc::StyleConfig> config_;
  std::optional<zelda3::abyss_gbc::Coverage> coverage_;
  std::map<std::string, std::shared_ptr<const zelda3::abyss_gbc::StyleView>>
      views_;
  std::map<std::string, absl::Status> view_errors_;

  // In Auto, only rooms assigned an Abyss style use the alternate world.
  // An explicit world selection applies even to rooms without a style.
  std::optional<bool> abyss_override_;
  uint64_t generation_ = 1;
  std::unordered_map<int, Applied> applied_;

  // Room header edit state.
  int edit_room_ = -1;
  int edit_style_index_ = 0;  // 0 = none (Kalyxo); n = config_->styles()[n-1].
  bool edit_voter_ = false;
  std::string message_;
  bool message_ok_ = true;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_ABYSS_GBC_CONTROLS_H
