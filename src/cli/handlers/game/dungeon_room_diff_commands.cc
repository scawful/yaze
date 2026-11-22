#include "cli/handlers/game/dungeon_room_diff_commands.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/handlers/game/entity_diff.h"
#include "cli/util/hex_util.h"
#include "nlohmann/json.hpp"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::cli::handlers {

namespace {

using json = nlohmann::ordered_json;

constexpr int kRoomTiles = 64;
constexpr int kRoomCells = kRoomTiles * kRoomTiles;

std::string HexId(int value, int width = 2) {
  return absl::StrFormat("0x%0*X", width, value);
}

std::string RoomIdText(int room_id) {
  return absl::StrFormat("0x%02X", room_id);
}

bool SameObject(const RoomDiffObject& lhs, const RoomDiffObject& rhs) {
  return lhs.kind == rhs.kind && lhs.id == rhs.id && lhs.size == rhs.size &&
         lhs.x == rhs.x && lhs.y == rhs.y && lhs.layer == rhs.layer;
}

bool SameSprite(const RoomDiffSprite& lhs, const RoomDiffSprite& rhs) {
  return lhs.id == rhs.id && lhs.x == rhs.x && lhs.y == rhs.y &&
         lhs.subtype == rhs.subtype && lhs.layer == rhs.layer &&
         lhs.key_drop == rhs.key_drop;
}

bool SameDoor(const RoomDiffDoor& lhs, const RoomDiffDoor& rhs) {
  return lhs.position == rhs.position && lhs.direction == rhs.direction &&
         lhs.type == rhs.type;
}

// "object 0x135", "torch" or "block".
std::string ObjectNoun(const RoomDiffObject& object) {
  if (object.kind != "object") {
    return object.kind;
  }
  return absl::StrFormat("object %s", HexId(object.id));
}

std::string SpriteNoun(const RoomDiffSprite& sprite) {
  if (sprite.name.empty()) {
    return absl::StrFormat("sprite %s", HexId(sprite.id));
  }
  return absl::StrFormat("sprite %s (%s)", HexId(sprite.id), sprite.name);
}

// " subtype 7 with small key drop": the parts of a sprite beyond id, position
// and layer. Empty for an ordinary sprite.
std::string SpriteExtras(const RoomDiffSprite& sprite) {
  std::string extras;
  if (sprite.subtype != 0) {
    absl::StrAppend(&extras, " subtype ", sprite.subtype);
  }
  if (sprite.key_drop == 1) {
    absl::StrAppend(&extras, " with small key drop");
  } else if (sprite.key_drop == 2) {
    absl::StrAppend(&extras, " with big key drop");
  }
  return extras;
}

std::string DoorPlace(const RoomDiffDoor& door) {
  return absl::StrFormat("%s wall position %d",
                         door.direction_name.empty()
                             ? absl::StrFormat("direction %d", door.direction)
                             : door.direction_name,
                         door.position);
}

std::string DoorType(const RoomDiffDoor& door) {
  if (door.type_name.empty()) {
    return HexId(door.type);
  }
  return absl::StrFormat("%s (%s)", HexId(door.type), door.type_name);
}

std::string CollisionValue(int value) {
  return value < 0 ? std::string("none") : HexId(value);
}

json ObjectJson(const RoomDiffObjectRef& ref) {
  json entry;
  entry["index"] = ref.index;
  entry["kind"] = ref.object.kind;
  entry["id"] = HexId(ref.object.id);
  entry["x"] = ref.object.x;
  entry["y"] = ref.object.y;
  entry["size"] = HexId(ref.object.size);
  entry["layer"] = ref.object.layer;
  return entry;
}

json ObjectPlaceJson(const RoomDiffObjectRef& ref) {
  json entry;
  entry["index"] = ref.index;
  entry["x"] = ref.object.x;
  entry["y"] = ref.object.y;
  entry["layer"] = ref.object.layer;
  return entry;
}

json SpritePlaceJson(const RoomDiffSpriteRef& ref) {
  json entry;
  entry["index"] = ref.index;
  entry["x"] = ref.sprite.x;
  entry["y"] = ref.sprite.y;
  entry["tile_x"] = ref.sprite.x * 2;
  entry["tile_y"] = ref.sprite.y * 2;
  entry["layer"] = ref.sprite.layer;
  return entry;
}

json SpriteJson(const RoomDiffSpriteRef& ref) {
  json entry;
  entry["index"] = ref.index;
  entry["id"] = HexId(ref.sprite.id);
  entry["name"] = ref.sprite.name;
  entry["x"] = ref.sprite.x;
  entry["y"] = ref.sprite.y;
  entry["tile_x"] = ref.sprite.x * 2;
  entry["tile_y"] = ref.sprite.y * 2;
  entry["layer"] = ref.sprite.layer;
  entry["subtype"] = ref.sprite.subtype;
  entry["key_drop"] = ref.sprite.key_drop;
  return entry;
}

json DoorJson(const RoomDiffDoorRef& ref) {
  json entry;
  entry["index"] = ref.index;
  entry["position"] = ref.door.position;
  entry["direction"] = ref.door.direction_name;
  entry["type"] = HexId(ref.door.type);
  entry["type_name"] = ref.door.type_name;
  entry["tile_x"] = ref.door.tile_x;
  entry["tile_y"] = ref.door.tile_y;
  return entry;
}

json BuildRoomDiffJson(const RoomDiffResult& diff) {
  json room;
  room["room"] = RoomIdText(diff.room_id);
  room["changed"] = diff.HasChanges();
  room["categories"] = diff.ChangedCategories();

  json objects;
  objects["before_count"] = diff.objects_before;
  objects["after_count"] = diff.objects_after;
  objects["added"] = json::array();
  for (const auto& ref : diff.objects_added) {
    objects["added"].push_back(ObjectJson(ref));
  }
  objects["removed"] = json::array();
  for (const auto& ref : diff.objects_removed) {
    objects["removed"].push_back(ObjectJson(ref));
  }
  objects["moved"] = json::array();
  for (const auto& change : diff.objects_moved) {
    json entry;
    entry["kind"] = change.after.object.kind;
    entry["id"] = HexId(change.after.object.id);
    entry["size"] = HexId(change.after.object.size);
    entry["from"] = ObjectPlaceJson(change.before);
    entry["to"] = ObjectPlaceJson(change.after);
    objects["moved"].push_back(std::move(entry));
  }
  objects["resized"] = json::array();
  for (const auto& change : diff.objects_resized) {
    json entry;
    entry["kind"] = change.after.object.kind;
    entry["id"] = HexId(change.after.object.id);
    entry["x"] = change.after.object.x;
    entry["y"] = change.after.object.y;
    entry["layer"] = change.after.object.layer;
    entry["index_before"] = change.before.index;
    entry["index_after"] = change.after.index;
    entry["size_before"] = HexId(change.before.object.size);
    entry["size_after"] = HexId(change.after.object.size);
    objects["resized"].push_back(std::move(entry));
  }
  objects["order_changed"] = diff.object_order_changed;
  room["objects"] = std::move(objects);

  json sprites;
  sprites["before_count"] = diff.sprites_before;
  sprites["after_count"] = diff.sprites_after;
  sprites["added"] = json::array();
  for (const auto& ref : diff.sprites_added) {
    sprites["added"].push_back(SpriteJson(ref));
  }
  sprites["removed"] = json::array();
  for (const auto& ref : diff.sprites_removed) {
    sprites["removed"].push_back(SpriteJson(ref));
  }
  sprites["moved"] = json::array();
  for (const auto& change : diff.sprites_moved) {
    json entry;
    entry["id"] = HexId(change.after.sprite.id);
    entry["name"] = change.after.sprite.name;
    entry["subtype"] = change.after.sprite.subtype;
    entry["key_drop"] = change.after.sprite.key_drop;
    entry["from"] = SpritePlaceJson(change.before);
    entry["to"] = SpritePlaceJson(change.after);
    sprites["moved"].push_back(std::move(entry));
  }
  room["sprites"] = std::move(sprites);

  json doors;
  doors["added"] = json::array();
  for (const auto& ref : diff.doors_added) {
    doors["added"].push_back(DoorJson(ref));
  }
  doors["removed"] = json::array();
  for (const auto& ref : diff.doors_removed) {
    doors["removed"].push_back(DoorJson(ref));
  }
  doors["changed"] = json::array();
  for (const auto& change : diff.doors_changed) {
    json entry;
    entry["position"] = change.after.door.position;
    entry["direction"] = change.after.door.direction_name;
    entry["tile_x"] = change.after.door.tile_x;
    entry["tile_y"] = change.after.door.tile_y;
    entry["index_before"] = change.before.index;
    entry["index_after"] = change.after.index;
    entry["type_before"] = HexId(change.before.door.type);
    entry["type_before_name"] = change.before.door.type_name;
    entry["type_after"] = HexId(change.after.door.type);
    entry["type_after_name"] = change.after.door.type_name;
    doors["changed"].push_back(std::move(entry));
  }
  room["doors"] = std::move(doors);

  room["header"] = json::array();
  for (const auto& change : diff.header_changed) {
    json entry;
    entry["field"] = change.field;
    entry["before"] = HexId(change.before, change.hex_width);
    entry["after"] = HexId(change.after, change.hex_width);
    room["header"].push_back(std::move(entry));
  }

  json collision;
  collision["changed_cells"] = diff.collision_changed.size();
  collision["cells"] = json::array();
  for (const auto& cell : diff.collision_changed) {
    json entry;
    entry["x"] = cell.x;
    entry["y"] = cell.y;
    if (cell.before < 0) {
      entry["before"] = nullptr;
    } else {
      entry["before"] = HexId(cell.before);
    }
    if (cell.after < 0) {
      entry["after"] = nullptr;
    } else {
      entry["after"] = HexId(cell.after);
    }
    collision["cells"].push_back(std::move(entry));
  }
  room["collision"] = std::move(collision);
  return room;
}

int ClampTile(int value) {
  return std::clamp(value, 0, kRoomTiles - 1);
}

// [x0, y0, x1, y1] for an object's bounds, inside the room, at least 1x1.
json BoundsRect(const RoomDiffObject& object) {
  const int width = std::max(object.bounds_w, 1);
  const int height = std::max(object.bounds_h, 1);
  const int base_x = object.bounds_w > 0 ? object.bounds_x : object.x;
  const int base_y = object.bounds_h > 0 ? object.bounds_y : object.y;
  const int x0 = ClampTile(base_x);
  const int y0 = ClampTile(base_y);
  const int x1 = std::clamp(base_x + width - 1, x0, kRoomTiles - 1);
  const int y1 = std::clamp(base_y + height - 1, y0, kRoomTiles - 1);
  return json::array({x0, y0, x1, y1});
}

json TilePoint(int x, int y) {
  return json::array({ClampTile(x), ClampTile(y)});
}

json Shape(int room_id, const char* type, const std::string& label,
           const std::string& detail) {
  json shape;
  shape["room"] = RoomIdText(room_id);
  shape["type"] = type;
  if (!label.empty()) {
    shape["label"] = label;
  }
  if (!detail.empty()) {
    shape["detail"] = detail;
  }
  return shape;
}

json Layer(const char* id, const char* label, const char* color) {
  json layer;
  layer["id"] = id;
  layer["label"] = label;
  layer["color"] = color;
  layer["visible"] = true;
  layer["shapes"] = json::array();
  return layer;
}

// Merges changed collision cells into rectangles: horizontal runs first, then
// runs with the same columns on consecutive rows.
struct CollisionRect {
  int x0 = 0;
  int y0 = 0;
  int x1 = 0;
  int y1 = 0;
};

std::vector<CollisionRect> CollisionRects(
    const std::vector<RoomDiffCollisionCell>& cells) {
  std::vector<CollisionRect> rects;
  // Runs still open on the previous row, as indices into `rects`.
  std::vector<size_t> open;
  size_t index = 0;
  int previous_row = -2;
  while (index < cells.size()) {
    const int row = cells[index].y;
    std::vector<CollisionRect> runs;
    while (index < cells.size() && cells[index].y == row) {
      CollisionRect run{cells[index].x, row, cells[index].x, row};
      ++index;
      while (index < cells.size() && cells[index].y == row &&
             cells[index].x == run.x1 + 1) {
        run.x1 = cells[index].x;
        ++index;
      }
      runs.push_back(run);
    }
    std::vector<size_t> next_open;
    for (const CollisionRect& run : runs) {
      bool extended = false;
      if (row == previous_row + 1) {
        for (size_t rect_index : open) {
          CollisionRect& rect = rects[rect_index];
          if (rect.x0 == run.x0 && rect.x1 == run.x1 && rect.y1 == row - 1) {
            rect.y1 = row;
            next_open.push_back(rect_index);
            extended = true;
            break;
          }
        }
      }
      if (!extended) {
        rects.push_back(run);
        next_open.push_back(rects.size() - 1);
      }
    }
    open = std::move(next_open);
    previous_row = row;
  }
  return rects;
}

absl::Status ParseRoomId(const std::string& text, int* room_id) {
  int value = 0;
  if (!util::ParseHexString(text, &value)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid room ID \"%s\" (expected hex)", text));
  }
  if (value < 0 || value >= zelda3::kNumberOfRooms) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room ID out of range: 0x%X (rooms are 0x00-0x%X)",
                        value, zelda3::kNumberOfRooms - 1));
  }
  *room_id = value;
  return absl::OkStatus();
}

}  // namespace

bool RoomDiffResult::HasObjectChanges() const {
  return !objects_added.empty() || !objects_removed.empty() ||
         !objects_moved.empty() || !objects_resized.empty() ||
         object_order_changed;
}

bool RoomDiffResult::HasSpriteChanges() const {
  return !sprites_added.empty() || !sprites_removed.empty() ||
         !sprites_moved.empty();
}

bool RoomDiffResult::HasDoorChanges() const {
  return !doors_added.empty() || !doors_removed.empty() ||
         !doors_changed.empty();
}

bool RoomDiffResult::HasChanges() const {
  return HasObjectChanges() || HasSpriteChanges() || HasDoorChanges() ||
         !header_changed.empty() || !collision_changed.empty();
}

std::vector<std::string> RoomDiffResult::ChangedCategories() const {
  std::vector<std::string> categories;
  if (HasObjectChanges()) {
    categories.push_back("objects");
  }
  if (HasSpriteChanges()) {
    categories.push_back("sprites");
  }
  if (HasDoorChanges()) {
    categories.push_back("doors");
  }
  if (!header_changed.empty()) {
    categories.push_back("header");
  }
  if (!collision_changed.empty()) {
    categories.push_back("collision");
  }
  return categories;
}

RoomDiffResult DiffRoomSnapshots(const RoomDiffSnapshot& before,
                                 const RoomDiffSnapshot& after) {
  RoomDiffResult diff;
  diff.room_id = after.room_id;

  // Objects: exact matches, then a unique same-shape object at a new place
  // (moved), then a unique same-place object with a new size (resized).
  {
    diff.objects_before = static_cast<int>(before.objects.size());
    diff.objects_after = static_cast<int>(after.objects.size());
    auto before_left = AllEntityIndices(before.objects.size());
    auto after_left = AllEntityIndices(after.objects.size());
    const auto ref = [](const std::vector<RoomDiffObject>& list, size_t index) {
      return RoomDiffObjectRef{static_cast<int>(index), list[index]};
    };

    std::vector<EntityPair> kept = TakeExactPairs(
        before.objects, after.objects, &before_left, &after_left, SameObject);
    const auto moved = TakeUniqueKeyPairs(
        before.objects, after.objects, &before_left, &after_left,
        [](const RoomDiffObject& object) {
          return std::make_tuple(object.kind, object.id, object.size);
        });
    const auto resized = TakeUniqueKeyPairs(
        before.objects, after.objects, &before_left, &after_left,
        [](const RoomDiffObject& object) {
          return std::make_tuple(object.kind, object.id, object.x, object.y,
                                 object.layer);
        });
    for (const EntityPair& pair : moved) {
      diff.objects_moved.push_back(
          {ref(before.objects, pair.before), ref(after.objects, pair.after)});
    }
    for (const EntityPair& pair : resized) {
      diff.objects_resized.push_back(
          {ref(before.objects, pair.before), ref(after.objects, pair.after)});
    }
    for (size_t index : before_left) {
      diff.objects_removed.push_back(ref(before.objects, index));
    }
    for (size_t index : after_left) {
      diff.objects_added.push_back(ref(after.objects, index));
    }

    // Draw order: the objects present in both lists must keep their relative
    // order.
    kept.insert(kept.end(), moved.begin(), moved.end());
    kept.insert(kept.end(), resized.begin(), resized.end());
    std::sort(kept.begin(), kept.end(),
              [](const EntityPair& lhs, const EntityPair& rhs) {
                return lhs.before < rhs.before;
              });
    for (size_t index = 1; index < kept.size(); ++index) {
      if (kept[index].after < kept[index - 1].after) {
        diff.object_order_changed = true;
        break;
      }
    }
  }

  // Sprites: exact matches, then a unique same sprite at a new place.
  {
    diff.sprites_before = static_cast<int>(before.sprites.size());
    diff.sprites_after = static_cast<int>(after.sprites.size());
    auto before_left = AllEntityIndices(before.sprites.size());
    auto after_left = AllEntityIndices(after.sprites.size());
    const auto ref = [](const std::vector<RoomDiffSprite>& list, size_t index) {
      return RoomDiffSpriteRef{static_cast<int>(index), list[index]};
    };
    TakeExactPairs(before.sprites, after.sprites, &before_left, &after_left,
                   SameSprite);
    const auto moved = TakeUniqueKeyPairs(
        before.sprites, after.sprites, &before_left, &after_left,
        [](const RoomDiffSprite& sprite) {
          return std::make_tuple(sprite.id, sprite.subtype, sprite.key_drop);
        });
    for (const EntityPair& pair : moved) {
      diff.sprites_moved.push_back(
          {ref(before.sprites, pair.before), ref(after.sprites, pair.after)});
    }
    for (size_t index : before_left) {
      diff.sprites_removed.push_back(ref(before.sprites, index));
    }
    for (size_t index : after_left) {
      diff.sprites_added.push_back(ref(after.sprites, index));
    }
  }

  // Doors: exact matches, then the same wall slot with a new type.
  {
    auto before_left = AllEntityIndices(before.doors.size());
    auto after_left = AllEntityIndices(after.doors.size());
    const auto ref = [](const std::vector<RoomDiffDoor>& list, size_t index) {
      return RoomDiffDoorRef{static_cast<int>(index), list[index]};
    };
    TakeExactPairs(before.doors, after.doors, &before_left, &after_left,
                   SameDoor);
    const auto changed = TakeUniqueKeyPairs(
        before.doors, after.doors, &before_left, &after_left,
        [](const RoomDiffDoor& door) {
          return std::make_tuple(door.direction, door.position);
        });
    for (const EntityPair& pair : changed) {
      diff.doors_changed.push_back(
          {ref(before.doors, pair.before), ref(after.doors, pair.after)});
    }
    for (size_t index : before_left) {
      diff.doors_removed.push_back(ref(before.doors, index));
    }
    for (size_t index : after_left) {
      diff.doors_added.push_back(ref(after.doors, index));
    }
  }

  // Header fields, in the after snapshot's field order.
  {
    std::map<std::string, int> before_values;
    for (const auto& field : before.header) {
      before_values[field.name] = field.value;
    }
    for (const auto& field : after.header) {
      const auto it = before_values.find(field.name);
      if (it != before_values.end() && it->second != field.value) {
        diff.header_changed.push_back(
            {field.name, it->second, field.value, field.hex_width});
      }
    }
  }

  // Custom collision cells. An empty snapshot list means "no overrides".
  if (!before.collision.empty() || !after.collision.empty()) {
    const auto cell = [](const std::vector<int>& cells, int offset) {
      return offset < static_cast<int>(cells.size()) ? cells[offset] : -1;
    };
    for (int offset = 0; offset < kRoomCells; ++offset) {
      const int old_value = cell(before.collision, offset);
      const int new_value = cell(after.collision, offset);
      if (old_value != new_value) {
        diff.collision_changed.push_back(
            {offset % kRoomTiles, offset / kRoomTiles, old_value, new_value});
      }
    }
  }

  return diff;
}

std::vector<std::string> RoomDiffSentences(const RoomDiffResult& diff) {
  std::vector<std::string> lines;

  for (const auto& ref : diff.objects_added) {
    lines.push_back(absl::StrFormat(
        "%s added at (%d,%d) layer %d size %s", ObjectNoun(ref.object),
        ref.object.x, ref.object.y, ref.object.layer, HexId(ref.object.size)));
  }
  for (const auto& ref : diff.objects_removed) {
    lines.push_back(absl::StrFormat(
        "%s removed from (%d,%d) layer %d size %s", ObjectNoun(ref.object),
        ref.object.x, ref.object.y, ref.object.layer, HexId(ref.object.size)));
  }
  for (const auto& change : diff.objects_moved) {
    const RoomDiffObject& from = change.before.object;
    const RoomDiffObject& to = change.after.object;
    if (from.layer != to.layer) {
      lines.push_back(absl::StrFormat(
          "%s moved from (%d,%d) layer %d to (%d,%d) layer %d", ObjectNoun(to),
          from.x, from.y, from.layer, to.x, to.y, to.layer));
    } else {
      lines.push_back(absl::StrFormat("%s moved from (%d,%d) to (%d,%d)",
                                      ObjectNoun(to), from.x, from.y, to.x,
                                      to.y));
    }
  }
  for (const auto& change : diff.objects_resized) {
    const RoomDiffObject& to = change.after.object;
    lines.push_back(absl::StrFormat(
        "%s at (%d,%d) resized from %s to %s", ObjectNoun(to), to.x, to.y,
        HexId(change.before.object.size), HexId(to.size)));
  }
  if (diff.object_order_changed) {
    lines.push_back("object draw order changed");
  }

  for (const auto& ref : diff.sprites_added) {
    lines.push_back(absl::StrFormat(
        "%s added at (%d,%d) layer %d%s", SpriteNoun(ref.sprite), ref.sprite.x,
        ref.sprite.y, ref.sprite.layer, SpriteExtras(ref.sprite)));
  }
  for (const auto& ref : diff.sprites_removed) {
    lines.push_back(absl::StrFormat("%s removed from (%d,%d) layer %d%s",
                                    SpriteNoun(ref.sprite), ref.sprite.x,
                                    ref.sprite.y, ref.sprite.layer,
                                    SpriteExtras(ref.sprite)));
  }
  for (const auto& change : diff.sprites_moved) {
    const RoomDiffSprite& from = change.before.sprite;
    const RoomDiffSprite& to = change.after.sprite;
    if (from.layer != to.layer) {
      lines.push_back(absl::StrFormat(
          "%s moved from (%d,%d) layer %d to (%d,%d) layer %d", SpriteNoun(to),
          from.x, from.y, from.layer, to.x, to.y, to.layer));
    } else {
      lines.push_back(absl::StrFormat("%s moved from (%d,%d) to (%d,%d)",
                                      SpriteNoun(to), from.x, from.y, to.x,
                                      to.y));
    }
  }

  for (const auto& ref : diff.doors_added) {
    lines.push_back(absl::StrFormat("door added on %s, type %s",
                                    DoorPlace(ref.door), DoorType(ref.door)));
  }
  for (const auto& ref : diff.doors_removed) {
    lines.push_back(absl::StrFormat("door removed from %s, type %s",
                                    DoorPlace(ref.door), DoorType(ref.door)));
  }
  for (const auto& change : diff.doors_changed) {
    lines.push_back(absl::StrFormat(
        "door on %s changed type from %s to %s", DoorPlace(change.after.door),
        DoorType(change.before.door), DoorType(change.after.door)));
  }

  for (const auto& change : diff.header_changed) {
    lines.push_back(absl::StrFormat("header %s changed from %s to %s",
                                    change.field,
                                    HexId(change.before, change.hex_width),
                                    HexId(change.after, change.hex_width)));
  }

  // Collision: one sentence per horizontal run of cells with the same change.
  for (size_t index = 0; index < diff.collision_changed.size();) {
    const RoomDiffCollisionCell& first = diff.collision_changed[index];
    int last_x = first.x;
    size_t next = index + 1;
    while (next < diff.collision_changed.size()) {
      const RoomDiffCollisionCell& cell = diff.collision_changed[next];
      if (cell.y != first.y || cell.x != last_x + 1 ||
          cell.before != first.before || cell.after != first.after) {
        break;
      }
      last_x = cell.x;
      ++next;
    }
    if (last_x == first.x) {
      lines.push_back(absl::StrFormat(
          "custom collision at (%d,%d) changed from %s to %s", first.x, first.y,
          CollisionValue(first.before), CollisionValue(first.after)));
    } else {
      lines.push_back(absl::StrFormat(
          "custom collision at (%d,%d) through (%d,%d) changed from %s to %s",
          first.x, first.y, last_x, first.y, CollisionValue(first.before),
          CollisionValue(first.after)));
    }
    index = next;
  }

  return lines;
}

std::string RoomDiffJson(const RoomDiffResult& diff) {
  return BuildRoomDiffJson(diff).dump();
}

std::string RoomDiffOverlayJson(const std::vector<RoomDiffResult>& diffs,
                                const std::vector<int>& fallback_rooms,
                                const std::string& before_label,
                                const std::string& after_label) {
  json added = Layer("added", "Added", "#4CAF50");
  json removed = Layer("removed", "Removed", "#E53935");
  json moved = Layer("moved", "Moved or resized", "#FFB300");
  json doors = Layer("doors", "Doors", "#29B6F6");
  json collision = Layer("collision", "Custom collision", "#AB47BC");

  json notes = json::array();
  std::set<int> shape_rooms;
  const auto add_shape = [&shape_rooms](json* layer, int room_id, json shape) {
    (*layer)["shapes"].push_back(std::move(shape));
    shape_rooms.insert(room_id);
  };

  for (const RoomDiffResult& diff : diffs) {
    const int room_id = diff.room_id;
    for (const auto& ref : diff.objects_added) {
      json shape = Shape(room_id, "rect", ObjectNoun(ref.object), "added");
      shape["tiles"] = BoundsRect(ref.object);
      add_shape(&added, room_id, std::move(shape));
    }
    for (const auto& ref : diff.sprites_added) {
      json shape = Shape(room_id, "marker", SpriteNoun(ref.sprite), "added");
      shape["tile"] = TilePoint(ref.sprite.x * 2, ref.sprite.y * 2);
      add_shape(&added, room_id, std::move(shape));
    }

    for (const auto& ref : diff.objects_removed) {
      json rect = Shape(room_id, "rect", ObjectNoun(ref.object), "removed");
      rect["tiles"] = BoundsRect(ref.object);
      add_shape(&removed, room_id, std::move(rect));
      json cross = Shape(room_id, "remove", "", "");
      cross["tile"] = TilePoint(ref.object.x, ref.object.y);
      add_shape(&removed, room_id, std::move(cross));
    }
    for (const auto& ref : diff.sprites_removed) {
      json cross = Shape(room_id, "remove", SpriteNoun(ref.sprite), "removed");
      cross["tile"] = TilePoint(ref.sprite.x * 2, ref.sprite.y * 2);
      add_shape(&removed, room_id, std::move(cross));
    }

    for (const auto& change : diff.objects_moved) {
      const RoomDiffObject& from = change.before.object;
      json rect = Shape(room_id, "rect", ObjectNoun(change.after.object),
                        absl::StrFormat("moved from (%d,%d)", from.x, from.y));
      rect["tiles"] = BoundsRect(change.after.object);
      add_shape(&moved, room_id, std::move(rect));
      json origin = Shape(room_id, "marker", "", "old position");
      origin["tile"] = TilePoint(from.x, from.y);
      add_shape(&moved, room_id, std::move(origin));
    }
    for (const auto& change : diff.objects_resized) {
      json rect = Shape(room_id, "rect", ObjectNoun(change.after.object),
                        absl::StrFormat("resized from %s to %s",
                                        HexId(change.before.object.size),
                                        HexId(change.after.object.size)));
      rect["tiles"] = BoundsRect(change.after.object);
      add_shape(&moved, room_id, std::move(rect));
    }
    for (const auto& change : diff.sprites_moved) {
      const RoomDiffSprite& from = change.before.sprite;
      const RoomDiffSprite& to = change.after.sprite;
      json marker =
          Shape(room_id, "marker", SpriteNoun(to),
                absl::StrFormat("moved from (%d,%d)", from.x, from.y));
      marker["tile"] = TilePoint(to.x * 2, to.y * 2);
      add_shape(&moved, room_id, std::move(marker));
      json origin = Shape(room_id, "marker", "", "old position");
      origin["tile"] = TilePoint(from.x * 2, from.y * 2);
      add_shape(&moved, room_id, std::move(origin));
    }

    for (const auto& ref : diff.doors_added) {
      json marker = Shape(room_id, "marker", "door added", DoorType(ref.door));
      marker["tile"] = TilePoint(ref.door.tile_x, ref.door.tile_y);
      add_shape(&doors, room_id, std::move(marker));
    }
    for (const auto& ref : diff.doors_removed) {
      json cross = Shape(room_id, "remove", "door removed", DoorType(ref.door));
      cross["tile"] = TilePoint(ref.door.tile_x, ref.door.tile_y);
      add_shape(&doors, room_id, std::move(cross));
    }
    for (const auto& change : diff.doors_changed) {
      json marker =
          Shape(room_id, "marker", "door type changed",
                absl::StrFormat("%s to %s", DoorType(change.before.door),
                                DoorType(change.after.door)));
      marker["tile"] =
          TilePoint(change.after.door.tile_x, change.after.door.tile_y);
      add_shape(&doors, room_id, std::move(marker));
    }

    for (const CollisionRect& rect : CollisionRects(diff.collision_changed)) {
      json shape = Shape(room_id, "rect", "collision", "changed");
      shape["tiles"] = json::array({ClampTile(rect.x0), ClampTile(rect.y0),
                                    ClampTile(rect.x1), ClampTile(rect.y1)});
      add_shape(&collision, room_id, std::move(shape));
    }

    // Changes with no place in the room go to the notes.
    for (const auto& change : diff.header_changed) {
      notes.push_back(absl::StrFormat(
          "Room %s: header %s changed from %s to %s", RoomIdText(room_id),
          change.field, HexId(change.before, change.hex_width),
          HexId(change.after, change.hex_width)));
    }
    if (diff.object_order_changed) {
      notes.push_back(absl::StrFormat("Room %s: object draw order changed",
                                      RoomIdText(room_id)));
    }
  }

  // The format needs at least one room, so a diff without shapes lists the
  // requested rooms.
  std::vector<int> listed(shape_rooms.begin(), shape_rooms.end());
  if (listed.empty()) {
    std::set<int> fallback(fallback_rooms.begin(), fallback_rooms.end());
    if (fallback.empty()) {
      fallback.insert(0);
    }
    listed.assign(fallback.begin(), fallback.end());
    notes.push_back("No placed differences found.");
  }

  json root;
  root["format"] = "yaze-dungeon-proposal-overlay";
  root["version"] = 1;
  root["title"] =
      absl::StrFormat("Room diff: %s to %s", before_label, after_label);
  root["status"] = "Read-only diff";
  root["notes"] = std::move(notes);
  root["rooms"] = json::array();
  for (int room_id : listed) {
    json room;
    room["room"] = RoomIdText(room_id);
    room["label"] = absl::StrFormat("Room %s", RoomIdText(room_id));
    root["rooms"].push_back(std::move(room));
  }
  root["layers"] = json::array();
  root["layers"].push_back(std::move(added));
  root["layers"].push_back(std::move(removed));
  root["layers"].push_back(std::move(moved));
  root["layers"].push_back(std::move(doors));
  root["layers"].push_back(std::move(collision));
  return root.dump(2);
}

RoomDiffSnapshot MakeRoomDiffSnapshot(const zelda3::Room& room, int room_id,
                                      bool with_bounds) {
  RoomDiffSnapshot snapshot;
  snapshot.room_id = room_id;

  for (const auto& object : room.GetTileObjects()) {
    RoomDiffObject entry;
    const auto options = object.options();
    if ((options & zelda3::ObjectOption::Torch) !=
        zelda3::ObjectOption::Nothing) {
      entry.kind = "torch";
    } else if ((options & zelda3::ObjectOption::Block) !=
               zelda3::ObjectOption::Nothing) {
      entry.kind = "block";
    }
    entry.id = static_cast<int>(object.id_) & 0xFFFF;
    entry.x = object.x();
    entry.y = object.y();
    entry.size = object.size();
    entry.layer = object.GetLayerValue();
    if (with_bounds) {
      if (entry.kind == "object") {
        const auto [bounds_x, bounds_y, bounds_w, bounds_h] =
            zelda3::DimensionService::Get().GetHitTestBounds(object);
        entry.bounds_x = bounds_x;
        entry.bounds_y = bounds_y;
        entry.bounds_w = bounds_w;
        entry.bounds_h = bounds_h;
      } else {
        // Torches and push blocks are 16x16 pixels.
        entry.bounds_x = entry.x;
        entry.bounds_y = entry.y;
        entry.bounds_w = 2;
        entry.bounds_h = 2;
      }
    }
    snapshot.objects.push_back(std::move(entry));
  }

  for (const auto& sprite : room.GetSprites()) {
    RoomDiffSprite entry;
    entry.id = static_cast<int>(sprite.id());
    entry.x = static_cast<int>(sprite.x());
    entry.y = static_cast<int>(sprite.y());
    entry.subtype = static_cast<int>(sprite.subtype());
    entry.layer = static_cast<int>(sprite.layer());
    entry.key_drop = static_cast<int>(sprite.key_drop());
    entry.name = zelda3::ResolveSpriteLabel(entry.id).name;
    snapshot.sprites.push_back(std::move(entry));
  }

  for (const auto& door : room.GetDoors()) {
    RoomDiffDoor entry;
    entry.position = door.position;
    entry.direction = static_cast<int>(door.direction);
    entry.type = static_cast<int>(door.type);
    const auto [tile_x, tile_y] = door.GetTileCoords();
    entry.tile_x = tile_x;
    entry.tile_y = tile_y;
    entry.type_name = std::string(door.GetTypeName());
    entry.direction_name =
        absl::AsciiStrToLower(std::string(door.GetDirectionName()));
    snapshot.doors.push_back(std::move(entry));
  }

  const auto add_field = [&snapshot](const std::string& name, int value,
                                     int hex_width = 2) {
    snapshot.header.push_back({name, value, hex_width});
  };
  add_field("is_dark", room.IsDark() ? 1 : 0, 1);
  add_field("bg2", static_cast<int>(room.bg2()));
  add_field("collision", static_cast<int>(room.collision()));
  add_field("layer_merging", static_cast<int>(room.layer_merging().ID));
  add_field("layer2_mode", room.layer2_mode());
  add_field("palette", room.palette());
  add_field("blockset", room.blockset());
  add_field("spriteset", room.spriteset());
  add_field("effect", static_cast<int>(room.effect()));
  add_field("tag1", static_cast<int>(room.tag1()));
  add_field("tag2", static_cast<int>(room.tag2()));
  for (int index = 0; index < 4; ++index) {
    add_field(absl::StrFormat("staircase%d_plane", index + 1),
              room.staircase_plane(index));
  }
  for (int index = 0; index < 4; ++index) {
    add_field(absl::StrFormat("staircase%d_room", index + 1),
              room.staircase_room(index));
  }
  add_field("holewarp", room.holewarp());
  add_field("message_id", room.message_id(), 4);
  add_field("floor1", room.floor1());
  add_field("floor2", room.floor2());
  add_field("layout_id", room.layout_id());

  if (room.has_custom_collision()) {
    const auto& map = room.custom_collision();
    snapshot.collision.assign(kRoomCells, -1);
    for (int offset = 0; offset < kRoomCells; ++offset) {
      if (map.HasOverride(static_cast<size_t>(offset))) {
        snapshot.collision[offset] = map.tiles[offset];
      }
    }
  }

  return snapshot;
}

absl::StatusOr<RoomDiffSnapshot> LoadRoomDiffSnapshot(Rom* rom, int room_id,
                                                      bool with_bounds) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  if (room_id < 0 || room_id >= zelda3::kNumberOfRooms) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room ID out of range: 0x%X", room_id));
  }
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
  room.LoadObjects();
  // LoadObjects reads the object stream, doors and custom collision. Torches
  // and push blocks live in their own tables.
  room.LoadTorches();
  room.LoadBlocks();
  room.LoadSprites();
  return MakeRoomDiffSnapshot(room, room_id, with_bounds);
}

absl::Status DungeonRoomDiffCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (!parser.GetString("baseline").has_value()) {
    return absl::InvalidArgumentError("Missing required --baseline argument");
  }
  const int selectors = (parser.GetString("room").has_value() ? 1 : 0) +
                        (parser.GetString("rooms").has_value() ? 1 : 0) +
                        (parser.HasFlag("all") ? 1 : 0);
  if (selectors != 1) {
    return absl::InvalidArgumentError(
        "Pass exactly one of --room <hex id>, --rooms <hex id,...> or --all");
  }
  return absl::OkStatus();
}

absl::Status DungeonRoomDiffCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(LoadDungeonSpriteRegistryArg(parser));

  const std::string baseline_path = parser.GetString("baseline").value_or("");
  Rom baseline;
  RETURN_IF_ERROR(baseline.LoadFromFile(baseline_path));
  if (rom::EnvRequestsExperimentalPageTile16()) {
    baseline.EnableExperimentalPageTile16();
  }

  const bool all = parser.HasFlag("all");
  const bool single = parser.GetString("room").has_value();
  std::vector<int> room_ids;
  if (all) {
    for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
      room_ids.push_back(room_id);
    }
  } else if (single) {
    int room_id = 0;
    RETURN_IF_ERROR(ParseRoomId(*parser.GetString("room"), &room_id));
    room_ids.push_back(room_id);
  } else {
    const std::string list = parser.GetString("rooms").value_or("");
    for (absl::string_view part :
         absl::StrSplit(list, ',', absl::SkipWhitespace())) {
      int room_id = 0;
      RETURN_IF_ERROR(
          ParseRoomId(std::string(absl::StripAsciiWhitespace(part)), &room_id));
      if (std::find(room_ids.begin(), room_ids.end(), room_id) ==
          room_ids.end()) {
        room_ids.push_back(room_id);
      }
    }
    if (room_ids.empty()) {
      return absl::InvalidArgumentError("--rooms needs at least one room ID");
    }
    std::sort(room_ids.begin(), room_ids.end());
  }

  const auto overlay_path = parser.GetString("emit-overlay");
  const bool with_bounds = overlay_path.has_value();

  std::vector<RoomDiffResult> diffs;
  diffs.reserve(room_ids.size());
  for (int room_id : room_ids) {
    ASSIGN_OR_RETURN(const RoomDiffSnapshot before,
                     LoadRoomDiffSnapshot(&baseline, room_id, with_bounds));
    ASSIGN_OR_RETURN(const RoomDiffSnapshot after,
                     LoadRoomDiffSnapshot(rom, room_id, with_bounds));
    diffs.push_back(DiffRoomSnapshots(before, after));
  }

  int overlay_shapes = 0;
  if (overlay_path.has_value()) {
    if (overlay_path->empty()) {
      return absl::InvalidArgumentError("--emit-overlay needs a file path");
    }
    const std::string before_label =
        std::filesystem::path(baseline_path).filename().string();
    const std::string after_label =
        std::filesystem::path(rom->filename()).filename().string();
    const std::string overlay =
        RoomDiffOverlayJson(diffs, all ? std::vector<int>{} : room_ids,
                            before_label.empty() ? "baseline" : before_label,
                            after_label.empty() ? "rom" : after_label);
    const json parsed_overlay = json::parse(overlay);
    for (const auto& layer : parsed_overlay["layers"]) {
      overlay_shapes += static_cast<int>(layer["shapes"].size());
    }
    std::ofstream file(std::filesystem::path(*overlay_path),
                       std::ios::binary | std::ios::trunc);
    if (!file) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot write overlay file: %s", *overlay_path));
    }
    file << overlay << "\n";
    file.close();
    if (!file) {
      return absl::DataLossError(absl::StrFormat(
          "Failed while writing overlay file: %s", *overlay_path));
    }
  }

  std::vector<std::string> changed_ids;
  for (const RoomDiffResult& diff : diffs) {
    if (diff.HasChanges()) {
      changed_ids.push_back(RoomIdText(diff.room_id));
    }
  }

  if (formatter.IsJson()) {
    json report;
    report["baseline"] = baseline_path;
    report["mode"] = all ? "all" : (single ? "room" : "rooms");
    report["units"] =
        "object, door and collision x/y are 8px room tiles (0-63); sprite "
        "x/y are 16px cells, tile_x/tile_y the same place in 8px tiles";
    report["compared"] = diffs.size();
    report["changed_rooms"] = changed_ids;
    if (all) {
      report["details"] = json::array();
      for (const RoomDiffResult& diff : diffs) {
        if (!diff.HasChanges()) {
          continue;
        }
        json entry;
        entry["room"] = RoomIdText(diff.room_id);
        entry["categories"] = diff.ChangedCategories();
        report["details"].push_back(std::move(entry));
      }
    } else {
      report["rooms"] = json::array();
      for (const RoomDiffResult& diff : diffs) {
        report["rooms"].push_back(BuildRoomDiffJson(diff));
      }
    }
    if (overlay_path.has_value()) {
      report["overlay_path"] = *overlay_path;
      report["overlay_shapes"] = overlay_shapes;
    }
    for (auto it = report.begin(); it != report.end(); ++it) {
      formatter.AddRawJsonField(it.key(), it.value().dump());
    }
    return absl::OkStatus();
  }

  std::string text;
  if (all) {
    // Only the ids that differ, one per line.
    for (const std::string& id : changed_ids) {
      absl::StrAppend(&text, id, "\n");
    }
  } else {
    for (const RoomDiffResult& diff : diffs) {
      const std::string prefix =
          single ? std::string()
                 : absl::StrFormat("room %s: ", RoomIdText(diff.room_id));
      const std::vector<std::string> lines = RoomDiffSentences(diff);
      if (lines.empty()) {
        absl::StrAppend(&text, "room ", RoomIdText(diff.room_id),
                        ": no changes\n");
        continue;
      }
      for (const std::string& line : lines) {
        absl::StrAppend(&text, prefix, line, "\n");
      }
    }
  }
  if (overlay_path.has_value()) {
    absl::StrAppend(&text, "overlay written to ", *overlay_path, " (",
                    overlay_shapes, " shapes)\n");
  }
  formatter.AddRawText(text);
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
