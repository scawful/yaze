#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_MUTATION_SERVICE_H
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_MUTATION_SERVICE_H

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/editor/overworld/entity/sprite_placement_flag_cache.h"
#include "app/editor/overworld/entity/sprite_placement_picker.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld_door_catalog.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/sprite/sprite_requirements.h"

namespace yaze {

namespace zelda3 {
class Overworld;
class GameEntity;
class OverworldEntrance;
class OverworldExit;
class Sprite;
}  // namespace zelda3

namespace editor {
class UndoManager;

struct TailMapEntityRef {
  int id = 0;
  int x = 0;
  int y = 0;
  // Sprite phase: 0 Beginning, 1 Pendants, 2 Crystals. -1 for other entities.
  int phase = -1;
  bool hole = false;
  // entrance, hole, exit, sprite, or item. Hole-flagged entrances and exits
  // keep their own source while they are listed with the holes.
  const char* source = "";
};

inline const char* TailMapSpritePhaseName(int phase) {
  switch (phase) {
    case 0:
      return "beginning";
    case 1:
      return "pendants";
    case 2:
      return "crystals";
    default:
      return "";
  }
}

struct TailMapEntityCensus {
  int entrances = 0;
  int holes = 0;
  int exits = 0;
  int sprites = 0;
  int items = 0;
  // Overworld sprite phases: 0 Beginning, 1 Pendants, 2 Crystals.
  int sprites_beginning = 0;
  int sprites_pendants = 0;
  int sprites_crystals = 0;
  // True when live holes are flagged entrance and exit rows and the legacy
  // hole table is ignored.
  bool holes_merged = false;
  std::vector<TailMapEntityRef> entrance_list;
  std::vector<TailMapEntityRef> hole_list;
  std::vector<TailMapEntityRef> exit_list;
  std::vector<TailMapEntityRef> sprite_list;
  std::vector<TailMapEntityRef> item_list;
};

// Same wording the overworld entity workbench shows for maps $A0-$BF.
std::string DescribeTailMapEntityLimitation(bool native_special_layout);

TailMapEntityCensus CensusTailMapEntities(const zelda3::Overworld& overworld,
                                          int map_id);

/**
 * @brief Editor-level service responsible for overworld entity mutations.
 *
 * This service coordinates high-level entity changes (insertion, deletion,
 * duplication) that involve both domain mutation and UI-related dispatch.
 */
class EntityMutationService {
 public:
  struct MutationResult {
    absl::Status status;
    zelda3::GameEntity* entity = nullptr;
    std::string error_message;
    std::string warning_code;
    std::string warning_message;

    bool ok() const { return status.ok(); }
    bool has_warning() const { return !warning_message.empty(); }
  };

  explicit EntityMutationService(
      zelda3::Overworld& overworld, UndoManager* history = nullptr,
      std::function<void(zelda3::Sprite*)> notify = {});

  /**
   * @brief Dispatches entity insertion based on type string.
   */
  MutationResult InsertEntity(const std::string& type, ImVec2 pos, int map_id,
                              int game_state, uint8_t item_id = 0);
  MutationResult InsertEntity(const std::string& type,
                              const OverworldContextTarget& target,
                              uint8_t item_id = 0);

  MutationResult InsertSpriteAt(ImVec2 pos, int map, int phase,
                                uint8_t sprite_id, uint8_t x_flags = 0,
                                uint8_t y_flags = 0);

  MutationResult DeleteItem(const zelda3::OverworldItem& item_identity);
  MutationResult DeleteSprite(zelda3::Sprite* sprite, int game_state);
  MutationResult DeleteEntrance(zelda3::OverworldEntrance* entrance);
  MutationResult DeleteExit(zelda3::OverworldExit* exit);

  MutationResult DuplicateItem(const zelda3::OverworldItem& source,
                               int offset_x, int offset_y);

  /**
   * @brief Resolves the best next item to select after a deletion.
   */
  zelda3::OverworldItem* ResolveNextSelection(
      const zelda3::OverworldItem& anchor_identity);

  /**
   * @brief Commit an undoable OverworldDoorCatalog + ROM edit.
   */
  absl::Status CommitDoorCatalogEdit(const zelda3::OverworldDoorCatalog& before,
                                     const zelda3::OverworldDoorCatalog& after,
                                     zelda3::OverworldDoorCatalog* live_catalog,
                                     const std::string& description);

  UndoManager* history() const { return history_; }

  void set_sprite_requirements(
      const zelda3::SpriteRequirementsCatalog* catalog) {
    sprite_requirements_ = catalog;
  }

  // Parent area and its sprite graphics set for `phase`, exactly as
  // EvaluateSpritePlacement resolves them (shared by the canvas flag cache).
  SpriteParentContext ResolveSpriteParent(int map_id, int phase) const;

  // Evaluates `sprite_id` against the roster that would exist on `map_id`
  // for `phase`. When `outgoing` is the exact live sprite being replaced, only
  // that occurrence is removed from the roster (duplicates elsewhere stay) and
  // the candidate substituted; null means an append.
  std::optional<zelda3::SpriteLoadEvaluation> EvaluateSpritePlacement(
      int map_id, int phase, uint8_t sprite_id,
      const zelda3::Sprite* outgoing = nullptr) const;

  std::string FormatSpritePlacementWarning(
      int map_id, int phase, uint8_t sprite_id,
      const zelda3::Sprite* outgoing = nullptr) const;

  // Here / placeable / incompatible / unknown view for the picker, using the
  // same evaluation (real parent map, phase, Oracle overrides) as above.
  SpritePickerModel BuildSpritePickerModel(
      int map_id, int phase, const zelda3::Sprite* outgoing = nullptr) const;

 private:
  const zelda3::SpriteRequirementsCatalog* ResolveSpriteRequirementsCatalog()
      const;

  zelda3::Overworld& overworld_;
  UndoManager* history_ = nullptr;
  std::function<void(zelda3::Sprite*)> sprite_notify_;
  const zelda3::SpriteRequirementsCatalog* sprite_requirements_ = nullptr;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_ENTITY_MUTATION_SERVICE_H
