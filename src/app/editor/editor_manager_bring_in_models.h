#ifndef YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_MODELS_H_
#define YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_MODELS_H_

#include <array>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "app/editor/core/bring_in_view.h"
#include "app/editor/dungeon/dungeon_bring_in.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/overworld/overworld_bring_in.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/session_types.h"
#include "util/i18n/tr.h"
#include "util/macro.h"

namespace yaze::editor {

inline DungeonEditorV2* DungeonEditorOf(EditorSet* editors) {
  return editors ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                 : nullptr;
}

inline OverworldEditor* OverworldEditorOf(EditorSet* editors) {
  return editors ? static_cast<OverworldEditor*>(
                       editors->GetExistingEditor(EditorType::kOverworld))
                 : nullptr;
}

// Rooms and maps answer the page's questions the same way; only the names of
// their parts and how one is shown differ.
template <typename Changes, typename Editor, typename PartId, size_t kParts>
class BringInAdapter : public BringInModel {
 public:
  BringInAdapter(Changes& changes, Editor* editor,
                 std::function<std::string(int)> name,
                 std::function<void(int)> show,
                 std::function<absl::Status()> before = {})
      : changes_(changes),
        editor_(editor),
        name_(std::move(name)),
        show_(std::move(show)),
        before_(std::move(before)) {}

  bool has_base() const override { return changes_.has_base(); }
  bool can_edit() const override { return editor_ != nullptr; }
  int count(BringInState state) const override { return changes_.Count(state); }
  bool contains(int id) const override { return changes_.Find(id); }
  std::string name(int id) const override { return name_(id); }
  BringInState state(int id) const override {
    return changes_.Find(id)->state();
  }
  std::string reason(int id) const override {
    return changes_.Find(id)->reason;
  }
  void Refresh() override { changes_.Refresh(*editor_); }
  void Choose(int id, int part, BringInPartChoice choice) override {
    changes_.Choose(id, static_cast<PartId>(part), choice);
  }
  absl::Status BringIn(int id) override {
    if (before_)
      RETURN_IF_ERROR(before_());
    return changes_.BringIn(*editor_, id);
  }
  BringInAllResult BringInAll() override {
    if (before_) {
      if (auto status = before_(); !status.ok())
        return {.status = std::move(status)};
    }
    return changes_.BringInAll(*editor_);
  }
  void Show(int id) override {
    if (changes_.Find(id)->mine)
      show_(id);
  }

 protected:
  static std::vector<BringInModel::Part> Changed(
      const std::array<BringInPartState, kParts>& states,
      const std::array<BringInPartChoice, kParts>& choices,
      const std::array<bool, kParts>& blocked, const char* (*name)(PartId)) {
    std::vector<BringInModel::Part> parts;
    for (size_t i = 0; i < kParts; ++i) {
      if (states[i] == BringInPartState::kSame ||
          states[i] == BringInPartState::kMine)
        continue;
      parts.push_back({.index = static_cast<int>(i),
                       .name = name(static_cast<PartId>(i)),
                       .state = states[i],
                       .choice = choices[i],
                       .blocked = blocked[i]});
    }
    return parts;
  }

  Changes& changes_;

 private:
  Editor* editor_;
  std::function<std::string(int)> name_;
  std::function<void(int)> show_;
  std::function<absl::Status()> before_;  // Runs before an edit, or stops it.
};

class RoomModel final
    : public BringInAdapter<DungeonBringIn, DungeonEditorV2, DungeonRoomPart,
                            kDungeonRoomPartCount> {
 public:
  using BringInAdapter::BringInAdapter;
  using BringInAdapter::count;

  Words words() const override {
    return {tr("Room"),
            tr("No room changes"),
            tr("That copy changed no rooms. Pit damage and dungeon entrances "
               "aren't compared."),
            tr("Select a room to compare it."),
            tr("Bring in this room"),
            tr("Rooms brought in")};
  }
  int count() const override {
    return static_cast<int>(changes_.rooms().size());
  }
  int id(int row) const override { return changes_.rooms()[row].room_id; }
  std::vector<BringInModel::Part> parts(int id) const override {
    const auto& room = *changes_.Find(id);
    if (!room.theirs || !room.mine)
      return {};
    return Changed(room.status.parts, room.choices, room.blocked,
                   DungeonRoomPartName);
  }
  std::string change(int id, int part) const override {
    const auto& room = *changes_.Find(id);
    return DescribeDungeonRoomPartChange(static_cast<DungeonRoomPart>(part),
                                         *room.mine, *room.theirs);
  }
};

class MapModel final
    : public BringInAdapter<OverworldBringIn, OverworldEditor, OverworldMapPart,
                            kOverworldMapPartCount> {
 public:
  using BringInAdapter::BringInAdapter;
  using BringInAdapter::count;

  Words words() const override {
    return {tr("Map"),
            tr("No map changes"),
            tr("That copy changed no maps. Graphics, palettes and event "
               "overlays aren't compared."),
            tr("Select a map to compare it."),
            tr("Bring in this map"),
            tr("Maps brought in")};
  }
  int count() const override {
    return static_cast<int>(changes_.maps().size());
  }
  int id(int row) const override { return changes_.maps()[row].map_id; }
  std::vector<BringInModel::Part> parts(int id) const override {
    const auto& map = *changes_.Find(id);
    if (!map.reason.empty())
      return {};
    return Changed(map.parts, map.choices, {}, OverworldMapPartName);
  }
  std::string change(int id, int part) const override {
    const auto& map = *changes_.Find(id);
    return DescribeOverworldMapPartChange(static_cast<OverworldMapPart>(part),
                                          *map.mine, *map.theirs);
  }
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_MODELS_H_
