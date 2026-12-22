#include "app/editor/editor_manager_history.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/editor_manager.h"
#include "app/editor/editor_manager_bring_in_models.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {

RoomModel ModelOf(const DungeonBringIn& changes, DungeonEditorV2* editor) {
  return RoomModel(const_cast<DungeonBringIn&>(changes), editor, {}, {});
}

MapModel ModelOf(const OverworldBringIn& changes, OverworldEditor* editor) {
  return MapModel(const_cast<OverworldBringIn&>(changes), editor, {}, {});
}

// Rows are versions of one item. Each answers through the model that compares
// a single room or map.
template <typename Changes, typename Editor>
class VersionsModel final : public BringInModel {
 public:
  VersionsModel(ItemHistory& history,
                std::shared_ptr<Changes> ItemVersion::* changes, Editor* editor,
                std::function<void()> show,
                std::function<absl::Status()> before)
      : history_(history),
        changes_(changes),
        editor_(editor),
        show_(std::move(show)),
        before_(std::move(before)) {}

  Words words() const override {
    return {.column = tr("Version"),
            .none = history_.Resting() ? tr("No older versions")
                                       : tr("Reading saved copies..."),
            .none_help = "",
            .select = tr("Select a version to compare it."),
            .bring_in = tr("Restore this version"),
            .brought_in = "",
            .versions = true};
  }
  bool has_base() const override { return false; }
  bool can_edit() const override { return editor_ != nullptr; }
  int count() const override {
    return static_cast<int>(history_.versions.size());
  }
  int count(BringInState state) const override {
    int found = 0;
    for (int i = 0; i < count(); ++i)
      found += this->state(i) == state;
    return found;
  }
  int id(int row) const override { return row; }
  bool contains(int id) const override { return id >= 0 && id < count(); }
  std::string name(int id) const override {
    return history_.versions[id].title;
  }
  BringInState state(int id) const override {
    return Model(id).state(history_.id);
  }
  std::string reason(int id) const override {
    return Model(id).reason(history_.id);
  }
  std::vector<Part> parts(int id) const override {
    return Model(id).parts(history_.id);
  }
  std::string change(int id, int part) const override {
    return Model(id).change(history_.id, part);
  }
  void Refresh() override {
    for (int i = 0; i < count(); ++i)
      At(i).Refresh(*editor_);
  }
  void Choose(int id, int part, BringInPartChoice choice) override {
    Model(id).Choose(history_.id, part, choice);
  }
  absl::Status BringIn(int id) override {
    RETURN_IF_ERROR(before_());
    return At(id).BringIn(*editor_, history_.id);
  }
  BringInAllResult BringInAll() override {
    return {.status = absl::UnimplementedError("Pick one version")};
  }
  void Show(int) override { show_(); }

 private:
  Changes& At(int id) const { return *(history_.versions[id].*changes_); }
  auto Model(int id) const { return ModelOf(At(id), editor_); }

  ItemHistory& history_;
  std::shared_ptr<Changes> ItemVersion::* changes_;
  Editor* editor_;
  std::function<void()> show_;
  std::function<absl::Status()> before_;
};

// Reads one copy of the item and lists it unless its content already is.
template <typename Changes, typename Editor>
absl::Status AddVersion(ItemHistory& history,
                        std::shared_ptr<Changes> ItemVersion::* changes,
                        const std::string& title, Editor& editor) {
  ASSIGN_OR_RETURN(
      std::shared_ptr<Changes> found,
      Changes::LoadVersion(history.last_bytes, history.id, editor));
  for (const auto& version : history.versions) {
    if (Changes::SameVersion(*(version.*changes), *found))
      return absl::OkStatus();
  }
  ItemVersion version{.title = title};
  version.*changes = std::move(found);
  history.versions.push_back(std::move(version));
  return absl::OkStatus();
}

}  // namespace

std::shared_ptr<ItemHistory> EditorManager::StartItemHistory(EditorType type,
                                                             int id) const {
  auto history = std::make_shared<ItemHistory>();
  history->type = type;
  history->id = id;
  history->name = BringInItemName(type, id);
  const std::string file = GetCurrentRom()->filename();
  history->copies.push_back({file, tr("Saved now")});
  for (const auto& point : rom_file_manager_.ListRestorePoints(file)) {
    history->copies.push_back(
        {point.path,
         absl::StrCat(RestorePointTime(point), "  ", RestorePointName(point))});
  }
  history->LookFurtherBack();
  return history;
}

void EditorManager::ReadItemHistory(ItemHistory& history) {
  history.reading = false;
  if (history.Resting())
    return;
  const auto& copy = history.copies[history.next++];
  Rom rom;
  if (!rom.LoadFromFile(copy.path).ok()) {
    ++history.unreadable;
    return;
  }
  if (rom.vector() == history.last_bytes)
    return;
  history.last_bytes = rom.vector();
  auto* editors = GetCurrentEditorSet();
  absl::Status status = absl::FailedPreconditionError("The editor is closed");
  if (history.type == EditorType::kDungeon) {
    if (auto* editor = DungeonEditorOf(editors))
      status = AddVersion(history, &ItemVersion::room, copy.title, *editor);
  } else if (auto* editor = OverworldEditorOf(editors)) {
    status = AddVersion(history, &ItemVersion::map, copy.title, *editor);
  }
  if (!status.ok())
    ++history.unreadable;
}

void EditorManager::DrawItemHistory(ItemHistory& history, bool same_session) {
  const auto show = [this, type = history.type, id = history.id]() {
    ShowBringInItem(type, id);
  };
  const auto before = [this, &history]() {
    return rom_file_manager_.CreateRestorePoint(
        GetCurrentRom(),
        absl::StrFormat("%s %s", tr("Before restoring"), history.name));
  };

  ImGui::AlignTextToFramePadding();
  if (!history.Resting()) {
    ImGui::TextDisabled("%s %d / %d", tr("Reading saved copies..."),
                        static_cast<int>(history.next),
                        static_cast<int>(history.copies.size()));
  } else {
    ImGui::TextDisabled("%s: %d / %d", tr("Saved copies read"),
                        static_cast<int>(history.next),
                        static_cast<int>(history.copies.size()));
    if (history.next < history.copies.size()) {
      ImGui::SameLine();
      if (ImGui::Button(tr("Look further back")))
        history.LookFurtherBack();
    }
  }
  if (history.unreadable > 0) {
    ImGui::SameLine();
    ImGui::TextDisabled("(%d %s)", history.unreadable, tr("not readable"));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s",
                        tr("Built cartridges and copies in an older layout "
                           "hold no version that can be put back."));
    }
  }

  auto* editors = same_session ? GetCurrentEditorSet() : nullptr;
  if (history.type == EditorType::kDungeon) {
    auto* editor = DungeonEditorOf(editors);
    VersionsModel<DungeonBringIn, DungeonEditorV2> model(
        history, &ItemVersion::room, editor, show, before);
    history.view.Draw(model);
    if (const int row = history.view.selected();
        editor && row != history.shown) {
      history.shown = row;
      if (row < 0) {
        editor->SetRoomReview({}, {});
      } else {
        // The canvas shares ownership, so it can never outlive what it shows.
        editor->SetRoomReview(
            [room = history.versions[row].room](
                int room_id) -> const DungeonRoomDocument* {
              const auto* found = room->Find(room_id);
              return found && found->theirs ? &*found->theirs : nullptr;
            },
            history.versions[row].title);
      }
    }
  } else {
    auto* editor = OverworldEditorOf(editors);
    VersionsModel<OverworldBringIn, OverworldEditor> model(
        history, &ItemVersion::map, editor, show, before);
    history.view.Draw(model);
    if (const int row = history.view.selected(); editor) {
      if (row != history.shown) {
        history.shown = row;
        if (row < 0)
          editor->SetMapReview({});
        else
          editor->SetMapReview([map = history.versions[row].map](int map_id) {
            return map->Find(map_id);
          });
      }
      editor->ReviewMap(row < 0 ? -1 : history.id);
    }
  }
}

std::vector<RomFileManager::BackupEntry> EditorManager::GetRestorePoints()
    const {
  const auto* rom = GetCurrentRom();
  return rom ? rom_file_manager_.ListRestorePoints(rom->filename())
             : std::vector<RomFileManager::BackupEntry>{};
}

absl::Status EditorManager::SaveRestorePoint(const std::string& name) {
  if (name.empty())
    return absl::InvalidArgumentError("A restore point needs a name");
  return rom_file_manager_.CreateBackup(GetCurrentRom(), name, /*keep=*/true);
}

}  // namespace yaze::editor
