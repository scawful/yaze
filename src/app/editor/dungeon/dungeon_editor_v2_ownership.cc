#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_ownership.h"
#include "app/editor/dungeon/workspace/room_matrix_content.h"
#include "app/editor/editor_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "core/dungeon_registry_edit.h"
#include "core/project.h"
#include "util/macro.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze::editor {
namespace {

// Undo restores the exact file, and only while nothing else changed it.
class DungeonAssignmentAction final : public UndoAction {
 public:
  using Publish = std::function<absl::Status(const std::string& expected,
                                             const std::string& replacement)>;
  DungeonAssignmentAction(core::DungeonRegistryEdit edit, int room_id,
                          Publish publish)
      : edit_(std::move(edit)),
        room_id_(room_id),
        publish_(std::move(publish)) {}
  absl::Status Undo() override { return publish_(edit_.after, edit_.before); }
  absl::Status Redo() override { return publish_(edit_.before, edit_.after); }
  std::string Description() const override {
    return absl::StrFormat("Change dungeon of room %03X", room_id_);
  }
  size_t MemoryUsage() const override {
    return sizeof(*this) + edit_.before.size() + edit_.after.size();
  }

 private:
  core::DungeonRegistryEdit edit_;
  int room_id_;
  Publish publish_;
};

}  // namespace

absl::StatusOr<std::filesystem::path> DungeonEditorV2::DungeonRegistryPath()
    const {
  auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
  if (!manager ||
      !manager->IsCurrentProjectContextOwnedBySession(dependencies_.session_id))
    return absl::FailedPreconditionError(
        "Activate this dungeon project before changing its dungeons.");
  const auto* project = manager->GetCurrentProject();
  if (!project || !project->project_opened())
    return absl::FailedPreconditionError("Open a project to assign rooms.");
  const auto directory = project->ResolvePlanningDirectory();
  if (directory.empty())
    return absl::NotFoundError("This project has no dungeon list.");
  return directory / "dungeons.json";
}

absl::Status DungeonEditorV2::PublishDungeonList(
    const std::string& expected, const std::string& replacement) {
  ASSIGN_OR_RETURN(const auto path, DungeonRegistryPath());
  RETURN_IF_ERROR(core::PublishDungeonRegistry(path, expected, replacement));
  RefreshDungeonListViews();
  return absl::OkStatus();
}

void DungeonEditorV2::RefreshDungeonListViews() {
  if (auto* manager = static_cast<EditorManager*>(dependencies_.custom_data))
    manager->ReloadProjectRegistryIfChanged();
  InvalidateDungeonRenderContextCensus();
  InvalidateConnectedRoomGraphs();
  room_selector_.InvalidateRoomLabelCache();
  if (room_matrix_panel_)
    room_matrix_panel_->census_overlay().Invalidate();
  if (workbench_matrix_)
    workbench_matrix_->census_overlay().Invalidate();
}

zelda3::RoomLinkFactsLookup DungeonEditorV2::MakeRoomFactsLookup(
    int full_scan_room) {
  // Reads unopened rooms into scratch copies, so a review never adds rooms to
  // the store or marks them loaded. Stair objects need the slower drawn scan;
  // only the room being asked about gets it.
  auto cache =
      std::make_shared<std::map<int, std::optional<zelda3::RoomLinkFacts>>>();
  return [this, cache, full_scan_room](int id) -> const zelda3::RoomLinkFacts* {
    if (!rom_ || !rom_->is_loaded() || id < 0 ||
        id >= static_cast<int>(rooms_.size()))
      return nullptr;
    auto [entry, added] = cache->try_emplace(id);
    if (added) {
      const auto* pits = game_data_ ? &game_data_->pit_damage_table : nullptr;
      const auto collect = [&](const zelda3::Room& room) {
        if (id == full_scan_room) {
          if (auto facts = zelda3::CollectRoomLinkFacts(rom_, room, pits);
              facts.ok()) {
            entry->second = std::move(*facts);
            return;
          }
        }
        entry->second = zelda3::CollectLoadedRoomLinkFacts(room, pits);
      };
      const auto* open = rooms_.GetIfLoaded(id);
      if (open && open->AreObjectsLoaded()) {
        collect(*open);
      } else if (auto room = zelda3::LoadRoomFromRom(rom_, id);
                 room.AreObjectsLoaded()) {
        collect(room);
      }
    }
    return entry->second ? &*entry->second : nullptr;
  };
}

absl::Status DungeonEditorV2::AssignRoomToDungeon(
    int room_id, const std::string& dungeon_id,
    const std::optional<core::NewDungeon>& create) {
  if (!IsValidRoomId(room_id))
    return absl::InvalidArgumentError("Choose a room in the current ROM.");
  if (!pending_room_swaps_.empty())
    return absl::FailedPreconditionError("Save the room swap first.");
  ASSIGN_OR_RETURN(const auto path, DungeonRegistryPath());
  ASSIGN_OR_RETURN(const auto contents, core::ReadDungeonRegistry(path));

  core::DungeonRegistryRoomFacts facts;
  facts.name =
      dungeon_project_labels::GetRoomLabel(dependencies_.project, room_id);
  const auto describe = [&](const zelda3::Room& room) {
    facts.palette = room.palette();
    facts.blockset = room.blockset();
    facts.spriteset = room.spriteset();
    facts.tag1 = static_cast<int>(room.tag1());
    facts.tag2 = static_cast<int>(room.tag2());
  };
  if (const auto* open = rooms_.GetIfLoaded(room_id))
    describe(*open);
  else if (rom_ && rom_->is_loaded())
    describe(zelda3::LoadRoomHeaderFromRom(rom_, room_id));

  ASSIGN_OR_RETURN(
      auto edit, core::PlanDungeonRoomAssignment(contents, room_id, dungeon_id,
                                                 facts, create));
  if (!edit.changed())
    return absl::OkStatus();
  FinalizePendingUndoActions();
  RETURN_IF_ERROR(PublishDungeonList(edit.before, edit.after));

  std::string message =
      edit.to_dungeon.empty()
          ? absl::StrFormat("$%03X belongs to no dungeon", room_id)
          : absl::StrFormat("$%03X is now in %s", room_id, edit.to_dungeon);
  const auto crossing = room_ownership::LinksAcrossDungeons(
      room_id, create ? create->id : dungeon_id, dependencies_.project,
      MakeRoomFactsLookup(room_id), static_cast<int>(rooms_.size()));
  if (!crossing.empty())
    message += ". Still leads to " + room_ownership::JoinLimited(crossing);
  if (const auto arrivals = RoomArrivalSlots(room_id).size();
      arrivals && edit.to_dungeon.empty())
    message += absl::StrFormat(
        ". %zu entrance or spawn records still arrive here", arrivals);

  undo_manager_.Push(std::make_unique<DungeonAssignmentAction>(
      std::move(edit), room_id,
      [this](const std::string& expected, const std::string& replacement) {
        if (!pending_room_swaps_.empty())
          return absl::Status(
              absl::FailedPreconditionError("Save the room swap first."));
        return PublishDungeonList(expected, replacement);
      }));
  if (dependencies_.toast_manager)
    dependencies_.toast_manager->Show(message, ToastType::kSuccess, 6.0f);
  return absl::OkStatus();
}

std::string DungeonEditorV2::DescribeSwapConnections(int first, int second) {
  std::string text;
  const auto lost = room_ownership::DoorsLeftUnmatched(
      first, second, MakeRoomFactsLookup(-1), static_cast<int>(rooms_.size()));
  if (!lost.empty())
    text +=
        "\nDoors left without a match: " + room_ownership::JoinLimited(lost);
  const auto path = DungeonRegistryPath();
  if (!path.ok())
    return text;
  const auto contents = core::ReadDungeonRegistry(*path);
  if (!contents.ok())
    return text;
  for (const int id : {first, second}) {
    const auto features = core::DungeonFeaturesNamingRoom(*contents, id);
    if (!features.empty())
      text += absl::StrFormat("\nThe dungeon list still names $%03X for %s", id,
                              room_ownership::JoinLimited(features));
  }
  return text;
}

void DungeonEditorV2::TrackRoomSwap(int first, int second) {
  // A swap is its own inverse, so undoing the latest one cancels it out.
  const std::pair<int, int> swap = std::minmax(first, second);
  if (!pending_room_swaps_.empty() && pending_room_swaps_.back() == swap)
    pending_room_swaps_.pop_back();
  else
    pending_room_swaps_.push_back(swap);
}

absl::StatusOr<std::optional<core::DungeonRegistryEdit>>
DungeonEditorV2::PlanSwappedDungeonList() const {
  const auto path = DungeonRegistryPath();
  if (!path.ok()) {
    if (absl::IsNotFound(path.status()) || !dependencies_.project ||
        !dependencies_.project->project_opened())
      return std::nullopt;
    return path.status();
  }
  std::error_code error;
  if (!std::filesystem::exists(*path, error))
    return std::nullopt;
  core::DungeonRegistryEdit list;
  ASSIGN_OR_RETURN(list.before, core::ReadDungeonRegistry(*path));
  list.after = list.before;
  for (const auto& [first, second] : pending_room_swaps_) {
    ASSIGN_OR_RETURN(auto edit,
                     core::PlanDungeonRoomSwap(list.after, first, second));
    list.after = std::move(edit.after);
  }
  return list;
}

absl::StatusOr<std::optional<core::SourceArtifactUpdate>>
DungeonEditorV2::PlanRoomSwapOwnership(project::YazeProject* project) const {
  ASSIGN_OR_RETURN(auto list, PlanSwappedDungeonList());
  const auto names = dungeon_project_labels::PlanSwappedRoomNames(
      *project, pending_room_swaps_);
  dungeon_project_labels::ApplyRoomNames(project, names);
  // The descriptor's copies of the old list names would outlive the swap.
  const auto& listed = project->hack_manifest.project_registry().room_labels();
  if (auto rooms = project->resource_labels.find("room");
      rooms != project->resource_labels.end()) {
    for (const auto& [room, name] : names) {
      const auto copy = rooms->second.find(std::to_string(room));
      const auto source = listed.find(std::to_string(room));
      if (copy != rooms->second.end() && source != listed.end() &&
          copy->second == source->second)
        rooms->second.erase(copy);
    }
  }
  if (!list || !list->changed())
    return std::nullopt;
  ASSIGN_OR_RETURN(auto path, DungeonRegistryPath());
  return core::SourceArtifactUpdate{std::move(path), std::move(list->before),
                                    std::move(list->after)};
}

void DungeonEditorV2::AcceptRoomSwapOwnership() {
  if (pending_room_swaps_.empty())
    return;
  pending_room_swaps_.clear();
  RefreshDungeonListViews();
  if (auto* manager = static_cast<EditorManager*>(dependencies_.custom_data))
    manager->RefreshResourceLabelProvider();
}

absl::Status DungeonEditorV2::PublishRoomSwapOwnership() {
  if (pending_room_swaps_.empty())
    return absl::OkStatus();
  ASSIGN_OR_RETURN(const auto list, PlanSwappedDungeonList());
  std::map<int, std::string> names;
  if (dependencies_.project)
    names = dungeon_project_labels::PlanSwappedRoomNames(*dependencies_.project,
                                                         pending_room_swaps_);
  if (list)
    RETURN_IF_ERROR(PublishDungeonList(list->before, list->after));
  pending_room_swaps_.clear();
  RETURN_IF_ERROR(ApplyRoomNameOverrides(names));
  room_selector_.InvalidateRoomLabelCache();
  return absl::OkStatus();
}

}  // namespace yaze::editor
