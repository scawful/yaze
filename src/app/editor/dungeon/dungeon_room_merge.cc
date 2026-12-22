#include "app/editor/dungeon/dungeon_room_merge.h"

#include <algorithm>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"

namespace yaze::editor {
namespace {

using Metadata = zelda3::Room::MetadataSnapshot;

void CopyDestinations(const Metadata& from, Metadata* to) {
  to->holewarp = from.holewarp;
  to->pit_target_layer = from.pit_target_layer;
  to->staircase_rooms = from.staircase_rooms;
  to->staircase_planes = from.staircase_planes;
}

bool SameDestinations(const Metadata& a, const Metadata& b) {
  return a.holewarp == b.holewarp && a.pit_target_layer == b.pit_target_layer &&
         a.staircase_rooms == b.staircase_rooms &&
         a.staircase_planes == b.staircase_planes;
}

bool SameSettings(const Metadata& a, Metadata b) {
  CopyDestinations(a, &b);
  return a == b;
}

void TakePart(DungeonRoomPart part, const DungeonRoomDocument& from,
              DungeonRoomDocument* to) {
  switch (part) {
    case DungeonRoomPart::kObjects:
      to->contents.objects = from.contents.objects;
      to->contents.chests = from.contents.chests;
      break;
    case DungeonRoomPart::kDoors:
      to->contents.doors = from.contents.doors;
      break;
    case DungeonRoomPart::kSprites:
      to->contents.sprites = from.contents.sprites;
      break;
    case DungeonRoomPart::kItems:
      to->contents.items = from.contents.items;
      break;
    case DungeonRoomPart::kSettings: {
      Metadata next = from.metadata;
      CopyDestinations(to->metadata, &next);
      to->metadata = next;
      break;
    }
    case DungeonRoomPart::kDestinations:
      CopyDestinations(from.metadata, &to->metadata);
      break;
    case DungeonRoomPart::kCollision:
      to->collision = from.collision;
      break;
    case DungeonRoomPart::kWater:
      to->water = from.water;
      break;
  }
}

std::string Count(size_t from, size_t to, const char* noun) {
  return from == to ? absl::StrFormat("%zu %s, edited", to, noun)
                    : absl::StrFormat("%zu -> %zu %s", from, to, noun);
}

void AddHex(std::vector<std::string>* out, const char* name, unsigned from,
            unsigned to) {
  if (from != to)
    out->push_back(absl::StrFormat("%s %02X -> %02X", name, from, to));
}

}  // namespace

bool DungeonRoomMergeStatus::Any(BringInPartState state) const {
  return std::find(parts.begin(), parts.end(), state) != parts.end();
}

const char* DungeonRoomPartName(DungeonRoomPart part) {
  switch (part) {
    case DungeonRoomPart::kObjects:
      return "Objects";
    case DungeonRoomPart::kDoors:
      return "Doors";
    case DungeonRoomPart::kSprites:
      return "Sprites";
    case DungeonRoomPart::kItems:
      return "Pot items";
    case DungeonRoomPart::kSettings:
      return "Room settings";
    case DungeonRoomPart::kDestinations:
      return "Stair and pit targets";
    case DungeonRoomPart::kCollision:
      return "Collision";
    case DungeonRoomPart::kWater:
      return "Water";
  }
  return "";
}

uint16_t DungeonRoomPartDomain(DungeonRoomPart part) {
  switch (part) {
    case DungeonRoomPart::kObjects:
      return kTransferObjects;
    case DungeonRoomPart::kDoors:
      return kTransferDoors;
    case DungeonRoomPart::kSprites:
      return kTransferSprites;
    case DungeonRoomPart::kItems:
      return kTransferItems;
    case DungeonRoomPart::kSettings:
    case DungeonRoomPart::kDestinations:
      return kTransferMetadata;
    case DungeonRoomPart::kCollision:
      return kTransferCollision;
    case DungeonRoomPart::kWater:
      return kTransferWater;
  }
  return 0;
}

bool SameDungeonRoomPart(DungeonRoomPart part, const DungeonRoomDocument& a,
                         const DungeonRoomDocument& b) {
  const auto same_selection = [&](uint8_t domain) {
    return (ChangedDungeonSelectionDomains(a.contents, b.contents) & domain) ==
           0;
  };
  switch (part) {
    case DungeonRoomPart::kObjects:
      return SameDungeonRoomObjects(a, b);
    case DungeonRoomPart::kDoors:
      return same_selection(kSelectionDoors);
    case DungeonRoomPart::kSprites:
      return same_selection(kSelectionSprites);
    case DungeonRoomPart::kItems:
      return same_selection(kSelectionItems);
    case DungeonRoomPart::kSettings:
      return SameSettings(a.metadata, b.metadata);
    case DungeonRoomPart::kDestinations:
      return SameDestinations(a.metadata, b.metadata);
    case DungeonRoomPart::kCollision:
      return a.collision == b.collision;
    case DungeonRoomPart::kWater:
      return SameDungeonRoomWater(a, b);
  }
  return true;
}

DungeonRoomMergeStatus CompareDungeonRooms(const DungeonRoomDocument* base,
                                           const DungeonRoomDocument& theirs,
                                           const DungeonRoomDocument& mine) {
  DungeonRoomMergeStatus status;
  for (size_t i = 0; i < kDungeonRoomPartCount; ++i) {
    const auto part = static_cast<DungeonRoomPart>(i);
    const bool agree = SameDungeonRoomPart(part, theirs, mine);
    if (!base) {
      status.parts[i] =
          agree ? BringInPartState::kSame : BringInPartState::kConflict;
      continue;
    }
    const bool theirs_changed = !SameDungeonRoomPart(part, *base, theirs);
    if (agree) {
      status.parts[i] = theirs_changed ? BringInPartState::kBroughtIn
                                       : BringInPartState::kSame;
    } else if (!theirs_changed) {
      status.parts[i] = BringInPartState::kMine;
    } else {
      status.parts[i] = SameDungeonRoomPart(part, *base, mine)
                            ? BringInPartState::kTheirs
                            : BringInPartState::kConflict;
    }
  }
  return status;
}

absl::StatusOr<DungeonRoomMergeResult> MergeDungeonRoom(
    const DungeonRoomMergeStatus& status, const DungeonRoomDocument& theirs,
    const DungeonRoomDocument& mine, const DungeonRoomPartChoices& choices) {
  std::vector<std::string> undecided;
  DungeonRoomMergeResult result;
  result.document = mine;
  for (size_t i = 0; i < kDungeonRoomPartCount; ++i) {
    const auto part = static_cast<DungeonRoomPart>(i);
    const auto state = status.parts[i];
    if (state != BringInPartState::kTheirs &&
        state != BringInPartState::kConflict)
      continue;
    if (state == BringInPartState::kConflict &&
        choices[i] == BringInPartChoice::kDefault) {
      undecided.emplace_back(DungeonRoomPartName(part));
      continue;
    }
    if (choices[i] == BringInPartChoice::kMine)
      continue;
    TakePart(part, theirs, &result.document);
    result.domains |= DungeonRoomPartDomain(part);
  }
  if (!undecided.empty()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Both sides changed room $%03X. Pick mine or theirs for: %s",
        mine.source_room_id, absl::StrJoin(undecided, ", ")));
  }
  return result;
}

std::string DescribeDungeonRoomPartChange(DungeonRoomPart part,
                                          const DungeonRoomDocument& from,
                                          const DungeonRoomDocument& to) {
  if (SameDungeonRoomPart(part, from, to))
    return "no change";
  const auto count_tiles = [](const auto& tiles) {
    return static_cast<size_t>(std::count_if(
        tiles.begin(), tiles.end(), [](uint8_t value) { return value != 0; }));
  };
  std::vector<std::string> out;
  switch (part) {
    case DungeonRoomPart::kObjects:
      out.push_back(Count(from.contents.objects.size(),
                          to.contents.objects.size(), "objects"));
      if (from.contents.chests.size() != to.contents.chests.size()) {
        out.push_back(Count(from.contents.chests.size(),
                            to.contents.chests.size(), "chests"));
      }
      break;
    case DungeonRoomPart::kDoors:
      return Count(from.contents.doors.size(), to.contents.doors.size(),
                   "doors");
    case DungeonRoomPart::kSprites:
      return Count(from.contents.sprites.size(), to.contents.sprites.size(),
                   "sprites");
    case DungeonRoomPart::kItems:
      return Count(from.contents.items.size(), to.contents.items.size(),
                   "pot items");
    case DungeonRoomPart::kSettings: {
      const auto& a = from.metadata;
      const auto& b = to.metadata;
      AddHex(&out, "palette", a.palette, b.palette);
      AddHex(&out, "blockset", a.blockset, b.blockset);
      AddHex(&out, "spriteset", a.spriteset, b.spriteset);
      AddHex(&out, "layout", a.layout, b.layout);
      AddHex(&out, "floor 1", a.floor1, b.floor1);
      AddHex(&out, "floor 2", a.floor2, b.floor2);
      AddHex(&out, "message", a.message, b.message);
      AddHex(&out, "effect", static_cast<unsigned>(a.effect),
             static_cast<unsigned>(b.effect));
      AddHex(&out, "tag 1", static_cast<unsigned>(a.tag1),
             static_cast<unsigned>(b.tag1));
      AddHex(&out, "tag 2", static_cast<unsigned>(a.tag2),
             static_cast<unsigned>(b.tag2));
      if (out.empty())
        out.emplace_back("layers, light or collision mode");
      break;
    }
    case DungeonRoomPart::kDestinations: {
      const auto& a = from.metadata;
      const auto& b = to.metadata;
      AddHex(&out, "pit", a.holewarp, b.holewarp);
      AddHex(&out, "pit layer", a.pit_target_layer, b.pit_target_layer);
      for (size_t i = 0; i < a.staircase_rooms.size(); ++i) {
        const std::string name = absl::StrFormat("stair %zu", i + 1);
        AddHex(&out, name.c_str(), a.staircase_rooms[i], b.staircase_rooms[i]);
        const std::string layer = name + " layer";
        AddHex(&out, layer.c_str(), a.staircase_planes[i],
               b.staircase_planes[i]);
      }
      break;
    }
    case DungeonRoomPart::kCollision:
      return Count(count_tiles(from.collision.tiles),
                   count_tiles(to.collision.tiles), "collision tiles");
    case DungeonRoomPart::kWater:
      return Count(count_tiles(from.water.tiles), count_tiles(to.water.tiles),
                   "water tiles");
  }
  return absl::StrJoin(out, ", ");
}

}  // namespace yaze::editor
