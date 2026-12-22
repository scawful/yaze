#include "app/editor/registry/undo_manager.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"

namespace yaze {
namespace editor {

namespace {

// Several actions as one step: undone last to first, redone first to last.
class UndoGroupAction final : public UndoAction {
 public:
  UndoGroupAction(std::vector<std::unique_ptr<UndoAction>> actions,
                  std::string description)
      : actions_(std::move(actions)), description_(std::move(description)) {}

  absl::Status Undo() override {
    for (size_t i = actions_.size(); i > 0; --i) {
      const auto status = actions_[i - 1]->Undo();
      if (status.ok())
        continue;
      for (size_t done = i; done < actions_.size(); ++done)
        actions_[done]->Redo().IgnoreError();
      return status;
    }
    return absl::OkStatus();
  }

  absl::Status Redo() override {
    for (size_t i = 0; i < actions_.size(); ++i) {
      const auto status = actions_[i]->Redo();
      if (status.ok())
        continue;
      for (size_t done = i; done > 0; --done)
        actions_[done - 1]->Undo().IgnoreError();
      return status;
    }
    return absl::OkStatus();
  }

  std::string Description() const override { return description_; }

  size_t MemoryUsage() const override {
    size_t total = sizeof(*this) + description_.capacity();
    for (const auto& action : actions_)
      total += action->MemoryUsage();
    return total;
  }

 private:
  std::vector<std::unique_ptr<UndoAction>> actions_;
  std::string description_;
};

}  // namespace

void UndoManager::BeginGroup() {
  if (!group_)
    group_.emplace();
}

void UndoManager::EndGroup(std::string description) {
  if (!group_)
    return;
  auto actions = std::move(*group_);
  group_.reset();
  if (!actions.empty())
    Push(std::make_unique<UndoGroupAction>(std::move(actions),
                                           std::move(description)));
}

absl::Status UndoManager::CancelGroup() {
  if (!group_)
    return absl::OkStatus();
  auto actions = std::move(*group_);
  group_.reset();
  absl::Status result;
  while (!actions.empty()) {
    result.Update(actions.back()->Undo());
    actions.pop_back();
  }
  return result;
}

void UndoManager::Push(std::unique_ptr<UndoAction> action) {
  if (group_) {
    group_->push_back(std::move(action));
    return;
  }
  // Clear redo stack on new action
  redo_stack_.clear();

  // Try to merge with the top of the undo stack
  if (!undo_stack_.empty() && action->CanMergeWith(*undo_stack_.back())) {
    action->MergeWith(*undo_stack_.back());
    undo_stack_.pop_back();
  }

  undo_stack_.push_back(std::move(action));
  EnforceStackLimit();
}

absl::Status UndoManager::Undo() {
  if (group_) {
    return absl::FailedPreconditionError("An edit is still being applied");
  }
  if (undo_stack_.empty()) {
    return absl::FailedPreconditionError("Nothing to undo");
  }

  auto& action = undo_stack_.back();
  auto status = action->Undo();
  if (!status.ok()) {
    return status;
  }

  redo_stack_.push_back(std::move(action));
  undo_stack_.pop_back();
  return absl::OkStatus();
}

absl::Status UndoManager::DropBackTo(size_t size) {
  if (group_)
    return absl::FailedPreconditionError("An edit is still being applied");
  while (undo_stack_.size() > size) {
    if (const auto status = undo_stack_.back()->Undo(); !status.ok())
      return status;
    undo_stack_.pop_back();
  }
  return absl::OkStatus();
}

absl::Status UndoManager::Redo() {
  if (group_) {
    return absl::FailedPreconditionError("An edit is still being applied");
  }
  if (redo_stack_.empty()) {
    return absl::FailedPreconditionError("Nothing to redo");
  }

  auto& action = redo_stack_.back();
  auto status = action->Redo();
  if (!status.ok()) {
    return status;
  }

  undo_stack_.push_back(std::move(action));
  redo_stack_.pop_back();
  return absl::OkStatus();
}

std::string UndoManager::GetUndoDescription() const {
  if (undo_stack_.empty())
    return "";
  return undo_stack_.back()->Description();
}

std::string UndoManager::GetRedoDescription() const {
  if (redo_stack_.empty())
    return "";
  return redo_stack_.back()->Description();
}

void UndoManager::Clear() {
  group_.reset();
  undo_stack_.clear();
  redo_stack_.clear();
}

void UndoManager::EnforceStackLimit() {
  while (undo_stack_.size() > max_stack_size_) {
    undo_stack_.pop_front();
  }
}

}  // namespace editor
}  // namespace yaze
