#include "app/editor/overworld/overworld_bring_in.h"

#include <algorithm>
#include <map>
#include <utility>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/overworld_editor.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {

// Another version of the project's overworld, readable but never saved.
class OverworldBringIn::Copy {
 public:
  static absl::StatusOr<std::unique_ptr<Copy>> Open(
      const std::vector<uint8_t>& bytes, const zelda3::Overworld& like) {
    auto copy = std::make_unique<Copy>();
    RETURN_IF_ERROR(copy->rom_.LoadFromData(bytes));
    // Loading clears it. A copy of this project uses this project's format.
    if (like.rom() && like.rom()->experimental_page_tile16())
      copy->rom_.EnableExperimentalPageTile16();
    RETURN_IF_ERROR(
        copy->overworld_.Load(&copy->rom_, like.layout_inspect_options()));
    if (copy->overworld_.descriptor_layout().revision !=
            like.descriptor_layout().revision ||
        copy->overworld_.materialized_map_count() !=
            like.materialized_map_count() ||
        copy->overworld_.holes_merged_with_entrances() !=
            like.holes_merged_with_entrances()) {
      return absl::FailedPreconditionError(
          "That copy stores its overworld in a different format than this "
          "project");
    }
    copy->reader_ = std::make_unique<OverworldMapReader>(copy->overworld_);
    return copy;
  }

  zelda3::Overworld& overworld() { return overworld_; }
  OverworldMapReader& reader() { return *reader_; }

 private:
  Rom rom_;
  zelda3::Overworld overworld_{&rom_};
  std::unique_ptr<OverworldMapReader> reader_;
};

namespace {

bool SameMap(const OverworldMapDocument& a, const OverworldMapDocument& b) {
  if (!a.SameArea(b))
    return false;
  for (size_t i = 0; i < kOverworldMapPartCount; ++i) {
    if (!SameOverworldMapPart(static_cast<OverworldMapPart>(i), a, b))
      return false;
  }
  return true;
}

absl::Status InMap(int map_id, const absl::Status& status) {
  return absl::Status(status.code(),
                      absl::StrFormat("$%02X: %s", map_id, status.message()));
}

}  // namespace

BringInState BringInMap::state() const {
  return theirs && mine && theirs->SameArea(*mine)
             ? SummarizeBringIn(parts, choices, {})
             : BringInState::kUnsupported;
}

OverworldBringIn::OverworldBringIn() = default;
OverworldBringIn::~OverworldBringIn() = default;

absl::StatusOr<std::unique_ptr<OverworldBringIn>> OverworldBringIn::Load(
    const std::vector<uint8_t>* base, const std::vector<uint8_t>& theirs,
    OverworldEditor& mine) {
  return Load(base, theirs, mine, std::nullopt);
}

absl::StatusOr<std::unique_ptr<OverworldBringIn>> OverworldBringIn::LoadVersion(
    const std::vector<uint8_t>& copy, int map_id, OverworldEditor& mine) {
  ASSIGN_OR_RETURN(auto version, Load(nullptr, copy, mine, map_id));
  const auto* map = version->Find(map_id);
  if (!map || !map->theirs)
    return absl::NotFoundError("That copy has no readable version of it");
  version->ChooseAll(map_id, BringInPartChoice::kTheirs);
  return version;
}

bool OverworldBringIn::SameVersion(const OverworldBringIn& a,
                                   const OverworldBringIn& b) {
  return SameMap(*a.maps_.front().theirs, *b.maps_.front().theirs);
}

absl::StatusOr<std::unique_ptr<OverworldBringIn>> OverworldBringIn::Load(
    const std::vector<uint8_t>* base, const std::vector<uint8_t>& theirs,
    OverworldEditor& mine, std::optional<int> only) {
  if (!mine.overworld().is_loaded())
    return absl::FailedPreconditionError("Open the overworld first");
  if (zelda3::IsCompiledSplitTableRom(theirs)) {
    return absl::FailedPreconditionError(
        "That is a compiled cartridge. Choose the editable ROM it was built "
        "from.");
  }
  auto result = std::unique_ptr<OverworldBringIn>(new OverworldBringIn());
  ASSIGN_OR_RETURN(const auto their_copy, Copy::Open(theirs, mine.overworld()));
  result->exits_ = *their_copy->overworld().exits();
  if (base) {
    ASSIGN_OR_RETURN(result->base_, Copy::Open(*base, mine.overworld()));
  }

  OverworldMapReader open(mine.overworld());
  for (const int id : their_copy->reader().Areas()) {
    if (only && id != *only)
      continue;
    BringInMap map;
    map.map_id = id;
    auto their_map = their_copy->reader().Read(id);
    if (result->base_) {
      auto base_map = result->base_->reader().Read(id);
      // The same unreadable map on both sides is old damage, not a change.
      if (!their_map.ok() && !base_map.ok())
        continue;
      if (their_map.ok() && base_map.ok()) {
        if (SameMap(*base_map, *their_map))
          continue;
        // A resized area has no part to compare against, so it asks.
        if (base_map->SameArea(*their_map))
          map.base = *std::move(base_map);
      }
    }
    if (!their_map.ok()) {
      if (!result->base_ && !open.Read(id).ok())
        continue;
      map.reason = absl::StrCat("Their map could not be read: ",
                                their_map.status().message());
    } else {
      map.theirs = *std::move(their_map);
      result->RefreshMap(open, map);
      // Without a base, equal maps are simply not changes.
      if (!result->base_ && !only && map.mine &&
          map.theirs->SameArea(*map.mine) &&
          std::none_of(map.parts.begin(), map.parts.end(), IsPending))
        continue;
    }
    result->maps_.push_back(std::move(map));
  }
  return result;
}

const BringInMap* OverworldBringIn::Find(int map_id) const {
  const auto it = std::find_if(
      maps_.begin(), maps_.end(),
      [map_id](const BringInMap& map) { return map.map_id == map_id; });
  return it == maps_.end() ? nullptr : &*it;
}

BringInMap* OverworldBringIn::FindMutable(int map_id) {
  return const_cast<BringInMap*>(Find(map_id));
}

int OverworldBringIn::Count(BringInState state) const {
  return static_cast<int>(std::count_if(
      maps_.begin(), maps_.end(),
      [state](const BringInMap& map) { return map.state() == state; }));
}

void OverworldBringIn::RefreshMap(OverworldMapReader& mine, BringInMap& map) {
  if (!map.theirs)
    return;
  map.reason.clear();
  auto document = mine.Read(map.map_id);
  if (!document.ok()) {
    map.mine.reset();
    map.reason = std::string(document.status().message());
    return;
  }
  map.mine = *std::move(document);
  if (!map.theirs->SameArea(*map.mine)) {
    map.reason =
        "The two copies use a different area size here. Change yours to match "
        "first.";
    return;
  }
  map.parts = CompareOverworldMaps(map.base ? &*map.base : nullptr, *map.theirs,
                                   *map.mine);
}

void OverworldBringIn::Refresh(OverworldEditor& mine) {
  OverworldMapReader reader(mine.overworld());
  for (auto& map : maps_)
    RefreshMap(reader, map);
}

void OverworldBringIn::Choose(int map_id, OverworldMapPart part,
                              BringInPartChoice choice) {
  if (auto* map = FindMutable(map_id))
    map->choices[static_cast<size_t>(part)] = choice;
}

void OverworldBringIn::ChooseAll(int map_id, BringInPartChoice choice) {
  if (auto* map = FindMutable(map_id))
    map->choices.fill(choice);
}

absl::Status OverworldBringIn::BringIn(OverworldEditor& mine, int map_id) {
  return BringIn(mine, map_id, nullptr);
}

absl::StatusOr<OverworldMapDocument> OverworldBringIn::Merged(
    const BringInMap& map) const {
  return MergeOverworldMap(map.base ? &*map.base : nullptr, *map.theirs,
                           *map.mine, map.choices);
}

absl::Status OverworldBringIn::BringIn(
    OverworldEditor& mine, int map_id,
    const std::map<int, OverworldMapDocument>* together) {
  auto* map = FindMutable(map_id);
  if (!map)
    return absl::NotFoundError("That map has no changes to bring in");
  {
    OverworldMapReader reader(mine.overworld());
    RefreshMap(reader, *map);
  }
  if (!map->reason.empty())
    return absl::FailedPreconditionError(map->reason);
  ASSIGN_OR_RETURN(const auto merged, Merged(*map));
  if (SameMap(merged, *map->mine))
    return absl::OkStatus();
  RETURN_IF_ERROR(
      mine.BringInMap(merged, {.exits = exits_,
                               .base = base_ ? &base_->overworld() : nullptr,
                               .together = together}));
  OverworldMapReader reader(mine.overworld());
  RefreshMap(reader, *map);
  return absl::OkStatus();
}

BringInAllResult OverworldBringIn::BringInAll(OverworldEditor& mine) {
  BringInAllResult result;
  Refresh(mine);
  result.conflicts = Count(BringInState::kConflict);
  // Decided before anything changes, so a redraw is judged against what each
  // map will really hold, including tiles painted here.
  std::map<int, OverworldMapDocument> together;
  std::map<int, OverworldMapDocument> untouched;
  for (const auto& map : maps_) {
    if (map.state() != BringInState::kReady)
      continue;
    auto merged = Merged(map);
    if (!merged.ok()) {
      if (result.status.ok())
        result.status = InMap(map.map_id, merged.status());
      continue;
    }
    together.emplace(map.map_id, *std::move(merged));
    untouched.emplace(map.map_id, *map.mine);
  }

  const size_t steps = mine.undo_manager().UndoStackSize();
  const bool was_dirty = mine.overworld().rom()->dirty();
  // Every map brought in here stays undoable.
  mine.KeepUndoSteps(together.size());
  while (!together.empty()) {
    std::vector<int> waiting, done;
    for (const auto& [map_id, merged] : together)
      waiting.push_back(map_id);
    // One map can wait for another, for example when an exit moved between
    // them, so refused maps get another turn while anything still goes in.
    absl::Status refused;
    for (bool progress = true; progress && !waiting.empty();) {
      refused = absl::OkStatus();
      const size_t before = waiting.size();
      std::erase_if(waiting, [&](int map_id) {
        const auto status = BringIn(mine, map_id, &together);
        if (status.ok())
          done.push_back(map_id);
        else if (refused.ok())
          refused = InMap(map_id, status);
        return status.ok();
      });
      progress = waiting.size() < before;
    }
    if (result.status.ok())
      result.status = refused;
    // A map that stayed out must look as it did. If a shared tile was redrawn
    // under it, start over without it.
    OverworldMapReader reader(mine.overworld());
    const bool disturbed =
        std::any_of(waiting.begin(), waiting.end(), [&](int map_id) {
          const auto now = reader.Read(map_id);
          return !now.ok() || !SameMap(*now, untouched.at(map_id));
        });
    if (!disturbed) {
      result.brought_in = static_cast<int>(done.size());
      break;
    }
    if (const auto status = mine.TakeBackBringIns(steps, done, was_dirty);
        !status.ok()) {
      result.status = status;
      result.brought_in = static_cast<int>(done.size());
      break;
    }
    for (const int map_id : waiting)
      together.erase(map_id);
  }
  Refresh(mine);
  return result;
}

}  // namespace yaze::editor
