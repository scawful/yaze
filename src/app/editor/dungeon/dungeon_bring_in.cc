#include "app/editor/dungeon/dungeon_bring_in.h"

#include <algorithm>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

// Reads rooms from ROM bytes through the editor's own validated loaders.
class RoomReader {
 public:
  static absl::StatusOr<std::unique_ptr<RoomReader>> Open(
      const std::vector<uint8_t>& bytes, const DungeonEditorV2& like) {
    auto reader = std::make_unique<RoomReader>();
    RETURN_IF_ERROR(reader->rom_.LoadFromData(bytes));
    reader->game_data_ = std::make_unique<zelda3::GameData>();
    reader->editor_ = std::make_unique<DungeonEditorV2>(&reader->rom_);
    reader->editor_->SetGameData(reader->game_data_.get());
    reader->editor_->PrepareForReading(like);
    return reader;
  }
  int count() const { return zelda3::ResolveRoomCount(rom_); }
  absl::StatusOr<DungeonRoomDocument> Read(int room_id) {
    return editor_->CaptureRoomDocument(room_id);
  }

 private:
  // The editor borrows both, so it is declared last and destroyed first.
  Rom rom_;
  std::unique_ptr<zelda3::GameData> game_data_;
  std::unique_ptr<DungeonEditorV2> editor_;
};

bool SameRoom(const DungeonRoomDocument& a, const DungeonRoomDocument& b) {
  for (size_t i = 0; i < kDungeonRoomPartCount; ++i) {
    if (!SameDungeonRoomPart(static_cast<DungeonRoomPart>(i), a, b))
      return false;
  }
  return true;
}

}  // namespace

bool BringInRoom::pending(DungeonRoomPart part) const {
  const auto state = status.at(part);
  return state == RoomPartState::kTheirs || state == RoomPartState::kConflict;
}

BringInRoomState BringInRoom::state() const {
  if (!theirs || !mine)
    return BringInRoomState::kUnsupported;
  bool ready = false, kept = false, blocked_change = false, brought = false;
  for (size_t i = 0; i < kDungeonRoomPartCount; ++i) {
    const auto part = static_cast<DungeonRoomPart>(i);
    brought |= status.parts[i] == RoomPartState::kBroughtIn;
    if (!pending(part))
      continue;
    if (blocked[i]) {
      blocked_change = true;
    } else if (choices[i] == RoomPartChoice::kMine) {
      kept = true;
    } else if (status.parts[i] == RoomPartState::kConflict &&
               choices[i] == RoomPartChoice::kDefault) {
      return BringInRoomState::kConflict;
    } else {
      ready = true;
    }
  }
  if (ready)
    return BringInRoomState::kReady;
  if (kept)
    return BringInRoomState::kKeptMine;
  if (blocked_change && !brought)
    return BringInRoomState::kUnsupported;
  return BringInRoomState::kBroughtIn;
}

absl::StatusOr<std::unique_ptr<DungeonBringIn>> DungeonBringIn::Load(
    const std::vector<uint8_t>* base, const std::vector<uint8_t>& theirs,
    DungeonEditorV2& mine) {
  if (mine.rom() == nullptr || !mine.rom()->is_loaded())
    return absl::FailedPreconditionError("Open the project ROM first");
  if (zelda3::IsCompiledSplitTableRom(theirs)) {
    return absl::FailedPreconditionError(
        "That is a compiled cartridge. Choose the editable ROM it was built "
        "from.");
  }
  ASSIGN_OR_RETURN(auto their_rooms, RoomReader::Open(theirs, mine));
  std::unique_ptr<RoomReader> base_rooms;
  if (base) {
    ASSIGN_OR_RETURN(base_rooms, RoomReader::Open(*base, mine));
  }

  auto result = std::unique_ptr<DungeonBringIn>(new DungeonBringIn());
  result->has_base_ = base != nullptr;
  const int my_count = zelda3::ResolveRoomCount(*mine.rom());
  const auto layout = zelda3::ResolveDungeonRoomLayout(mine.rom()->vector());
  for (int id = 0; id < their_rooms->count(); ++id) {
    BringInRoom room;
    room.room_id = id;
    auto theirs_doc = their_rooms->Read(id);
    if (base_rooms && id < base_rooms->count()) {
      auto base_doc = base_rooms->Read(id);
      // The same unreadable room on both sides is old damage, not a change.
      if (!theirs_doc.ok() && !base_doc.ok())
        continue;
      if (base_doc.ok()) {
        if (theirs_doc.ok() && SameRoom(*base_doc, *theirs_doc))
          continue;
        room.base = *std::move(base_doc);
      }
    }
    if (!theirs_doc.ok()) {
      if (!room.base)
        continue;
      room.reason = absl::StrFormat("Their room could not be read: %s",
                                    theirs_doc.status().message());
    } else if (id >= my_count) {
      room.reason = "This project has no such room.";
    } else {
      room.theirs = *std::move(theirs_doc);
      if (layout.ok() && layout->uses_v2_tables(id)) {
        room.blocked.fill(true);
        room.blocked[static_cast<size_t>(DungeonRoomPart::kSettings)] = false;
        room.blocked[static_cast<size_t>(DungeonRoomPart::kDestinations)] =
            false;
        room.reason =
            "Rooms $140 and up save only their settings and targets for now. "
            "Objects, doors, sprites, items and collision stay as they are.";
      }
      result->RefreshRoom(mine, room);
      if (!room.mine && room.reason.empty())
        room.reason = "Your copy of this room could not be read.";
      // Without a base, equal rooms are simply not changes.
      if (!base && room.mine && !room.status.pending())
        continue;
    }
    result->rooms_.push_back(std::move(room));
  }
  return result;
}

const BringInRoom* DungeonBringIn::Find(int room_id) const {
  return const_cast<DungeonBringIn*>(this)->FindMutable(room_id);
}

BringInRoom* DungeonBringIn::FindMutable(int room_id) {
  const auto it = std::find_if(
      rooms_.begin(), rooms_.end(),
      [room_id](const BringInRoom& room) { return room.room_id == room_id; });
  return it == rooms_.end() ? nullptr : &*it;
}

int DungeonBringIn::Count(BringInRoomState state) const {
  return static_cast<int>(std::count_if(
      rooms_.begin(), rooms_.end(),
      [state](const BringInRoom& room) { return room.state() == state; }));
}

void DungeonBringIn::RefreshRoom(DungeonEditorV2& mine, BringInRoom& room) {
  if (!room.theirs)
    return;
  auto document = mine.CaptureRoomDocument(room.room_id);
  if (!document.ok()) {
    room.mine.reset();
    room.reason = std::string(document.status().message());
    return;
  }
  room.mine = *std::move(document);
  if (std::find(room.blocked.begin(), room.blocked.end(), true) ==
      room.blocked.end()) {
    room.reason.clear();
  }
  room.status = CompareDungeonRooms(room.base ? &*room.base : nullptr,
                                    *room.theirs, *room.mine);
}

void DungeonBringIn::Refresh(DungeonEditorV2& mine) {
  for (auto& room : rooms_)
    RefreshRoom(mine, room);
}

void DungeonBringIn::Choose(int room_id, DungeonRoomPart part,
                            RoomPartChoice choice) {
  if (auto* room = FindMutable(room_id))
    room->choices[static_cast<size_t>(part)] = choice;
}

void DungeonBringIn::ChooseAll(int room_id, RoomPartChoice choice) {
  if (auto* room = FindMutable(room_id))
    room->choices.fill(choice);
}

absl::Status DungeonBringIn::BringIn(DungeonEditorV2& mine, int room_id) {
  auto* room = FindMutable(room_id);
  if (!room)
    return absl::NotFoundError("That room has no changes to bring in");
  RefreshRoom(mine, *room);
  if (!room->theirs || !room->mine)
    return absl::FailedPreconditionError(room->reason);
  auto choices = room->choices;
  for (size_t i = 0; i < kDungeonRoomPartCount; ++i) {
    if (room->blocked[i])
      choices[i] = RoomPartChoice::kMine;
  }
  ASSIGN_OR_RETURN(
      const auto merged,
      MergeDungeonRoom(room->status, *room->theirs, *room->mine, choices));
  if (merged.domains == 0) {
    return room->state() == BringInRoomState::kUnsupported
               ? absl::FailedPreconditionError(room->reason)
               : absl::OkStatus();
  }
  RETURN_IF_ERROR(mine.BringInRoom(room_id, merged.document, merged.domains));
  RefreshRoom(mine, *room);
  return absl::OkStatus();
}

BringInAllResult DungeonBringIn::BringInAll(DungeonEditorV2& mine) {
  BringInAllResult result;
  Refresh(mine);
  for (size_t i = 0; i < rooms_.size(); ++i) {
    const auto state = rooms_[i].state();
    if (state == BringInRoomState::kConflict)
      ++result.conflicts;
    if (state != BringInRoomState::kReady)
      continue;
    const auto status = BringIn(mine, rooms_[i].room_id);
    if (status.ok()) {
      ++result.brought_in;
    } else if (result.status.ok()) {
      result.status = absl::Status(
          status.code(), absl::StrFormat("Room $%03X: %s", rooms_[i].room_id,
                                         status.message()));
    }
  }
  return result;
}

}  // namespace yaze::editor
