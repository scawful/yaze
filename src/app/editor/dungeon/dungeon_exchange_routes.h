#pragma once

#include <array>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/d4_water_preview.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room_header_destination.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze::editor::exchange_routes {

// Whether a room's data can trade places with another room's. Save can't write
// objects, sprites or chests for split-table rooms, and a room without a
// header has nowhere to keep its settings.
inline absl::Status CheckRoom(const Rom& rom, int room) {
  if (room >= zelda3::kMaxOosrV1DungeonRooms)
    return absl::FailedPreconditionError(
        "Rooms $140-$14F can't be swapped yet.");
  if (!zelda3::ResolveRoomHeaderPc(rom.vector(), room).ok())
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room $%03X has no header yet, so it can't be swapped.", room));
  return absl::OkStatus();
}

// Header references are potential arrivals. The room stream decides which
// slots actually fire. Never load or draw every room for a matrix popup.
struct Review {
  struct Hit {
    int source;
    int slot;
    int target;
    bool operator==(const Hit&) const = default;
  };
  std::vector<Hit> hits;
  std::vector<Hit> zero_targets;
  std::vector<Hit> overrides;
  std::vector<int> unreadable;
  std::array<std::vector<int>, 2> arrivals;
  std::string warnings;
  bool operator==(const Review&) const = default;

  std::string Incoming(int target) const {
    std::string line;
    int count = 0;
    for (const auto& hit : hits) {
      if (hit.target != target)
        continue;
      if (++count > 4)
        continue;
      if (line.empty())
        line = "\nOther room headers pointing here (may be unused) ";
      else
        line += ", ";
      line += absl::StrFormat("$%03X ", hit.source);
      line += hit.slot ? absl::StrFormat("stair %d", hit.slot) : "pit/warp";
    }
    if (count > 4)
      line += absl::StrFormat(" +%d more", count - 4);
    return line;
  }
};

// D4Water_SelectObjects and the current/dive tables dispatch on the full
// room number. Water Fill is separate. This is a review hint for Oracle,
// not a prediction of which flags or alternate stream the player will see.
inline const char* WaterRule(int room) {
  switch (room) {
    case 0x25:
      return "high and low dam layouts replace the saved layout";
    case 0x26:
      return "high and low reservoir layouts, low-water collision";
    case 0x36:
      return "drained layout and dive gate";
    case 0x37:
      return "closed inlet layout, west current and undertow";
    case 0x38:
      return "south current and sluice (check the star)";
    case 0x44:
    case 0x45:
      return "dive curtain";
    default:
      return nullptr;
  }
}

// Report the actual art the aqueduct would inherit. Only the water preview
// resolves whether a project's A area is fixed or follows the enabled star.
inline std::string SluiceArt(const zelda3::Room& room) {
  const auto marker = d4_water::FindSluice(0x38, room.GetTileObjects());
  switch (marker.binding) {
    case d4_water::Binding::kReady:
      return absl::StrFormat("(%d,%d)", marker.x, marker.y);
    case d4_water::Binding::kMissing:
      return "missing";
    case d4_water::Binding::kAmbiguous:
      return "multiple stars";
    case d4_water::Binding::kLower:
      return "lower floor";
    case d4_water::Binding::kOutside:
      return "outside room";
  }
  return "unknown";
}

inline Review Inspect(const Rom& rom, const DungeonRoomStore& rooms, int first,
                      int second, bool oracle = false) {
  Review result;
  if (oracle) {
    for (const int room : {first, second}) {
      if (const char* rule = WaterRule(room)) {
        if (result.warnings.empty())
          result.warnings =
              "\nCheck Zora water. Water Fill moves, but these rules stay "
              "here.";
        result.warnings += absl::StrFormat("\n$%03X  %s", room, rule);
      }
    }
    if (first == 0x38 || second == 0x38) {
      const auto* here = rooms.GetIfLoaded(0x38);
      const auto* incoming = rooms.GetIfLoaded(first == 0x38 ? second : first);
      if (here && incoming) {
        result.warnings += absl::StrFormat(
            "\n$038 sluice star %s -> %s. Check A in Water preview.",
            SluiceArt(*here), SluiceArt(*incoming));
      }
    }
  }
  const auto& bytes = rom.vector();
  const bool page_change = (first >> 8) != (second >> 8);
  bool example = false, custom = false, unknown = false;
  for (int src = 0; src < static_cast<int>(rooms.size()); ++src) {
    std::array<uint8_t, 5> slots{};
    const auto* draft = rooms.GetIfMaterialized(src);
    if (draft && (draft->IsLoaded() || draft->header_dirty())) {
      slots[0] = draft->holewarp();
      for (int i = 1; i <= 4; ++i)
        slots[i] = draft->staircase_room(i - 1);
    } else {
      auto pc = zelda3::ResolveRoomHeaderPc(bytes, src);
      if (!pc.ok()) {
        result.unreadable.push_back(src);
        continue;
      }
      // The native header writer stores holewarp at +9, stairs at +10..13.
      for (int i = 0; i <= 4; ++i)
        slots[i] = bytes[*pc + 9 + i];
    }
    for (int i = 0; i <= 4; ++i) {
      const int dst = zelda3::ResolveHeaderDestinationRoom(src, slots[i]);
      if (src != first && src != second) {
        if (dst != first && dst != second)
          continue;
        if (slots[i] == 0)
          result.zero_targets.push_back({src, i, dst});
        else
          result.hits.push_back({src, i, dst});
        continue;
      }
      const int other = src == first ? second : first;
      const int moved = zelda3::ResolveHeaderDestinationRoom(other, slots[i]);
      if (page_change && slots[i] && !example) {
        result.warnings += absl::StrFormat(
            "\nPage change. In $%03X the %s header points to $%03X. After "
            "moving to $%03X it reads $%03X.",
            src, i ? absl::StrFormat("stair %d", i) : "pit/warp", dst, other,
            moved);
        example = true;
      }
      using Trigger = zelda3::DungeonTransitionTrigger;
      const auto inspect = [&](Trigger trigger) {
        const auto r =
            zelda3::ResolveDungeonTransition(rom, src, i, slots[i], trigger);
        if (r.method == zelda3::DungeonTransitionMethod::kUnsupported)
          unknown = true;
        if (r.override_destination >= 0 ||
            (r.destination >= 0 && r.destination != dst))
          custom = true;
        if (r.override_destination >= 0)
          result.overrides.push_back({src, i, r.override_destination});
      };
      inspect(i ? Trigger::kStair : Trigger::kPit);
      if (!i)
        inspect(Trigger::kWarpTile);
      if (i == 3)
        inspect(Trigger::kWestDoor);
      if (i == 4)
        inspect(Trigger::kEastDoor);
    }
  }
  if (page_change && !example)
    result.warnings +=
        "\nPage change. Even a zero stair or pit byte changes destination.";
  if (custom)
    result.warnings +=
        "\nCustom destinations detected. Overrides stay with room numbers.";
  if (unknown)
    result.warnings +=
        "\nSome game transitions could not be verified. Check the Build.";
  if (!result.zero_targets.empty())
    result.warnings +=
        "\nZero targets omitted because unused slots also store zero.";
  if (!result.unreadable.empty())
    result.warnings += absl::StrFormat("\n%zu unreadable headers skipped.",
                                       result.unreadable.size());
  return result;
}
}  // namespace yaze::editor::exchange_routes
