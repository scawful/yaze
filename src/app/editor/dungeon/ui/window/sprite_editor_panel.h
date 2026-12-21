#ifndef YAZE_APP_EDITOR_DUNGEON_PANELS_SPRITE_EDITOR_PANEL_H_
#define YAZE_APP_EDITOR_DUNGEON_PANELS_SPRITE_EDITOR_PANEL_H_

#include <array>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "absl/status/statusor.h"
#include "app/editor/dungeon/castle_guard_preview.h"
#include "app/editor/dungeon/ui/workbench/dungeon_browser.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/platform/sdl_compat.h"
#include "zelda3/sprite/sprite_directory.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_export.h"

namespace yaze {
namespace zelda3 {
struct GameData;
class Room;
class Sprite;
}  // namespace zelda3
namespace editor {

class DungeonCanvasViewer;
class DungeonRoomStore;

// Roster evaluation for the dungeon sprite picker. Pure and independent of
// ImGui so the replacement rules can be tested directly.
namespace sprite_roster {

// One artwork overwrite reported by the project's sprite-sheet checker.
struct ArtConflict {
  int writer = 0;
  int reader = 0;
  int slot = 0;
  std::string writer_name;
  std::string reader_name;
  std::string tiles;
};

using CheckResult = absl::StatusOr<std::vector<ArtConflict>>;
// Evaluates the set of distinct ordinary actors that would load in a room.
using Checker = std::function<CheckResult(const std::set<int>& actors)>;

enum class Fit { kCompatible, kIncompatible, kUnknown };

struct FitResult {
  Fit fit = Fit::kUnknown;
  // Conflicts that involve the candidate. Empty unless kIncompatible.
  std::vector<ArtConflict> candidate_conflicts;
  // Every conflict left in the prospective roster, including ones that do not
  // involve the candidate (for example an existing overlap elsewhere).
  std::vector<ArtConflict> room_conflicts;
  std::string reason;
};

// Room roster in sprite-list order. Overlords and other entries that do not
// load actor artwork are -1.
constexpr int kNoActor = -1;

// Roster after removing exactly the outgoing occurrence (when given) and
// adding the candidate. Duplicates of the outgoing id elsewhere are kept.
std::vector<int> ProspectiveRoster(const std::vector<int>& roster,
                                   std::optional<size_t> outgoing_index,
                                   int candidate);

// Distinct actors of a roster, as the checker sees them.
std::set<int> ActorSet(const std::vector<int>& roster);

// Stable text key for an actor set (used to batch checker requests).
std::string ActorSetKey(const std::set<int>& actors);

// Evaluates the prospective roster. A candidate is incompatible when any
// conflict names it as writer or reader. A checker error is Unknown, never
// Compatible.
FitResult EvaluateFit(const std::vector<int>& roster,
                      std::optional<size_t> outgoing_index, int candidate,
                      const Checker& checker);

// Parameters kept when one placed sprite is replaced by another id.
struct ReplacementParams {
  int x = 0;
  int y = 0;
  int layer = 0;
  int subtype = 0;
  int key_drop = 0;
  // True when the old subtype could not be kept. The panel refuses such a
  // replacement instead of dropping the value silently.
  bool subtype_lost = false;
};

// Position, layer and key drop always carry over. The subtype carries over
// between ordinary sprites; it resets when the old placement was an overlord
// or when keeping it would turn the new sprite into one.
ReplacementParams CarryReplacementParams(int old_x, int old_y, int old_layer,
                                         int old_subtype, int old_key_drop,
                                         bool old_is_overlord, int new_id);

// A replacement or deletion that changes a Castle guard's job, or a surviving
// guard's job or starting facing, is held until the user confirms it. The
// basis roster is what the proposal was computed from; if the room differs
// when the user confirms, the proposal is stale and is dropped.
struct GuardConfirmation {
  std::vector<std::string> lines;  // one per changed guard
  std::vector<castle_guard::Actor> basis;
  size_t index = 0;
  int new_id = -1;  // -1 = deletion
  int room = -1;
};

// next == nullptr means deleting `index`. Empty optional: no consequence.
std::optional<GuardConfirmation> GuardConfirmationFor(
    int room, std::span<const castle_guard::Actor> roster, size_t index,
    const castle_guard::Actor* next);

bool GuardConfirmationStale(const GuardConfirmation& pending, int room,
                            std::span<const castle_guard::Actor> current);

}  // namespace sprite_roster

/**
 * @class SpriteEditorPanel
 * @brief WindowContent for placing and managing dungeon sprites
 *
 * Panel layout, filtering, and placement behavior live in the matching .cc file.
 * Room edits continue through DungeonCanvasViewer's interaction handlers.
 */
class SpriteEditorPanel : public WindowContent {
 public:
  enum SpriteLibraryCategory : int {
    kCategoryAll = 0,
    kCategoryUsedHere = 1,
    kCategoryProjectCustom = 2,
    kCategoryPlaceable = 3,
  };

  struct SpriteCatalogEntryInfo {
    int id = 0;
    std::string display_name;
    std::string vanilla_name;
    std::string group;
    bool is_custom = false;
    bool is_new_slot = false;
    bool has_preview_override = false;
    int placed_count = 0;
    int variant_count = 0;
  };

  SpriteEditorPanel(int* current_room_id, DungeonRoomStore* rooms,
                    DungeonCanvasViewer* canvas_viewer = nullptr);

  ~SpriteEditorPanel() override;

  std::string GetId() const override;
  std::string GetDisplayName() const override;
  std::string GetIcon() const override;
  std::string GetEditorCategory() const override;
  int GetPriority() const override;
  std::string GetWorkflowGroup() const override;

  void Draw(bool* p_open) override;
  void DrawInWorkbench();

  void SetCanvasViewer(DungeonCanvasViewer* viewer);
  void SetSpritePlacedCallback(
      std::function<void(const zelda3::Sprite&)> callback);
  void SetOpenSelectionInspectorCallback(std::function<void()> callback);
  // Indices into the current room's sprite list whose artwork conflicts with
  // another actor in the same room, per the last finished project check.
  // Empty while the check is pending or unavailable. For canvas markers.
  std::vector<size_t> IncompatiblePlacedSprites() const;
  // Placement index -> plain-language explanation for those sprites.
  std::unordered_map<size_t, std::string> PlacedConflictNotes() const;

  // Project-aware sprite metadata, editing, and placement helpers.
  SpriteCatalogEntryInfo ResolveSpriteInfo(
      int sprite_id, const zelda3::Room* room = nullptr) const;
  bool StartPlacingSprite(uint8_t sprite_id);
  bool SelectRoomSpriteForEditing(size_t sprite_index,
                                  bool open_inspector = false);
  bool ReplaceSelectedSpriteType(uint8_t new_sprite_id);

  void SetSearchFilterForTesting(const char* text) {
    snprintf(search_filter_, sizeof(search_filter_), "%s", text ? text : "");
    snprintf(browser_state_.search, sizeof(browser_state_.search), "%s",
             text ? text : "");
  }
  void SetCategoryFilterForTesting(int category) {
    browser_state_.category = category;
  }

 private:
  void DrawContent(bool show_room_sprites);
  void DrawPlacementControls();
  void DrawArtworkCheck(const zelda3::Room& room);
  struct ArtworkCheck;
  std::unique_ptr<ArtworkCheck> artwork_check_;
  void DrawSpriteLibrary(bool split_for_room_list, ImGuiChildFlags child_flags,
                         bool show_click_instruction);
  void DrawSpriteSelector(bool show_room_sprites);
  void DrawRoomSprites();

  // Batched fit evaluation for every candidate sprite against the current
  // room roster (and the selected placement, when replacing).
  struct FitState;
  std::unique_ptr<FitState> fit_state_;
  void UpdateFit(const zelda3::Room& room, std::optional<size_t> outgoing);
  const sprite_roster::FitResult& FitFor(int sprite_id,
                                         bool replacing = false) const;
  std::optional<size_t> SelectedPlacedSprite() const;
  // Returns false without writing when a Castle job change is held for
  // confirmation (guard_confirm_) or the carry would lose a subtype.
  bool ReplacePlacedSprite(size_t index, int new_id, bool confirmed = false);
  // Selects the sprite and deletes via HandleDeleteSelected. The coordinator's
  // shared guard preflight holds a job-changing delete, confirmed on canvas.
  void RequestDeletePlacedSprite(size_t index);
  void DrawGuardConfirmation();
  std::vector<castle_guard::Actor> RosterActors() const;
  struct GuardHold;
  std::unique_ptr<GuardHold> guard_confirm_;
  bool replace_armed_ = false;
  std::string replace_error_;  // last refused replacement, shown in the picker

  void EnsureProjectDirectoryLoaded() const;
  std::string SpriteName(int sprite_id) const;
  bool MatchesFilter(int sprite_id) const;
  bool MatchesQuery(std::string_view query,
                    const SpriteCatalogEntryInfo& info) const;

  struct CachedSpritePreview {
    std::vector<uint8_t> pixels;
    SDL_Rect bounds{0, 0, 0, 0};
    uint64_t sheet_revision = 0;
    std::optional<uint16_t> sheet;
    std::string resource_name;
    std::string source_label;
    std::string warning;
    zelda3::SpritePreviewStatus status = zelda3::SpritePreviewStatus::kEmpty;
    bool is_project_override = false;
    bool is_custom = false;

    bool HasStaticPreviewSurface() const {
      return sheet.has_value() || !resource_name.empty() || is_project_override;
    }

    bool Draw(ImDrawList* draw_list, ImVec2 min, ImVec2 max,
              const std::array<SDL_Color, 256>& colors) const;
    void DrawSheetTooltip(const std::string& name, int id,
                          const std::array<SDL_Color, 256>& colors,
                          const char* instruction = nullptr,
                          const std::string& metadata_line = {}) const;
  };

  const CachedSpritePreview& GetOrCreateSpritePreview(int sprite_id,
                                                      const zelda3::Room& room);

  int* current_room_id_ = nullptr;
  DungeonRoomStore* rooms_ = nullptr;
  DungeonCanvasViewer* canvas_viewer_ = nullptr;

  mutable std::unordered_map<int, CachedSpritePreview> sprite_preview_cache_;
  mutable int cached_room_id_ = -1;
  mutable uint8_t cached_spriteset_ = 0;
  mutable uint64_t cached_graphics_revision_ = 0;
  mutable const zelda3::GameData* cached_game_data_ = nullptr;
  zelda3::SpritePreviewResourceCache sprite_preview_resources_;

  // Cached project sprite directory (loaded once per project/code_root change).
  mutable std::string directory_project_file_;
  mutable std::string directory_code_root_;
  mutable std::vector<zelda3::SpriteDirectoryEntry> project_directory_;
  mutable std::string directory_problem_;

  // Selection state
  workbench::DungeonBrowserState browser_state_;
  int selected_sprite_id_ = 0;
  char search_filter_[64] = {0};
  std::string edit_feedback_error_;

  std::function<void(const zelda3::Sprite&)> sprite_placed_callback_;
  std::function<void()> open_selection_inspector_callback_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_PANELS_SPRITE_EDITOR_PANEL_H_
