#include "cli/handlers/game/dungeon_tile8_trace.h"

#include <algorithm>
#include <array>
#include <tuple>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/gfx/render/background_buffer.h"
#include "rom/rom.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_pattern.h"

namespace yaze::cli::handlers {
namespace {

class ActivatedState final : public zelda3::DungeonState {
 public:
  bool IsChestOpen(int, int) const override { return true; }
  bool IsBigChestOpen() const override { return true; }
  bool IsDoorOpen(int, int) const override { return true; }
  bool IsDoorSwitchActive(int) const override { return true; }
  bool IsWaterFaceActive(int) const override { return true; }
  bool IsDamFloodgateOpen(int) const override { return true; }
  bool IsWallMoved(int) const override { return true; }
  bool IsFloorBombable(int) const override { return true; }
  bool IsRupeeFloorCleared(int) const override { return true; }
  bool IsBossShellCleared(int) const override { return true; }
  bool IsCrystalSwitchBlue() const override { return false; }
};

void AddLampReferences(const Rom& rom, DungeonTile8Trace& out) {
  const auto& bytes = rom.vector();
  // Object_LanternLayer ($01:9DE5) copies four rectangular components to
  // $7E4000. Only decode its operands when the native loop is recognizable.
  constexpr std::array<uint8_t, 7> read_write = {0xB9, 0x52, 0x9B, 0x9F,
                                                 0x00, 0x40, 0x7E};
  if (bytes.size() <= 0x9E1A ||
      !std::equal(read_write.begin(), read_write.end(),
                  bytes.begin() + 0x9E14)) {
    out.unsupported.push_back("Unrecognized lamp tilemap routine at $01:9DE5");
    return;
  }
  for (int operand : {0x9DE5, 0x9DEE, 0x9DF7, 0x9E00}) {
    if (bytes[operand] != 0xA0) {
      out.unsupported.push_back("Unrecognized lamp component table operand");
      return;
    }
    int addr =
        zelda3::kTileAddress + bytes[operand + 1] + (bytes[operand + 2] << 8);
    if (static_cast<size_t>(addr + 12 * 12 * 2) > bytes.size()) {
      out.unsupported.push_back("Lamp component tilemap is outside ROM");
      return;
    }
    for (int i = 0; i < 144; ++i) {
      int word = bytes[addr + 2 * i] | (bytes[addr + 2 * i + 1] << 8);
      out.references.push_back({word & 1023, 0xFAA, "engine_mask", "lamp_cone",
                                -1, "Directional lamp cone", (word >> 10) & 7});
    }
  }
}

// The resizable $57..$5A objects share one drawer. Its table has one entry
// per track shape; length only repeats the same four tile words.
bool AddCompiledTrack(const Rom& rom, int id, int placement,
                      DungeonTile8Trace& out) {
  const auto& b = rom.vector();
  auto word = [&](size_t i) {
    return b[i] | (b[i + 1] << 8);
  };
  const size_t entry = 0x8200 + 2 * id;
  if (entry + 2 > b.size())
    return false;
  const size_t trampoline = word(entry);
  if (trampoline < 0x8000 || trampoline + 5 > b.size() ||
      b[trampoline] != 0x22 || b[trampoline + 4] != 0x60 ||
      word(trampoline + 1) < 0x8000)
    return false;
  const size_t bank = (b[trampoline + 3] & 0x7F) * 0x8000;
  const size_t start = bank + (word(trampoline + 1) & 0x7FFF);
  constexpr std::array<uint8_t, 9> select = {0xA5, 0x04, 0x38, 0xE9, 0x57,
                                             0x00, 0xC9, 0x04, 0x00};
  if (bank + 0x8000 > b.size() || start + 256 > bank + 0x8000 ||
      !std::equal(select.begin(), select.end(), b.begin() + start + 23))
    return false;
  // Match each LDA .Tiles+n,X / STA [$BF],Y in the horizontal row pair.
  std::array<int, 4> operands{};
  size_t n = 0;
  for (size_t at = start + 33; at + 4 < start + 160 && n < 4; ++at)
    if (b[at] == 0xBD && b[at + 3] == 0x97 && b[at + 4] == 0xBF)
      operands[n++] = word(at + 1);
  if (n != 4 || operands[0] < 0x8000 || operands[1] != operands[0] + 2 ||
      operands[2] != operands[0] + 4 || operands[3] != operands[0] + 6)
    return false;
  const size_t at = bank + (operands[0] & 0x7FFF) + (id - 0x57) * 8;
  if (at + 8 > bank + 0x8000)
    return false;
  for (size_t i = at; i < at + 8; i += 2) {
    int w = word(i);
    out.references.push_back({w & 1023, id, "rail", "compiled_object",
                              placement,
                              zelda3::IsResizableHorizontalMinecartTrack(id)
                                  ? "Horizontal minecart track"
                                  : "Vertical minecart track",
                              (w >> 10) & 7});
  }
  return true;
}

// Trace the fixed Oracle custom-object slot by following its actually bound
// dispatch and segment-stream operands. The assembler can relocate either
// table. A source sheet or a matching-looking default object is insufficient.
bool AddCompiledStamp(const Rom& rom, const zelda3::RoomObject& obj,
                      const std::string& role, const std::string& name,
                      int index, DungeonTile8Trace& out) {
  const auto& b = rom.vector();
  auto word = [&](size_t i) {
    return b[i] | (b[i + 1] << 8);
  };
  const size_t entry = 0x8200 + 2 * obj.id_;
  if (entry + 2 > b.size())
    return false;
  const size_t trampoline = word(entry);
  if (trampoline < 0x8000 || trampoline + 5 > b.size() ||
      b[trampoline] != 0x22 || b[trampoline + 4] != 0x60 ||
      word(trampoline + 1) < 0x8000)
    return false;
  const size_t bank = (b[trampoline + 3] & 0x7F) * 0x8000;
  const size_t start = bank + (word(trampoline + 1) & 0x7FFF);
  if (bank + 0x8000 > b.size() || start + 80 > bank + 0x8000)
    return false;
  constexpr std::array<uint8_t, 21> prefix = {
      0x8B, 0x4B, 0xAB, 0xDA, 0x64, 0x03, 0xA5, 0x00, 0x48, 0xA5, 0x02,
      0x48, 0xA5, 0xB2, 0x0A, 0x0A, 0x05, 0xB4, 0x0A, 0xAA, 0xBD};
  if (!std::equal(prefix.begin(), prefix.end(), b.begin() + start) ||
      b[start + 23] != 0xAA || b[start + 24] != 0xBD || b[start + 27] != 0xD0 ||
      b[start + 36] != 0xBD || word(start + 37) != word(start + 25))
    return false;
  const int offsets = word(start + 21), data = word(start + 25);
  if (offsets < 0x8000 || data <= offsets || (data - offsets) % 2 ||
      (data - offsets) > 32 || obj.size_ >= (data - offsets) / 2)
    return false;
  const size_t table = bank + (offsets & 0x7FFF);
  size_t frame = bank + (data & 0x7FFF) + word(table + 2 * obj.size_);
  const size_t limit = bank + 0x8000;
  std::vector<DungeonTile8Reference> refs;
  while (frame + 2 <= limit) {
    const int header = word(frame);
    frame += 2;
    if (!header) {
      out.references.insert(out.references.end(), refs.begin(), refs.end());
      return true;
    }
    const int count = header & 31;
    if (!count || frame + 2 * count > limit || refs.size() > 4096)
      return false;
    for (int k = 0; k < count; ++k, frame += 2) {
      int w = zelda3::CustomObjectRuntimeTileWord(obj.id_, word(frame));
      if (w)
        refs.push_back({w & 1023, obj.id_, role, "compiled_object", index, name,
                        (w >> 10) & 7});
    }
  }
  return false;
}

// Oracle's $6E dispatch selects either visual frame for the same placement.
// Follow the bound bank-$01 JSL and the two table operands in its 16-bit
// drawer. Validating the 2x2 record before use also rejects older, unrelated
// prison-table hooks which happen to occupy this object ID.
bool AddRubbleFrames(const Rom& rom, int index, DungeonTile8Trace& out) {
  const auto& b = rom.vector();
  auto word = [&](size_t i) {
    return b[i] | (b[i + 1] << 8);
  };
  if (b.size() <= 0xB30F || word(0x82DC) != 0xB30B || b[0xB30B] != 0x22 ||
      b[0xB30F] != 0x60 || word(0xB30C) < 0x8000)
    return false;
  const size_t bank = (b[0xB30E] & 0x7F) * 0x8000;
  if (bank + 0x8000 > b.size())
    return false;
  size_t start = bank + (word(0xB30C) & 0x7FFF);
  constexpr std::array<uint8_t, 13> prefix = {0x8B, 0x4B, 0xAB, 0xDA, 0xA5,
                                              0xB2, 0x0A, 0x0A, 0x05, 0xB4,
                                              0xC9, 0x02, 0x00};
  if (start + 96 > bank + 0x8000 ||
      !std::equal(prefix.begin(), prefix.end(), b.begin() + start) ||
      b[start + 15] != 0xC9 || word(start + 16) != 4 || b[start + 20] != 0x22 ||
      b[start + 26] != 0x80)
    return false;
  size_t draw = start + 28 + static_cast<int8_t>(b[start + 27]);
  constexpr std::array<uint8_t, 11> draw_prefix = {
      0x0A, 0xAA, 0x64, 0x03, 0xA5, 0x00, 0x48, 0xA5, 0x02, 0x48, 0xBD};
  if (draw < start || draw + 20 >= bank + 0x8000 ||
      !std::equal(draw_prefix.begin(), draw_prefix.end(), b.begin() + draw) ||
      b[draw + 13] != 0xAA || b[draw + 14] != 0xBD || b[draw + 17] != 0xD0 ||
      word(draw + 11) < 0x8000 || word(draw + 15) != word(draw + 11) + 8)
    return false;
  size_t table = bank + (word(draw + 11) & 0x7FFF);
  if (table + 8 > bank + 0x8000)
    return false;
  std::vector<DungeonTile8Reference> references;
  for (int subtype : {2, 3}) {
    size_t frame = table + 8 + word(table + 2 * subtype);
    if (frame + 14 > bank + 0x8000 || word(frame) != 0x8002 ||
        word(frame + 6) != 2 || word(frame + 12) != 0)
      return false;
    for (int at : {2, 4, 8, 10}) {
      int value = word(frame + at);
      if (value)
        references.push_back(
            {value & 1023, 0x6E, "solid", "compiled_object", index,
             subtype == 2 ? "Loose rubble (intact)" : "Loose rubble (cracked)",
             (value >> 10) & 7});
    }
  }
  out.references.insert(out.references.end(), references.begin(),
                        references.end());
  return true;
}

auto ReferenceKey(const DungeonTile8Reference& ref) {
  return std::tie(ref.character, ref.object_id, ref.role, ref.source,
                  ref.placement_index, ref.name, ref.palette);
}

}  // namespace

absl::StatusOr<DungeonTile8Trace> TraceDungeonTile8Room(
    Rom& rom, const zelda3::Room& room, bool oracle_project) {
  DungeonTile8Trace out;
  const bool oracle = oracle_project ||
                      zelda3::Oosr2RoomInspection::HasDescriptor(rom.vector());
  zelda3::ObjectDrawer drawer(&rom, room.id(), room.get_gfx_buffer().data());
  drawer.SetRoomFloorGraphics(room.floor1(), room.floor2());
  gfx::BackgroundBuffer bg1, bg2;
  gfx::PaletteGroup palettes;
  std::vector<zelda3::ObjectDrawer::TileTrace> tiles;
  drawer.SetTraceCollector(&tiles, true);
  ActivatedState active;
  const std::array<const zelda3::DungeonState*, 2> states = {nullptr, &active};

  // Record the selected floor words separately. An empty room can still
  // reference two complete floor patterns before its first object draws.
  const std::array<int, 2> floors = {room.floor1(), room.floor2()};
  for (int i = 0; i < 2; ++i) {
    auto pattern = gfx::DecodeDungeonFloorTilePattern(
        rom.vector(), zelda3::kTileAddress, zelda3::kTileAddressFloor,
        floors[i]);
    if (!pattern)
      return absl::DataLossError("Dungeon floor pattern exceeds ROM");
    for (const auto& tile : *pattern)
      out.references.push_back({tile.id_, -1, "floor", "room_floor", i,
                                absl::StrFormat("Floor %d", i + 1),
                                tile.palette_});
  }

  // Vanilla's normal tilemap-clear entry loads a blank word for BG1/BG2.
  // Read its actual operand, permitting a hack to move the blank character.
  const auto& bytes = rom.vector();
  if (bytes.size() > 0x0356 && bytes[0x0352] == 0xA9 && bytes[0x0355] == 0x85 &&
      bytes[0x0356] == 0x00) {
    const int word = bytes[0x0353] | (bytes[0x0354] << 8);
    out.references.push_back({word & 1023, -1, "engine_mask", "tilemap_clear",
                              -1, "Tilemap clear fill", (word >> 10) & 7});
  } else {
    out.unsupported.push_back("Unrecognized normal tilemap-clear routine");
  }

  auto capture = [&](const auto& trace, int id, const std::string& role,
                     const std::string& source, int index,
                     const std::string& name) {
    for (const auto& tile : trace)
      out.references.push_back(
          {tile.tile_id, id, role, source, index, name, (tile.flags >> 3) & 7});
  };

  bool lamp = room.IsDark();
  auto draw_objects = [&](const std::vector<zelda3::RoomObject>& objects,
                          const char* source) -> absl::Status {
    for (size_t i = 0; i < objects.size(); ++i) {
      auto obj = objects[i];
      obj.SetRom(&rom);
      lamp |= obj.id_ == 0xFAA;
      if (!obj.is_expanded_ && oracle && obj.id_ == 0x6E &&
          (obj.size_ == 2 || obj.size_ == 3)) {
        if (!AddRubbleFrames(rom, static_cast<int>(i), out))
          out.unsupported.push_back(absl::StrFormat(
              "Unresolved $6E:%d rubble graphics at placement %d", obj.size_,
              i));
        continue;
      }
      const auto description = zelda3::DescribePatternObject(obj, oracle);
      const std::string name =
          description.ok() ? description->name : zelda3::GetObjectName(obj.id_);
      std::string role = description.ok() ? description->role : "unknown";
      if (role == "cart-rail" || role == "cart-stop")
        role = "rail";
      if (role == "ornament" || (oracle && obj.id_ == 0x31 && obj.size_ == 13))
        role = "decal";
      if (role == "other" || role == "oracle-prop")
        role = "unknown";
      // Repeated and standing statues use the native $27 collision glyphs.
      // The back-facing and fairy fixtures also occupy solid cells.
      if (obj.id_ == 0x38 || obj.id_ == 0x11D || obj.id_ == 0x122 ||
          obj.id_ == 0x124)
        role = "solid";
      if (obj.id_ == 0xFAA)
        role = "engine_mask";
      const int id = obj.is_expanded_ ? obj.expanded_id_ : obj.id_;
      if (oracle && !obj.is_expanded_ &&
          zelda3::IsResizableMinecartTrackObject(id) &&
          AddCompiledTrack(rom, id, static_cast<int>(i), out))
        continue;
      if (oracle && !obj.is_expanded_ &&
          (id == 0x31 || id == 0x32 || id == 0x54) &&
          AddCompiledStamp(rom, obj, role, name, static_cast<int>(i), out))
        continue;
      tiles.clear();
      for (auto state : states) {
        auto status = drawer.DrawObject(obj, bg1, bg2, palettes, state);
        if (!status.ok())
          return status;
      }
      if (tiles.empty()) {
        if (zelda3::DrawRoutineRegistry::Get().GetRoutineIdForObject(obj.id_) !=
                zelda3::DrawRoutineIds::kNothing ||
            obj.is_expanded_ ||
            (oracle && (zelda3::IsResizableMinecartTrackObject(obj.id_) ||
                        obj.id_ == 0x31 || obj.id_ == 0x32 || obj.id_ == 0x54 ||
                        obj.id_ == 0x6E))) {
          out.unsupported.push_back(absl::StrFormat(
              "%s placement %d object $%03X size %d emitted no trace", source,
              i, id, obj.size_));
        }
      } else {
        capture(tiles, id, role, source, static_cast<int>(i), name);
      }
    }
    return absl::OkStatus();
  };

  zelda3::RoomLayout layout(&rom);
  auto status = layout.LoadLayout(room.layout_id());
  if (!status.ok())
    return status;
  status = draw_objects(layout.GetObjects(), "fixed_layout");
  if (!status.ok())
    return status;
  status = draw_objects(room.GetTileObjects(), "room_object");
  if (!status.ok())
    return status;

  for (size_t i = 0; i < room.GetDoors().size(); ++i) {
    const auto& door = room.GetDoors()[i];
    zelda3::ObjectDrawer::DoorDef def{door.type, door.direction, door.position};
    tiles.clear();
    for (auto state : states)
      drawer.DrawDoor(def, static_cast<int>(i), bg1, bg2, state);
    if (tiles.empty() &&
        !zelda3::IsNonvisualDoorMarker(door.type, door.direction) &&
        door.type != zelda3::DoorType::UnusedCaveExit) {
      out.unsupported.push_back(
          absl::StrFormat("Door %d type $%02X has no traced tiles", i,
                          static_cast<int>(door.type)));
    }
    capture(tiles, static_cast<int>(door.type), "door", "room_door",
            static_cast<int>(i),
            std::string(zelda3::GetDoorTypeName(door.type)));
  }

  if (lamp)
    AddLampReferences(rom, out);
  std::sort(out.references.begin(), out.references.end(),
            [](const auto& a, const auto& b) {
              return ReferenceKey(a) < ReferenceKey(b);
            });
  out.references.erase(std::unique(out.references.begin(), out.references.end(),
                                   [](const auto& a, const auto& b) {
                                     return ReferenceKey(a) == ReferenceKey(b);
                                   }),
                       out.references.end());
  return out;
}
}  // namespace yaze::cli::handlers
