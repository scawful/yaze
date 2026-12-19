#ifndef YAZE_APP_GFX_PALETTE_MANAGER_H
#define YAZE_APP_GFX_PALETTE_MANAGER_H

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"

namespace yaze {

// Forward declarations
class Rom;
namespace zelda3 {
struct GameData;
}

namespace gfx {

/**
 * @brief Represents a single color change operation
 */
struct PaletteColorChange {
  std::string group_name;    ///< Palette group name (e.g., "ow_main")
  int palette_index;         ///< Index of palette within group
  int color_index;           ///< Index of color within palette
  SnesColor original_color;  ///< Original color before change
  SnesColor new_color;       ///< New color after change
  uint64_t timestamp_ms;     ///< Timestamp in milliseconds
};

/**
 * @brief Event notification for palette changes
 */
struct PaletteChangeEvent {
  enum class Type {
    kColorChanged,    ///< Single color was modified
    kPaletteReset,    ///< Entire palette was reset
    kGroupSaved,      ///< Palette group was saved to ROM
    kGroupDiscarded,  ///< Palette group changes were discarded
    kAllSaved,        ///< All changes saved to ROM
    kAllDiscarded     ///< All changes discarded
  };

  Type type;
  std::string group_name;
  int palette_index = -1;
  int color_index = -1;
};

/**
 * @brief Centralized palette management system
 *
 * Singleton coordinator for ALL palette editing operations.
 * Provides:
 * - Global dirty tracking across all palette groups
 * - Transaction-based editing with automatic ROM synchronization
 * - Unified undo/redo stack shared across all editors
 * - Batch operations (save all, discard all)
 * - Change notifications via observer pattern
 * - Conflict resolution when multiple editors modify same palette
 *
 * Thread-safety: This class is NOT thread-safe. All operations must
 * be called from the main UI thread.
 */
class PaletteManager {
 public:
  using ChangeCallback = std::function<void(const PaletteChangeEvent&)>;

  /// Get the singleton instance
  static PaletteManager& Get() {
    static PaletteManager instance;
    return instance;
  }

  // Delete copy/move constructors and assignment operators
  PaletteManager(const PaletteManager&) = delete;
  PaletteManager& operator=(const PaletteManager&) = delete;
  PaletteManager(PaletteManager&&) = delete;
  PaletteManager& operator=(PaletteManager&&) = delete;

  // ========== Initialization ==========

  /**
   * @brief Initialize the palette manager with GameData
   * @param game_data Pointer to GameData instance (must outlive PaletteManager)
   */
  void Initialize(zelda3::GameData* game_data);

  /**
   * @brief Legacy initialization with ROM (deprecated, use GameData version)
   * @param rom Pointer to ROM instance (must outlive PaletteManager)
   */
  void Initialize(Rom* rom);

  /**
   * @brief Check if manager is initialized
   */
  bool IsInitialized() const;

  /**
   * @brief Select the palette state for a ROM session without resnapshotting it.
   *
   * Session activation may happen before GameData assets are loaded. Initialize()
   * creates the original-palette snapshot once those assets are available.
   */
  void ActivateSession(zelda3::GameData* game_data);

  // In-memory color changes, independent of sheet pixels and file-save state.
  uint64_t ColorRevision(const zelda3::GameData* game_data) const;

  /**
   * @brief Check whether this exact GameData is the active palette session.
   *
   * Unlike IsManaging(), this may be true before lazy-loaded palette assets
   * have been initialized.
   */
  bool IsSessionActive(const zelda3::GameData* game_data) const;

  /**
   * @brief Check whether the manager is bound to this exact GameData and ROM.
   */
  bool IsManaging(const zelda3::GameData* game_data) const;

  /**
   * @brief Forget all palette tracking for a closing or reloaded ROM session.
   */
  void ReleaseSession(const zelda3::GameData* game_data);

  /**
   * @brief Reset all state for test isolation
   */
  void ResetForTesting();

  // ========== Color Operations ==========

  /**
   * @brief Get a color from a palette
   * @param group_name Palette group name
   * @param palette_index Palette index within group
   * @param color_index Color index within palette
   * @return The color, or default SnesColor if invalid indices
   */
  SnesColor GetColor(const std::string& group_name, int palette_index,
                     int color_index) const;

  /**
   * @brief Set a color in a palette (records change for undo)
   * @param group_name Palette group name
   * @param palette_index Palette index within group
   * @param color_index Color index within palette
   * @param new_color The new color value
   * @return Status of the operation
   */
  absl::Status SetColor(const std::string& group_name, int palette_index,
                        int color_index, const SnesColor& new_color);

  // A command in another editor owns history for these changes. Preflights
  // expected colors and defers notifications until the participant succeeds.
  // On failure restores palette values and tracking; the participant must
  // restore its own state before returning an error. Does not push/clear history.
  absl::Status ApplyExternalChanges(
      const zelda3::GameData* owner,
      const std::vector<PaletteColorChange>& changes,
      const std::function<absl::Status()>& participant);

  /**
   * @brief Reset a single color to its original ROM value
   */
  absl::Status ResetColor(const std::string& group_name, int palette_index,
                          int color_index);

  /**
   * @brief Reset an entire palette to original ROM values
   */
  absl::Status ResetPalette(const std::string& group_name, int palette_index);

  // Live single-color interaction. SetColor still publishes every preview;
  // commit records only its first/final colors. Cancel preserves Undo/Redo.
  // Explicit navigation or another operation commits the interaction. A nonzero
  // caller ID prevents another visible picker from ending this gesture.
  absl::Status BeginColorEdit(const std::string& group_name, int palette_index,
                              int color_index, uint64_t caller_id = 0);
  void CommitColorEdit(uint64_t caller_id = 0);
  void CancelColorEdit(uint64_t caller_id = 0);
  bool HasColorEdit(uint64_t caller_id = 0) const;

  // ========== Dirty Tracking ==========

  /**
   * @brief Check if there are ANY unsaved changes
   */
  bool HasUnsavedChanges() const;

  /**
   * @brief Check a specific ROM session without changing the active binding.
   */
  bool HasUnsavedChanges(const zelda3::GameData* game_data) const;

  /**
   * @brief Get list of modified palette group names
   */
  std::vector<std::string> GetModifiedGroups() const;

  /**
   * @brief Check if a specific palette group has modifications
   */
  bool IsGroupModified(const std::string& group_name) const;

  /**
   * @brief Check if a specific palette is modified
   */
  bool IsPaletteModified(const std::string& group_name,
                         int palette_index) const;

  /**
   * @brief Check if a specific color is modified
   */
  bool IsColorModified(const std::string& group_name, int palette_index,
                       int color_index) const;

  /**
   * @brief Get count of modified colors across all groups
   */
  size_t GetModifiedColorCount() const;

  /**
   * @brief Count modified colors for a specific ROM session.
   */
  size_t GetModifiedColorCount(const zelda3::GameData* game_data) const;

  /**
   * @brief Get exact, coalesced half-open ROM ranges for modified colors.
   * Invalid or unbound addresses return an error, never an empty success.
   */
  absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
  GetModifiedColorWriteRanges() const;

  /**
   * @brief Get modified-color ranges for a session without activating it.
   */
  absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
  GetModifiedColorWriteRanges(const zelda3::GameData* game_data) const;

  /**
   * @brief Get exact, coalesced half-open ROM ranges for one modified group.
   * Resolution errors leave the pending changes intact.
   *
   * The active palette session is used. Callers must verify session ownership
   * before using these ranges to authorize a save.
   */
  absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
  GetModifiedGroupColorWriteRanges(const std::string& group_name) const;

  // ========== Persistence ==========

  /**
   * @brief Save a specific palette group to ROM
   */
  absl::Status SaveGroup(const std::string& group_name);

  /**
   * @brief Save ALL modified palettes to ROM
   */
  absl::Status SaveAllToRom();

  // Checkpoint persistence metadata that SaveGroup/SaveAllToRom clear. This is
  // used by the coordinated ROM-save pipeline so a later serializer,
  // validation gate, backup, or disk failure leaves palette edits retryable.
  absl::Status BeginSaveTransaction();
  void RollbackSaveTransaction();
  void CommitSaveTransaction();

  /**
   * @brief Discard changes for a specific group
   */
  void DiscardGroup(const std::string& group_name);

  /**
   * @brief Discard ALL unsaved changes
   */
  void DiscardAllChanges();

  // ========== Preview Mode ==========

  /**
   * @brief Apply preview changes to other editors without saving to ROM
   * @details This triggers bitmap propagation notification so other editors
   *          can refresh their visuals with the modified palettes.
   *          Use this for "live preview" functionality before committing to ROM.
   * @return Status of the operation
   */
  absl::Status ApplyPreviewChanges();

  // ========== Undo/Redo ==========

  /**
   * @brief Undo the most recent change
   */
  void Undo();

  /**
   * @brief Redo the most recently undone change
   */
  void Redo();

  /**
   * @brief Check if the complete undo entry matches current colors.
   * Conflicting history is retained, but unavailable until values match again.
   */
  bool CanUndo() const;

  /**
   * @brief Check if the complete redo entry matches current colors.
   * Conflicting history is retained, but unavailable until values match again.
   */
  bool CanRedo() const;

  /**
   * @brief Get size of undo stack
   */
  size_t GetUndoStackSize() const;

  /**
   * @brief Get size of redo stack
   */
  size_t GetRedoStackSize() const;

  /**
   * @brief Human-readable description of the next Undo / Redo entry.
   */
  std::string GetUndoDescription() const;
  std::string GetRedoDescription() const;

  /**
   * @brief Clear undo/redo history
   */
  void ClearHistory();

  // ========== Change Notifications ==========

  /**
   * @brief Register a callback for palette change events
   * @return Unique ID for this callback (use to unregister)
   */
  int RegisterChangeListener(ChangeCallback callback);

  /**
   * @brief Unregister a change listener
   */
  void UnregisterChangeListener(int callback_id);

  // ========== Batch Operations ==========

  /**
   * @brief Begin a batch operation (groups multiple changes into one undo step)
   * @note A batch groups history and notifications; it does not roll back
   *       earlier successful SetColor calls if a later call fails.
   * @note Must be paired with EndBatch()
   */
  void BeginBatch();

  /**
   * @brief End a batch operation
   */
  void EndBatch();

  /**
   * @brief Check if currently in a batch operation
   */
  bool InBatch() const;

  // Original value used by ResetColor and the before/after comparison UI.
  SnesColor GetOriginalColor(const std::string& group_name, int palette_index,
                             int color_index) const;

 private:
  PaletteManager() = default;
  ~PaletteManager() = default;

  /// Helper: Get mutable palette group
  PaletteGroup* GetMutableGroup(const std::string& group_name);

  /// Helper: Get const palette group
  const PaletteGroup* GetGroup(const std::string& group_name) const;

  /// Helper: Record one undo step (a gesture or an entire batch).
  void RecordChanges(std::vector<PaletteColorChange> changes);

  // Simulate the complete entry in replay order before changing any color or
  // history. Repeated-slot changes compare against staged intermediate values.
  bool CanReplayHistory(const std::vector<PaletteColorChange>& changes,
                        bool redo) const;

  /// Helper: Record a single-color undo step.
  void RecordChange(const PaletteColorChange& change);

  /// Helper: Notify all listeners of an event
  void NotifyListeners(const PaletteChangeEvent& event);

  /// Helper: Mark a color as modified
  void MarkModified(const std::string& group_name, int palette_index,
                    int color_index);

  /// Helper: Clear modified flags for a group
  void ClearModifiedFlags(const std::string& group_name);

  struct SaveTransactionSnapshot {
    std::unordered_map<std::string, std::vector<SnesPalette>> original_palettes;
    std::unordered_map<std::string, std::unordered_set<int>> modified_palettes;
    std::unordered_map<std::string,
                       std::unordered_map<int, std::unordered_set<int>>>
        modified_colors;
  };

  struct SessionState {
    bool initialized = false;
    uint64_t color_revision = 0;
    std::unordered_map<std::string, std::vector<SnesPalette>> original_palettes;
    std::unordered_map<std::string, std::unordered_set<int>> modified_palettes;
    std::unordered_map<std::string,
                       std::unordered_map<int, std::unordered_set<int>>>
        modified_colors;
    std::optional<SaveTransactionSnapshot> save_transaction_snapshot;
    // Native commits stage bytes; only the outer successful file-save commit
    // may advance palette baselines and clear these groups' dirty tracking.
    std::unordered_map<std::string, std::vector<SnesPalette>>
        staged_native_groups;
    std::deque<std::vector<PaletteColorChange>> undo_stack;
    std::deque<std::vector<PaletteColorChange>> redo_stack;
    std::optional<PaletteColorChange> color_edit;
    uint64_t color_edit_caller = 0;
    int batch_depth = 0;
    std::vector<PaletteColorChange> batch_changes;
  };

  SessionState* CurrentState();
  const SessionState* CurrentState() const;
  const SessionState* FindState(const zelda3::GameData* game_data) const;

  absl::StatusOr<uint32_t> ResolveColorAddress(
      const zelda3::GameData* game_data, const std::string& group_name,
      int palette_index, int color_index) const;

  // ========== Member Variables ==========

  /// GameData instance (not owned) - preferred
  zelda3::GameData* game_data_ = nullptr;

  /// ROM instance (not owned) - legacy, used when game_data_ is null
  Rom* rom_ = nullptr;

  /// Per-GameData state. RomSession owns the keys and releases them on teardown.
  std::unordered_map<const zelda3::GameData*, SessionState> session_states_;

  /// State used only before a GameData session is selected (legacy/tests).
  SessionState unbound_state_;

  static constexpr size_t kMaxUndoHistory = 500;

  /// Change listeners
  std::unordered_map<int, ChangeCallback> change_listeners_;
  int next_callback_id_ = 1;
};

}  // namespace gfx
}  // namespace yaze

#endif  // YAZE_APP_GFX_PALETTE_MANAGER_H
