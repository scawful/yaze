#ifndef YAZE_APP_EDITOR_REGISTRY_UNDO_MANAGER_H_
#define YAZE_APP_EDITOR_REGISTRY_UNDO_MANAGER_H_

#include <cstddef>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/registry/undo_action.h"

namespace yaze {
namespace editor {

/**
 * @class UndoManager
 * @brief Manages undo/redo stacks for a single editor
 *
 * Each editor gets its own UndoManager (via EditorDependencies).
 * Supports bounded stacks, action merging, and description queries
 * for status bar / toast feedback.
 */
class UndoManager {
 public:
  UndoManager() = default;
  ~UndoManager() = default;

  // Non-copyable, movable
  UndoManager(const UndoManager&) = delete;
  UndoManager& operator=(const UndoManager&) = delete;
  UndoManager(UndoManager&&) = default;
  UndoManager& operator=(UndoManager&&) = default;

  /// Push a new action. Clears the redo stack.
  /// If the action can merge with the top of the undo stack, merges instead.
  void Push(std::unique_ptr<UndoAction> action);

  /// Undo the top action. Returns error if stack is empty.
  absl::Status Undo();

  /// Redo the top action. Returns error if stack is empty.
  absl::Status Redo();

  /// Everything pushed until EndGroup() becomes one step. The stacks stay
  /// untouched while a group is open, so Undo and Redo are refused.
  void BeginGroup();
  /// Pushes the group as one step. An empty group pushes nothing.
  void EndGroup(std::string description);
  /// Undoes what the group did and drops it. Redo history is kept.
  absl::Status CancelGroup();

  /// Undoes and forgets the newest steps until `size` are left, for work that
  /// turned out not to fit together.
  absl::Status DropBackTo(size_t size);

  bool CanUndo() const { return !group_ && !undo_stack_.empty(); }
  bool CanRedo() const { return !group_ && !redo_stack_.empty(); }

  /// Description of the action that would be undone (for UI)
  std::string GetUndoDescription() const;

  /// Description of the action that would be redone (for UI)
  std::string GetRedoDescription() const;

  void SetMaxStackSize(size_t max) { max_stack_size_ = max; }
  size_t GetMaxStackSize() const { return max_stack_size_; }

  size_t UndoStackSize() const { return undo_stack_.size(); }
  size_t RedoStackSize() const { return redo_stack_.size(); }

  void Clear();

 private:
  void EnforceStackLimit();

  std::deque<std::unique_ptr<UndoAction>> undo_stack_;
  std::deque<std::unique_ptr<UndoAction>> redo_stack_;
  std::optional<std::vector<std::unique_ptr<UndoAction>>> group_;
  size_t max_stack_size_ = 50;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_REGISTRY_UNDO_MANAGER_H_
