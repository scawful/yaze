#include "zelda3/dungeon/dungeon_room_diagnostics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <system_error>
#include <unordered_map>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/pit_damage_table.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze::zelda3 {
namespace {

using ordered_json = nlohmann::ordered_json;

bool IsPitObjectId(int16_t id) {
  // 0x0A4 = Floor Pit, 0x0C2 = Large Pit / Layer-2 Pit.
  return id == 0x0A4 || id == 0x0C2;
}

std::optional<int> ParseRoomIdJson(const ordered_json& value,
                                   bool* saw_0x_prefix = nullptr) {
  if (value.is_number_integer()) {
    const int64_t n = value.get<int64_t>();
    if (n >= 0 && n < kMaxNumberOfRooms) {
      return static_cast<int>(n);
    }
    return std::nullopt;
  }
  if (!value.is_string()) {
    return std::nullopt;
  }
  std::string text = std::string(
      absl::StripAsciiWhitespace(value.get_ref<const std::string&>()));
  if (text.empty()) {
    return std::nullopt;
  }
  std::string hex = text;
  if (text.size() >= 2 && text[0] == '0' &&
      (text[1] == 'x' || text[1] == 'X')) {
    if (saw_0x_prefix != nullptr) {
      *saw_0x_prefix = true;
    }
    hex = text.substr(2);
  } else if (text[0] == '$') {
    hex = text.substr(1);
  } else {
    if (saw_0x_prefix != nullptr) {
      *saw_0x_prefix = false;
    }
  }
  if (hex.empty()) {
    return std::nullopt;
  }
  for (char c : hex) {
    if (!std::isxdigit(static_cast<unsigned char>(c))) {
      return std::nullopt;
    }
  }
  try {
    size_t used = 0;
    const long long parsed = std::stoll(hex, &used, 16);
    if (used != hex.size() || parsed < 0 || parsed >= kMaxNumberOfRooms) {
      return std::nullopt;
    }
    return static_cast<int>(parsed);
  } catch (...) {
    return std::nullopt;
  }
}

std::filesystem::path MakeTempPath(const std::filesystem::path& target) {
  static std::atomic<uint64_t> seq{0};
  const uint64_t id = seq.fetch_add(1, std::memory_order_relaxed);
  return target.parent_path() /
         (target.filename().string() + ".yaze-tmp." + std::to_string(id));
}

absl::Status AtomicWriteString(const std::filesystem::path& path,
                               std::string_view contents) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          absl::StrFormat("Could not create directory '%s': %s",
                          path.parent_path().string(), ec.message()));
    }
  }
  const std::filesystem::path tmp = MakeTempPath(path);
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::InternalError(
          absl::StrFormat("Could not open temp file '%s'", tmp.string()));
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.flush();
    if (!out) {
      out.close();
      std::filesystem::remove(tmp, ec);
      return absl::InternalError(
          absl::StrFormat("Failed writing temp file '%s'", tmp.string()));
    }
  }
#if defined(_WIN32)
  if (!MoveFileExW(tmp.c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(tmp, ec);
    return absl::InternalError(
        absl::StrFormat("Failed to replace '%s'", path.string()));
  }
#else
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return absl::InternalError(absl::StrFormat("Failed to replace '%s': %s",
                                               path.string(), ec.message()));
  }
#endif
  return absl::OkStatus();
}

bool IsStairSlotUse(RoomStairSlotUse use) {
  return use == RoomStairSlotUse::kUnknown || use == RoomStairSlotUse::kStair ||
         use == RoomStairSlotUse::kStairEstimated;
}

bool RoomHasHeaderTarget(const Room* candidate, int target_room_id) {
  if (candidate == nullptr) {
    return false;
  }
  for (int i = 0; i < 4; ++i) {
    if (candidate->staircase_room(i) != 0 &&
        candidate->staircase_destination_room(i) == target_room_id) {
      return true;
    }
  }
  return false;
}

bool RoomPointsTo(const Room* candidate, int target_room_id,
                  const RoomStairSlotUses* candidate_uses) {
  if (candidate == nullptr) {
    return false;
  }
  for (int i = 0; i < 4; ++i) {
    if (candidate->staircase_room(i) == 0 ||
        candidate->staircase_destination_room(i) != target_room_id) {
      continue;
    }
    if (candidate_uses != nullptr &&
        !IsStairSlotUse((*candidate_uses)[static_cast<size_t>(i)])) {
      continue;
    }
    return true;
  }
  return false;
}

bool HasUnclassifiedIncomingRoom(
    const std::vector<UnclassifiedIncomingRoom>& rooms, int room_id) {
  const auto it =
      std::lower_bound(rooms.begin(), rooms.end(), room_id,
                       [](const UnclassifiedIncomingRoom& entry, int target) {
                         return entry.room_id < target;
                       });
  return it != rooms.end() && it->room_id == room_id;
}

std::string FormatRoomIdList(const std::vector<int>& room_ids) {
  std::string out;
  for (size_t i = 0; i < room_ids.size(); ++i) {
    if (i > 0) {
      absl::StrAppend(&out, ", ");
    }
    absl::StrAppend(&out, absl::StrFormat("$%03X", room_ids[i]));
  }
  return out;
}

// The CLI supplies a project resolver only for ROMs without compiled kits.
// A native room already carries its selected preview or source fallback.
absl::StatusOr<std::optional<CompiledWallProfile>> ResolveReviewProfile(
    Rom& rom, const Room& room, const ProjectWallKitResolver* project_kits) {
  return project_kits && project_kits->HasRoom(room.id())
             ? project_kits->ResolveForRoom(room.id(), rom)
             : room.ResolveActiveWallProfile();
}

// Traces a room's objects one at a time without drawing pixels, the way the
// design review does.
class RoomObjectTracer {
 public:
  RoomObjectTracer(Rom& rom, const Room& room,
                   const std::optional<CompiledWallProfile>& profile)
      : room_(room), drawer_(&rom, room.id()) {
    drawer_.SetCompiledWallProfileOverride(profile);
    drawer_.SetRoomFloorGraphics(room.floor1(), room.floor2());
    drawer_.SetRoomTag2(static_cast<int>(room.tag2()));
    drawer_.SetTraceCollector(&writes_, /*trace_only=*/true);
  }
  RoomObjectTracer(const RoomObjectTracer&) = delete;
  RoomObjectTracer& operator=(const RoomObjectTracer&) = delete;

  absl::Status Trace(const RoomObject& obj) {
    RoomObject placed = obj;
    placed.layer_ = MapRoomObjectListIndexToDrawLayer(obj.GetLayerValue());
    writes_.clear();
    return drawer_.DrawObject(placed, bg1_, bg2_, palette_,
                              room_.GetDungeonState());
  }
  const std::vector<ObjectDrawer::TileTrace>& writes() const { return writes_; }

 private:
  const Room& room_;
  std::vector<ObjectDrawer::TileTrace> writes_;
  gfx::BackgroundBuffer bg1_{512, 512}, bg2_{512, 512};
  gfx::PaletteGroup palette_;
  ObjectDrawer drawer_;
};

// Cells of the 64x64 room, one bit each.
using RoomCells =
    std::bitset<DrawContext::kMaxTilesX * DrawContext::kMaxTilesY>;

size_t CellIndex(int x, int y) {
  return static_cast<size_t>(y * DrawContext::kMaxTilesX + x);
}

size_t FirstCell(const RoomCells& cells) {
  size_t cell = 0;
  while (cell < cells.size() && !cells.test(cell))
    ++cell;
  return cell;
}

bool TraceInRoom(const ObjectDrawer::TileTrace& w) {
  return w.x_tile >= 0 && w.x_tile < DrawContext::kMaxTilesX && w.y_tile >= 0 &&
         w.y_tile < DrawContext::kMaxTilesY;
}

// The cells a stair drew on one BG. A framed wall kit draws more of them than
// the plain 4x3 stair does.
struct StairTiles {
  size_t stair;
  int bg;
  RoomCells cells;
};

void RecordStairTiles(size_t i,
                      const std::vector<ObjectDrawer::TileTrace>& writes,
                      std::vector<StairTiles>& stairs) {
  for (int bg : {0, 1}) {
    StairTiles stair{i, bg, {}};
    for (const auto& w : writes)
      if (w.layer == bg && TraceInRoom(w))
        stair.cells.set(CellIndex(w.x_tile, w.y_tile));
    if (stair.cells.any())
      stairs.push_back(stair);
  }
}

void ReviewStairWrites(size_t i, const RoomObject& obj,
                       const std::vector<ObjectDrawer::TileTrace>& writes,
                       const std::vector<StairTiles>& stairs,
                       std::vector<RoomConstructionFinding>& findings) {
  for (const auto& stair : stairs) {
    RoomCells hits;
    for (const auto& w : writes)
      if (w.layer == stair.bg && TraceInRoom(w))
        hits.set(CellIndex(w.x_tile, w.y_tile));
    hits &= stair.cells;
    if (hits.none())
      continue;
    const int first = static_cast<int>(FirstCell(hits));
    const int x = first % DrawContext::kMaxTilesX;
    const int y = first / DrawContext::kMaxTilesX;
    findings.push_back(
        {"spiral_stair_contact",
         absl::StrFormat(
             "Object #%d $%03X at (%d,%d), list %d covers %d tile(s) of the "
             "$138 stair #%d itself, starting at (%d,%d) on BG%d.",
             i, obj.id_, obj.x_, obj.y_, obj.GetLayerValue(), hits.count(),
             stair.stair, x, y, stair.bg + 1),
         x, y});
  }
}

struct Landing {
  size_t stair;
  int y, bg;
  std::bitset<DrawContext::kMaxTilesX> columns;
};

// Protect each column actually drawn on the last raster row. The approach is
// one row below it on the same physical BG. Clip at the bottom of the room.
void RecordSpiralLanding(size_t i,
                         const std::vector<ObjectDrawer::TileTrace>& writes,
                         std::vector<Landing>& landings) {
  const int last = std::max_element(writes.begin(), writes.end(),
                                    [](const auto& a, const auto& b) {
                                      return a.y_tile < b.y_tile;
                                    })
                       ->y_tile;
  if (last + 1 >= DrawContext::kMaxTilesY)
    return;
  for (int bg : {0, 1}) {
    Landing landing{i, last + 1, bg, {}};
    for (const auto& w : writes)
      if (w.y_tile == last && w.layer == bg)
        landing.columns.set(w.x_tile);
    if (landing.columns.any())
      landings.push_back(landing);
  }
}

void ReviewLandingWrites(size_t i, const RoomObject& obj,
                         const std::vector<ObjectDrawer::TileTrace>& writes,
                         const std::vector<Landing>& landings,
                         std::vector<RoomConstructionFinding>& findings) {
  for (const auto& landing : landings) {
    std::bitset<DrawContext::kMaxTilesX> hits;
    int first_x = DrawContext::kMaxTilesX;
    for (const auto& w : writes) {
      if (w.y_tile == landing.y && w.layer == landing.bg &&
          landing.columns.test(w.x_tile)) {
        hits.set(w.x_tile);
        first_x = std::min(first_x, static_cast<int>(w.x_tile));
      }
    }
    if (hits.any()) {
      findings.push_back(
          {"spiral_landing_contact",
           absl::StrFormat(
               "Object #%d $%03X at (%d,%d), list %d writes %d tile(s) on "
               "the $138 stair #%d landing row, starting at (%d,%d) on BG%d.",
               i, obj.id_, obj.x_, obj.y_, obj.GetLayerValue(), hits.count(),
               landing.stair, first_x, landing.y, landing.bg + 1),
           first_x, landing.y});
    }
  }
}

bool IsReviewedWall(int16_t id) {
  // Faces, columns and diagonals, then the side walls, then every corner.
  return (id >= 0x001 && id <= 0x020) || (id >= 0x061 && id <= 0x064) ||
         (id >= 0x100 && id <= 0x11B);
}

bool IsReviewedCeiling(int16_t id) {
  return id == 0x060 || id == 0x0C0;
}

bool IsReviewedFloor(int16_t id) {
  return id >= 0x0C4 && id <= 0x0C7;
}

// The last wall drawn on a cell, and the last ceiling or floor drawn after it.
// Both are indices into the room's objects, or -1.
struct WallCell {
  int wall = -1;
  int cover = -1;
};
using WallCells = std::array<std::vector<WallCell>, 2>;  // per BG

absl::StatusOr<WallCells> FindWallCovers(
    Rom& rom, const Room& room, const ProjectWallKitResolver* project_kits) {
  const auto profile = ResolveReviewProfile(rom, room, project_kits);
  if (!profile.ok())
    return profile.status();
  RoomObjectTracer tracer(rom, room, *profile);

  WallCells cells;
  for (auto& bg : cells)
    bg.resize(RoomCells().size());
  const auto& objects = room.GetTileObjects();
  for (int list = 0; list < 3; ++list) {
    for (size_t i = 0; i < objects.size(); ++i) {
      const auto& obj = objects[i];
      if (obj.GetLayerValue() != list || !UsesRoomObjectStream(obj) ||
          obj.is_expanded_ || HasActiveCustomObjectOverride(obj))
        continue;
      const bool wall = IsReviewedWall(obj.id_);
      if (!wall && !IsReviewedCeiling(obj.id_) && !IsReviewedFloor(obj.id_))
        continue;
      if (const auto status = tracer.Trace(obj); !status.ok())
        return status;
      // A wall or cover that draws nothing would pass as clean.
      if (tracer.writes().empty())
        return absl::FailedPreconditionError(
            absl::StrFormat("no usable draw trace for #%d $%03X at (%d,%d)", i,
                            obj.id_, obj.x_, obj.y_));
      for (const auto& w : tracer.writes()) {
        if (w.layer > 1 || !TraceInRoom(w))
          continue;
        auto& cell = cells[w.layer][CellIndex(w.x_tile, w.y_tile)];
        if (wall)
          cell = {static_cast<int>(i), -1};
        else if (cell.wall >= 0)
          cell.cover = static_cast<int>(i);
      }
    }
  }
  return cells;
}

}  // namespace

std::vector<RoomConstructionFinding> ReviewRoomConstruction(
    Rom& rom, const Room& room, const ProjectWallKitResolver* project_kits) {
  std::vector<RoomConstructionFinding> findings;
  const auto& objects = room.GetTileObjects();
  bool needs_draw_review = false;
  for (size_t i = 0; i < objects.size(); ++i) {
    const auto& obj = objects[i];
    if (!UsesRoomObjectStream(obj) || obj.is_expanded_)
      continue;
    if (obj.id_ == 0x138 || obj.id_ == 0x05D)
      needs_draw_review = true;
    if (obj.id_ != 0x0C0 || HasActiveCustomObjectOverride(obj))
      continue;
    // A $C0 stamp repeats 4x4 blocks. Clipped selection bounds lose the
    // overflow on the east / south room edge.
    const int right = obj.x_ + 4 * (1 + ((obj.size_ >> 2) & 3));
    const int bottom = obj.y_ + 4 * (1 + (obj.size_ & 3));
    if (right > DrawContext::kMaxTilesX || bottom > DrawContext::kMaxTilesY) {
      findings.push_back(
          {"ceiling_outside_room",
           absl::StrFormat(
               "Ceiling #%d $0C0 at (%d,%d), size %d, list %d reaches (%d,%d) "
               "inclusive beyond the 64x64 room.",
               i, obj.x_, obj.y_, obj.size_, obj.GetLayerValue(), right - 1,
               bottom - 1),
           obj.x_, obj.y_});
    }
  }
  if (!needs_draw_review)
    return findings;

  const auto profile = ResolveReviewProfile(rom, room, project_kits);
  if (!profile.ok()) {
    findings.push_back(
        {"construction_review_incomplete",
         absl::StrCat("Cannot resolve wall profile for construction review: ",
                      profile.status().message()),
         0, 0});
    return findings;
  }
  RoomObjectTracer tracer(rom, room, *profile);
  const auto& writes = tracer.writes();

  std::vector<StairTiles> stairs;
  std::vector<Landing> landings;
  for (int list = 0; list < 3; ++list) {
    for (size_t i = 0; i < objects.size(); ++i) {
      const auto& obj = objects[i];
      if (obj.GetLayerValue() != list || !UsesRoomObjectStream(obj) ||
          obj.is_expanded_)
        continue;
      const bool stair = obj.id_ == 0x138;
      const bool cover = obj.id_ == 0x022 || obj.id_ == 0x069 ||
                         IsReviewedCeiling(obj.id_) || IsReviewedFloor(obj.id_);
      if (!stair && obj.id_ != 0x05D && !(cover && !stairs.empty()))
        continue;
      if (HasActiveCustomObjectOverride(obj))
        continue;

      // The selected kit replaces the entire pattern. With a short span the
      // runtime can read previous scratch words and the editor draws a fallback.
      if (*profile && obj.id_ != 0x0C4) {
        // $C4 reads the room floor after profile substitution.
        const auto& classes = (*profile)->class_words;
        const auto words = classes.find(obj.id_);
        const auto& registry = DrawRoutineRegistry::Get();
        const auto* routine =
            registry.GetRoutineInfo(registry.GetRoutineIdForObject(obj.id_));
        if (words != classes.end() && routine &&
            static_cast<int>(words->second.size()) < routine->min_tiles) {
          findings.push_back(
              {"short_wall_profile_pattern",
               absl::StrFormat(
                   "Object #%d $%03X at (%d,%d), list %d: wall profile %d "
                   "supplies %d words. %s requires %d. Review the incomplete "
                   "draw.",
                   i, obj.id_, obj.x_, obj.y_, list, (*profile)->profile_id,
                   words->second.size(), routine->name, routine->min_tiles),
               obj.x_, obj.y_});
          continue;
        }
      }
      if (obj.id_ == 0x05D)
        continue;

      // The protected landing row is below the last actual stair write on
      // each BG.
      const auto status = tracer.Trace(obj);
      if (!status.ok() || writes.empty()) {
        findings.push_back(
            {"construction_review_incomplete",
             absl::StrFormat(
                 "No usable draw trace for #%d $%03X at (%d,%d): %s", i,
                 obj.id_, obj.x_, obj.y_,
                 status.ok() ? "empty" : status.message()),
             obj.x_, obj.y_});
        continue;
      }
      if (stair) {
        RecordStairTiles(i, writes, stairs);
        RecordSpiralLanding(i, writes, landings);
      } else {
        ReviewStairWrites(i, obj, writes, stairs, findings);
        ReviewLandingWrites(i, obj, writes, landings, findings);
      }
    }
  }
  return findings;
}

absl::StatusOr<std::vector<RoomConstructionFinding>> ReviewNewWallCovers(
    Rom& rom, const Room& room, const ProjectWallKitResolver* project_kits,
    Rom& previous_rom, const Room& previous,
    const ProjectWallKitResolver* previous_kits) {
  const auto failed = [](const char* version, const absl::Status& status) {
    return absl::Status(status.code(),
                        absl::StrCat(version, " room: ", status.message()));
  };
  const auto before = FindWallCovers(previous_rom, previous, previous_kits);
  if (!before.ok())
    return failed("earlier", before.status());
  const auto after = FindWallCovers(rom, room, project_kits);
  if (!after.ok())
    return failed("current", after.status());

  // Group the newly covered cells by the object that covers them.
  struct NewCover {
    int tiles = 0;
    size_t first_cell = 0;
    int wall = -1;
  };
  std::map<std::pair<int, int>, NewCover> covers;  // {object, BG}
  for (int bg : {0, 1}) {
    for (size_t cell = 0; cell < RoomCells().size(); ++cell) {
      const auto& now = (*after)[bg][cell];
      if (now.cover < 0 || (*before)[bg][cell].cover >= 0)
        continue;
      auto& cover = covers[{now.cover, bg}];
      if (cover.tiles++ == 0) {
        cover.first_cell = cell;
        cover.wall = now.wall;
      }
    }
  }

  std::vector<RoomConstructionFinding> findings;
  const auto& objects = room.GetTileObjects();
  for (const auto& [key, cover] : covers) {
    const auto& [index, bg] = key;
    const auto& obj = objects[index];
    const int x = static_cast<int>(cover.first_cell) % DrawContext::kMaxTilesX;
    const int y = static_cast<int>(cover.first_cell) / DrawContext::kMaxTilesX;
    findings.push_back(
        {IsReviewedCeiling(obj.id_) ? "new_ceiling_over_wall"
                                    : "new_floor_over_wall",
         absl::StrFormat(
             "Object #%d $%03X at (%d,%d), list %d covers %d tile(s) of wall "
             "#%d $%03X that the earlier version left uncovered, starting at "
             "(%d,%d) on BG%d.",
             index, obj.id_, obj.x_, obj.y_, obj.GetLayerValue(), cover.tiles,
             cover.wall, objects[cover.wall].id_, x, y, bg + 1),
         x, y});
  }
  return findings;
}

bool IsStairObjectId(int16_t id) {
  switch (id) {
    // Inter-room header stairs ($06B0 table in usdasm bank_01.asm):
    case 0x12D:  // Interroom stairs (up)
    case 0x12E:  // Interroom stairs (down)
    case 0x12F:  // Interroom stairs B (down)
    case 0x138:  // Interroom spiral stairs up (top)
    case 0x139:  // Interroom spiral stairs down (top)
    case 0x13A:  // Interroom spiral stairs up (bottom)
    case 0x13B:  // Interroom spiral stairs down (bottom)
    case 0xF9E:  // Interroom straight stairs up (north, top)
    case 0xF9F:  // Interroom straight stairs down (north, top)
    case 0xFA0:  // Interroom straight stairs up (south, top)
    case 0xFA1:  // Interroom straight stairs down (south, top)
    case 0xFA6:  // Interroom straight stairs up (north, bottom)
    case 0xFA7:  // Interroom straight stairs down (north, bottom)
    case 0xFA8:  // Interroom straight stairs up (south, bottom)
    case 0xFA9:  // Interroom straight stairs down (south, bottom)
    // Intra-room auto and water-hop stairs ($06B8 / $06EC tables):
    case 0x130:  // Intraroom stairs north B
    case 0x131:  // Intraroom stairs north (separate layers)
    case 0x132:  // Intraroom stairs north (merged layers)
    case 0x133:  // Intraroom stairs north (swim layer)
    case 0x135:  // Water-hop stairs A
    case 0x136:  // Water-hop stairs B
    case 0xF9B:  // Intraroom stairs south
    case 0xF9C:  // Intraroom stairs south (separate layers)
    case 0xF9D:  // Intraroom stairs south (merged layers)
    case 0xFB3:  // Intraroom stairs south (swim layer)
      return true;
    default:
      return false;
  }
}

RoomStairSlotUses ClassifyRoomStairSlots(const RoomLinkFacts& facts,
                                         const std::set<uint8_t>& warp_tag_ids,
                                         int room_count) {
  RoomStairSlotUses uses;
  uses.fill(RoomStairSlotUse::kUnused);
  const auto self = [&facts](int id) -> const RoomLinkFacts* {
    return id == facts.room_id ? &facts : nullptr;
  };
  for (const auto& link :
       CollectRoomLinks(facts.room_id, self, warp_tag_ids,
                        std::max(room_count, facts.room_id + 1))) {
    if (link.slot < 0 || link.slot >= 4)
      continue;
    auto& use = uses[static_cast<size_t>(link.slot)];
    switch (link.kind) {
      case RoomReferenceKind::kStair:
        use = facts.stair_slot_estimated[link.slot]
                  ? RoomStairSlotUse::kStairEstimated
                  : RoomStairSlotUse::kStair;
        break;
      case RoomReferenceKind::kTeleportDoor:
        if (use == RoomStairSlotUse::kUnused)
          use = RoomStairSlotUse::kTeleportDoor;
        break;
      case RoomReferenceKind::kWarpTag:
        use = RoomStairSlotUse::kWarpTag;
        break;
      default:
        break;
    }
  }
  return uses;
}

RoomStairAuditReport AuditRoomStairs(
    int room_id, const std::function<const Room*(int)>& room_lookup,
    const RoomStairSlotUses* slot_uses,
    const RoomStairSlotUsesLookup& slot_uses_lookup) {
  RoomStairAuditReport report;
  report.room_id = room_id;
  if (!room_lookup || room_id < 0 || room_id >= kMaxNumberOfRooms) {
    return report;
  }

  const Room* room = room_lookup(room_id);
  if (room == nullptr) {
    return report;
  }

  for (const auto& obj : room->GetTileObjects()) {
    if (UsesRoomObjectStream(obj) && IsStairObjectId(obj.id_)) {
      ++report.stair_object_count;
    }
  }

  // Scan all rooms to discover incoming staircase references into `room_id`.
  for (int other_id = 0; other_id < kMaxNumberOfRooms; ++other_id) {
    if (other_id == room_id) {
      continue;
    }
    const Room* other = room_lookup(other_id);
    if (!RoomHasHeaderTarget(other, room_id)) {
      continue;
    }
    if (slot_uses_lookup) {
      const RoomStairSlotUsesResolution other_res = slot_uses_lookup(other_id);
      if (!other_res.uses.has_value()) {
        report.incoming_unclassified_rooms.push_back(
            {other_id, other_res.error.empty()
                           ? "slot classification unavailable"
                           : other_res.error});
        continue;
      }
      if (RoomPointsTo(other, room_id, &*other_res.uses)) {
        report.incoming_stair_rooms.push_back(other_id);
      }
    } else if (RoomPointsTo(other, room_id, nullptr)) {
      report.incoming_stair_rooms.push_back(other_id);
    }
  }

  std::optional<RoomStairSlotUses> resolved_self_uses;
  const RoomStairSlotUses* self_uses = slot_uses;
  if (self_uses == nullptr && slot_uses_lookup) {
    const RoomStairSlotUsesResolution self_res = slot_uses_lookup(room_id);
    if (self_res.uses.has_value()) {
      resolved_self_uses = *self_res.uses;
      self_uses = &*resolved_self_uses;
    }
  }

  // Collect outgoing destinations so we can identify unreciprocated incoming
  // candidates (e.g., Room $84 -> $86 while $86 points to stale $74).
  std::set<int> outgoing_dests;
  for (int i = 0; i < 4; ++i) {
    const uint8_t raw = room->staircase_room(i);
    if (raw == 0) {
      continue;
    }
    const RoomStairSlotUse use = self_uses
                                     ? (*self_uses)[static_cast<size_t>(i)]
                                     : RoomStairSlotUse::kUnknown;
    if (!IsStairSlotUse(use)) {
      continue;
    }
    outgoing_dests.insert(room->staircase_destination_room(i));
  }
  std::vector<int> unreciprocated_incoming;
  for (int inc : report.incoming_stair_rooms) {
    if (!outgoing_dests.contains(inc)) {
      unreciprocated_incoming.push_back(inc);
    }
  }
  std::vector<int> unreciprocated_unclassified;
  for (const auto& entry : report.incoming_unclassified_rooms) {
    if (!outgoing_dests.contains(entry.room_id)) {
      unreciprocated_unclassified.push_back(entry.room_id);
    }
  }

  for (int i = 0; i < 4; ++i) {
    RoomStairSlotAudit& slot = report.slots[static_cast<size_t>(i)];
    slot.slot_index = i;
    slot.raw_room_byte = room->staircase_room(i);
    slot.plane = room->staircase_plane(i);
    slot.destination_room = room->staircase_destination_room(i);
    slot.is_configured = (slot.raw_room_byte != 0);

    if (!slot.is_configured) {
      slot.note = "Unassigned (0x00)";
      continue;
    }

    ++report.configured_count;
    slot.use = self_uses ? (*self_uses)[static_cast<size_t>(i)]
                         : RoomStairSlotUse::kUnknown;
    if (slot.use == RoomStairSlotUse::kUnused) {
      ++report.unused_count;
      slot.note =
          absl::StrFormat("Unused: no stair or door here reads it (byte $%02X)",
                          slot.raw_room_byte);
      continue;
    }
    if (slot.use == RoomStairSlotUse::kTeleportDoor ||
        slot.use == RoomStairSlotUse::kWarpTag) {
      slot.note = absl::StrFormat("%s -> $%03X (not a stair)",
                                  slot.use == RoomStairSlotUse::kTeleportDoor
                                      ? "Teleport door"
                                      : "Warp tag",
                                  slot.destination_room);
      continue;
    }
    const bool may_suggest = slot.use != RoomStairSlotUse::kStairEstimated;
    const char* estimated =
        may_suggest ? "" : " (stair slot by placement order)";
    slot.destination_valid =
        (slot.destination_room >= 0 && slot.destination_room < kNumberOfRooms);
    slot.points_to_self = (slot.destination_room == room_id);

    if (!slot.destination_valid) {
      ++report.warning_count;
      slot.note = absl::StrFormat("Out-of-range destination 0x%03X%s",
                                  slot.destination_room, estimated);
      continue;
    }
    if (slot.points_to_self) {
      ++report.warning_count;
      slot.note = absl::StrCat("Points to self (softlock risk)", estimated);
      if (may_suggest && unreciprocated_incoming.size() == 1) {
        if (unreciprocated_unclassified.empty()) {
          slot.suggested_return_room = unreciprocated_incoming.front();
        } else {
          absl::StrAppend(&slot.note, " (Fix withheld: ",
                          FormatRoomIdList(unreciprocated_unclassified),
                          " could not be classified)");
        }
      }
      continue;
    }

    if (std::binary_search(report.incoming_stair_rooms.begin(),
                           report.incoming_stair_rooms.end(),
                           slot.destination_room)) {
      slot.is_reciprocal = true;
      slot.note =
          absl::StrFormat("Reciprocal with $%03X", slot.destination_room);
    } else if (HasUnclassifiedIncomingRoom(report.incoming_unclassified_rooms,
                                           slot.destination_room)) {
      ++report.warning_count;
      slot.note = absl::StrFormat(
          "Unverified ($%03X could not be classified; header links back)%s",
          slot.destination_room, estimated);
    } else {
      ++report.warning_count;
      if (may_suggest && unreciprocated_incoming.size() == 1 &&
          (unreciprocated_incoming.front() >> 8) == (room_id >> 8)) {
        if (unreciprocated_unclassified.empty()) {
          slot.suggested_return_room = unreciprocated_incoming.front();
          slot.note = absl::StrFormat(
              "One-way -> $%03X (incoming from $%03X has no return!)",
              slot.destination_room, *slot.suggested_return_room);
        } else {
          slot.note = absl::StrFormat(
              "One-way ($%03X does not link back; Fix withheld: %s could not "
              "be classified)",
              slot.destination_room,
              FormatRoomIdList(unreciprocated_unclassified));
        }
      } else {
        slot.note = absl::StrFormat("One-way ($%03X does not link back)%s",
                                    slot.destination_room, estimated);
      }
    }
  }

  return report;
}

RoomPitAuditReport AuditRoomPits(const Rom* rom, const Room& room) {
  RoomPitAuditReport report;
  report.room_id = room.id();
  report.raw_holewarp = room.holewarp();
  report.holewarp_destination_room = room.holewarp_destination_room();

  for (const auto& obj : room.GetTileObjects()) {
    if (IsPitObjectId(obj.id_)) {
      ++report.pit_object_count;
    }
  }
  if (room.has_custom_collision()) {
    for (uint8_t tile : room.custom_collision().tiles) {
      if (tile == 0x20) {
        ++report.custom_collision_pit_tiles;
      }
    }
  }

  if (rom != nullptr && rom->is_loaded()) {
    PitDamageTable table;
    // PitDamageTable::LoadFromRom takes non-const Rom* only for historical
    // signature compatibility; it strictly reads rom->vector().
    if (PitDamageTable::LoadFromRom(const_cast<Rom*>(rom), &table).ok() &&
        table.is_vanilla_inline()) {
      report.pit_table_loaded = true;
      report.in_pit_damage_table =
          table.Contains(static_cast<uint16_t>(room.id()));
    }
  }

  const bool has_pits =
      report.pit_object_count > 0 || report.custom_collision_pit_tiles > 0;
  if (!has_pits) {
    report.classification = RoomPitClassification::kNoPits;
    report.summary = report.in_pit_damage_table
                         ? "No pit objects (room listed in RoomsWithPitDamage)"
                         : "No pit objects or pit collision tiles";
    return report;
  }

  if (report.in_pit_damage_table) {
    report.classification = RoomPitClassification::kDamageReset;
    report.summary = absl::StrFormat(
        "Damage Pit (in RoomsWithPitDamage; %d obj / %d custom tiles)",
        report.pit_object_count, report.custom_collision_pit_tiles);
    return report;
  }

  const int room_count = (rom && rom->is_loaded())
                             ? ResolveRoomCount(rom->vector())
                             : kNumberOfRooms;
  const bool valid_hw = report.raw_holewarp != 0 &&
                        report.holewarp_destination_room >= 0 &&
                        report.holewarp_destination_room < room_count &&
                        report.holewarp_destination_room != room.id();
  if (valid_hw) {
    report.classification = RoomPitClassification::kHolewarpValid;
    report.summary = absl::StrFormat("Holewarp -> Room $%03X (%d pit obj)",
                                     report.holewarp_destination_room,
                                     report.pit_object_count);
  } else {
    report.classification = RoomPitClassification::kHolewarpRisk;
    report.summary = absl::StrFormat(
        "Pit Risk: not in RoomsWithPitDamage and holewarp=$%02X -> $%03X!",
        report.raw_holewarp, report.holewarp_destination_room);
  }
  return report;
}

int CountRoomCustomCollisionOverrides(const Room& room) {
  if (!room.has_custom_collision()) {
    return 0;
  }
  int count = 0;
  for (uint8_t tile : room.custom_collision().tiles) {
    if (tile != 0) {
      ++count;
    }
  }
  return count;
}

std::vector<std::filesystem::path> DungeonStyleManifest::DiscoverForProject(
    const std::filesystem::path& code_folder) {
  std::vector<std::filesystem::path> found;
  if (code_folder.empty()) {
    return found;
  }
  std::error_code ec;
  if (!std::filesystem::exists(code_folder, ec) ||
      !std::filesystem::is_directory(code_folder, ec)) {
    return found;
  }

  const std::array<std::filesystem::path, 3> roots = {
      code_folder / "Dungeons" / "Data",
      code_folder / "Data" / "dungeon",
      code_folder / "Data" / "dungeons",
  };
  for (const auto& root : roots) {
    if (!std::filesystem::exists(root, ec) ||
        !std::filesystem::is_directory(root, ec)) {
      continue;
    }
    auto it = std::filesystem::recursive_directory_iterator(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    for (; !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
      if (it.depth() > 3) {
        it.disable_recursion_pending();
        continue;
      }
      if (!it->is_regular_file(ec)) {
        continue;
      }
      const auto ext = it->path().extension().string();
      if (ext != ".json") {
        continue;
      }
      const auto fname = it->path().filename().string();
      if (fname == "wall_profiles.json" || fname == "styles.json") {
        found.push_back(it->path());
      }
    }
  }
  std::sort(found.begin(), found.end());
  found.erase(std::unique(found.begin(), found.end()), found.end());
  return found;
}

absl::StatusOr<DungeonStyleManifest> DungeonStyleManifest::Parse(
    std::string_view json_text) {
  ordered_json parsed;
  try {
    parsed = ordered_json::parse(json_text.begin(), json_text.end());
  } catch (const ordered_json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid dungeon style manifest JSON: %s", e.what()));
  }
  if (!parsed.is_object()) {
    return absl::InvalidArgumentError(
        "Dungeon style manifest root must be a JSON object");
  }

  DungeonStyleManifest manifest;
  if (parsed.contains("profiles") && parsed["profiles"].is_array() &&
      parsed.contains("groups") && parsed["groups"].is_array()) {
    manifest.kind_ = Kind::kWallProfileGroups;
  } else if (parsed.contains("styles") && parsed["styles"].is_array()) {
    manifest.kind_ = Kind::kRoomStyles;
  } else {
    return absl::InvalidArgumentError(
        "Unrecognized manifest schema (expected 'profiles'+'groups' or "
        "'styles')");
  }

  manifest.root_ = std::move(parsed);
  manifest.RebuildIndexFromJson();
  manifest.dirty_ = false;
  return manifest;
}

absl::StatusOr<DungeonStyleManifest> DungeonStyleManifest::LoadFromFile(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Could not open manifest file '%s'", path.string()));
  }
  const std::string bytes((std::istreambuf_iterator<char>(in)), {});
  auto manifest = Parse(bytes);
  if (!manifest.ok()) {
    return manifest.status();
  }
  manifest->source_path_ = path.string();
  return manifest;
}

std::string DungeonStyleManifest::Serialize() const {
  return root_.dump(2) + "\n";
}

absl::Status DungeonStyleManifest::SaveToFile(
    const std::filesystem::path& path) const {
  if (!loaded()) {
    return absl::FailedPreconditionError("No dungeon style manifest loaded");
  }
  return AtomicWriteString(path, Serialize());
}

void DungeonStyleManifest::RebuildIndexFromJson() {
  profiles_.clear();
  entries_.clear();
  description_.clear();
  uses_0x_prefix_ = (kind_ == Kind::kRoomStyles);
  bool saw_prefix_hint = false;

  if (root_.contains("description") && root_["description"].is_string()) {
    description_ = root_["description"].get<std::string>();
  } else if (root_.contains("_doc") && root_["_doc"].is_string()) {
    description_ = root_["_doc"].get<std::string>();
  }

  std::unordered_map<std::string, uint8_t> profile_name_to_id;
  if (kind_ == Kind::kWallProfileGroups) {
    for (const auto& item : root_["profiles"]) {
      if (!item.is_object()) {
        continue;
      }
      ProfileInfo info;
      if (item.contains("id") && item["id"].is_number_unsigned()) {
        info.id = static_cast<uint8_t>(item["id"].get<uint64_t>());
      }
      if (item.contains("name") && item["name"].is_string()) {
        info.name = item["name"].get<std::string>();
      }
      if (item.contains("kit") && item["kit"].is_string()) {
        info.kit = item["kit"].get<std::string>();
      }
      if (item.contains("words") && item["words"].is_string()) {
        info.words_file = item["words"].get<std::string>();
      }
      if (!info.name.empty()) {
        profile_name_to_id[info.name] = info.id;
      }
      profiles_.push_back(std::move(info));
    }

    for (const auto& grp : root_["groups"]) {
      if (!grp.is_object()) {
        continue;
      }
      GroupEntry entry;
      if (grp.contains("name") && grp["name"].is_string()) {
        entry.name = grp["name"].get<std::string>();
      }
      if (grp.contains("profile") && grp["profile"].is_string()) {
        entry.profile_name = grp["profile"].get<std::string>();
        auto it = profile_name_to_id.find(entry.profile_name);
        if (it != profile_name_to_id.end()) {
          entry.profile_id = it->second;
        }
      }
      if (grp.contains("world") && grp["world"].is_string()) {
        entry.world_filter = grp["world"].get<std::string>();
      }
      if (grp.contains("rooms") && grp["rooms"].is_array()) {
        for (const auto& r : grp["rooms"]) {
          bool pref = false;
          if (auto rid = ParseRoomIdJson(r, &pref); rid.has_value()) {
            if (!saw_prefix_hint) {
              uses_0x_prefix_ = pref;
              saw_prefix_hint = true;
            }
            entry.rooms.push_back(*rid);
          }
        }
      }
      entries_.push_back(std::move(entry));
    }
  } else if (kind_ == Kind::kRoomStyles) {
    uint8_t style_index = 1;
    for (const auto& st : root_["styles"]) {
      if (!st.is_object()) {
        ++style_index;
        continue;
      }
      GroupEntry entry;
      entry.profile_id = style_index++;
      if (st.contains("name") && st["name"].is_string()) {
        entry.name = st["name"].get<std::string>();
        entry.profile_name = entry.name;
      }
      if (st.contains("notes") && st["notes"].is_string()) {
        entry.notes = st["notes"].get<std::string>();
      }
      auto collect_list = [&](const char* key) {
        if (st.contains(key) && st[key].is_array()) {
          for (const auto& r : st[key]) {
            bool pref = true;
            if (auto rid = ParseRoomIdJson(r, &pref); rid.has_value()) {
              if (!saw_prefix_hint) {
                uses_0x_prefix_ = pref;
                saw_prefix_hint = true;
              }
              entry.rooms.push_back(*rid);
            }
          }
        }
      };
      collect_list("rooms");
      collect_list("more_rooms");
      entries_.push_back(std::move(entry));
    }
  }
}

std::string DungeonStyleManifest::FormatRoomId(int room_id) const {
  if (uses_0x_prefix_) {
    return absl::StrFormat("0x%03X", room_id);
  }
  return absl::StrFormat("%03X", room_id);
}

std::optional<std::string> DungeonStyleManifest::ProfileNameForId(
    uint8_t profile_id) const {
  if (profile_id == 0) {
    return std::nullopt;
  }
  for (const auto& p : profiles_) {
    if (p.id == profile_id && !p.name.empty()) {
      return p.name;
    }
  }
  return std::nullopt;
}

std::optional<DungeonStyleManifest::RoomAssignment>
DungeonStyleManifest::FindRoomAssignment(int room_id) const {
  if (!loaded() || room_id < 0 || room_id >= kMaxNumberOfRooms) {
    return std::nullopt;
  }
  for (const auto& entry : entries_) {
    if (std::find(entry.rooms.begin(), entry.rooms.end(), room_id) !=
        entry.rooms.end()) {
      RoomAssignment result;
      result.group_or_style = entry.name;
      result.profile_name = entry.profile_name;
      result.profile_id = entry.profile_id;
      return result;
    }
  }
  return std::nullopt;
}

absl::Status DungeonStyleManifest::AssignRoom(int room_id,
                                              std::string_view target_name) {
  if (!loaded()) {
    return absl::FailedPreconditionError("No dungeon style manifest loaded");
  }
  if (room_id < 0 || room_id >= kMaxNumberOfRooms) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room ID 0x%03X out of range", room_id));
  }

  const char* array_key =
      (kind_ == Kind::kWallProfileGroups) ? "groups" : "styles";
  ordered_json& arr = root_[array_key];

  // Validate target exists before mutating anything.
  int target_index = -1;
  if (!target_name.empty()) {
    for (size_t i = 0; i < arr.size(); ++i) {
      if (arr[i].is_object() && arr[i].contains("name") &&
          arr[i]["name"].is_string() &&
          arr[i]["name"].get<std::string>() == target_name) {
        target_index = static_cast<int>(i);
        break;
      }
    }
    if (target_index < 0) {
      return absl::NotFoundError(
          absl::StrFormat("Unknown style/group '%s'", target_name));
    }
  }

  auto erase_room_from = [&](ordered_json& obj, const char* list_key) {
    if (!obj.contains(list_key) || !obj[list_key].is_array()) {
      return false;
    }
    ordered_json filtered = ordered_json::array();
    bool removed = false;
    for (const auto& item : obj[list_key]) {
      auto parsed = ParseRoomIdJson(item);
      if (parsed.has_value() && *parsed == room_id) {
        removed = true;
        continue;
      }
      filtered.push_back(item);
    }
    if (removed) {
      obj[list_key] = std::move(filtered);
    }
    return removed;
  };

  bool changed = false;
  for (size_t i = 0; i < arr.size(); ++i) {
    if (!arr[i].is_object()) {
      continue;
    }
    if (static_cast<int>(i) == target_index) {
      continue;
    }
    if (erase_room_from(arr[i], "rooms")) {
      changed = true;
    }
    if (kind_ == Kind::kRoomStyles && erase_room_from(arr[i], "more_rooms")) {
      changed = true;
    }
  }

  if (target_index >= 0) {
    ordered_json& target_obj = arr[static_cast<size_t>(target_index)];
    bool already_present = false;
    auto check_list = [&](const char* key) {
      if (!target_obj.contains(key) || !target_obj[key].is_array()) {
        return;
      }
      for (const auto& item : target_obj[key]) {
        if (auto parsed = ParseRoomIdJson(item);
            parsed.has_value() && *parsed == room_id) {
          already_present = true;
        }
      }
    };
    check_list("rooms");
    if (kind_ == Kind::kRoomStyles) {
      check_list("more_rooms");
    }
    if (!already_present) {
      if (!target_obj.contains("rooms") || !target_obj["rooms"].is_array()) {
        target_obj["rooms"] = ordered_json::array();
      }
      target_obj["rooms"].push_back(FormatRoomId(room_id));
      changed = true;
    }
  }

  if (changed) {
    dirty_ = true;
    RebuildIndexFromJson();
  }
  return absl::OkStatus();
}

absl::StatusOr<uint8_t> DungeonStyleManifest::AddProfile(
    std::string_view name, std::string_view words_file,
    std::string_view kit_name, std::optional<int> initial_room) {
  if (!loaded() || kind_ != Kind::kWallProfileGroups) {
    return absl::FailedPreconditionError(
        "Loaded manifest does not use wall_profiles.json schema");
  }
  if (name.empty() || words_file.empty()) {
    return absl::InvalidArgumentError(
        "Profile name and words_file must not be empty");
  }
  uint8_t max_id = 0;
  for (const auto& p : profiles_) {
    if (p.name == name) {
      return absl::AlreadyExistsError(
          absl::StrFormat("Profile '%s' already exists in manifest", name));
    }
    max_id = std::max(max_id, p.id);
  }
  if (max_id >= 127) {
    return absl::ResourceExhaustedError("Maximum wall profile ID reached");
  }
  const uint8_t new_id = static_cast<uint8_t>(max_id + 1);
  ordered_json prof_obj = ordered_json::object();
  prof_obj["id"] = new_id;
  prof_obj["name"] = std::string(name);
  prof_obj["words"] = std::string(words_file);
  if (!kit_name.empty()) {
    prof_obj["kit"] = std::string(kit_name);
  }
  root_["profiles"].push_back(std::move(prof_obj));

  if (initial_room.has_value()) {
    ordered_json grp_obj = ordered_json::object();
    grp_obj["name"] = std::string(name);
    grp_obj["kind"] = "room_group";
    grp_obj["profile"] = std::string(name);
    grp_obj["rooms"] = ordered_json::array();
    root_["groups"].push_back(std::move(grp_obj));
    RebuildIndexFromJson();
    dirty_ = true;
    if (*initial_room >= 0 && *initial_room < kMaxNumberOfRooms) {
      auto assign_st = AssignRoom(*initial_room, name);
      if (!assign_st.ok()) {
        return assign_st;
      }
    }
  } else {
    dirty_ = true;
    RebuildIndexFromJson();
  }
  return new_id;
}

absl::Status DungeonStyleManifest::CreateGroupForProfile(
    std::string_view group_name, std::string_view profile_name,
    std::optional<int> initial_room) {
  if (!loaded() || kind_ != Kind::kWallProfileGroups) {
    return absl::FailedPreconditionError(
        "Loaded manifest does not use wall_profiles.json schema");
  }
  if (group_name.empty() || profile_name.empty()) {
    return absl::InvalidArgumentError(
        "Group name and profile name must not be empty");
  }
  const bool profile_exists =
      std::any_of(profiles_.begin(), profiles_.end(),
                  [&](const ProfileInfo& p) { return p.name == profile_name; });
  if (!profile_exists) {
    return absl::NotFoundError(
        absl::StrFormat("Unknown profile '%s'", profile_name));
  }
  const bool group_exists =
      std::any_of(entries_.begin(), entries_.end(),
                  [&](const GroupEntry& e) { return e.name == group_name; });
  if (group_exists) {
    return absl::AlreadyExistsError(
        absl::StrFormat("Group '%s' already exists in manifest", group_name));
  }

  ordered_json grp_obj = ordered_json::object();
  grp_obj["name"] = std::string(group_name);
  grp_obj["kind"] = "room_group";
  grp_obj["profile"] = std::string(profile_name);
  grp_obj["rooms"] = ordered_json::array();
  root_["groups"].push_back(std::move(grp_obj));
  dirty_ = true;
  RebuildIndexFromJson();

  if (initial_room.has_value()) {
    return AssignRoom(*initial_room, group_name);
  }
  return absl::OkStatus();
}

namespace {

std::optional<uint16_t> ParseHexWordJson(const ordered_json& item) {
  if (item.is_number_unsigned()) {
    const uint64_t v = item.get<uint64_t>();
    if (v <= 0xFFFF) {
      return static_cast<uint16_t>(v);
    }
    return std::nullopt;
  }
  if (!item.is_string()) {
    return std::nullopt;
  }
  std::string s = item.get<std::string>();
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.erase(s.begin());
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.pop_back();
  }
  if (s.empty()) {
    return std::nullopt;
  }
  if (s.front() == '$') {
    s.erase(s.begin());
  } else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    s.erase(0, 2);
  }
  if (s.empty() || s.size() > 4) {
    return std::nullopt;
  }
  uint32_t value = 0;
  for (char c : s) {
    if (!std::isxdigit(static_cast<unsigned char>(c))) {
      return std::nullopt;
    }
    value = (value << 4) |
            static_cast<uint32_t>(
                c >= '0' && c <= '9'
                    ? (c - '0')
                    : (std::tolower(static_cast<unsigned char>(c)) - 'a' + 10));
  }
  return static_cast<uint16_t>(value);
}

std::string FormatClassKey(uint16_t class_id) {
  return absl::StrFormat("%03X", class_id);
}

std::string FormatWordHex(uint16_t word) {
  return absl::StrFormat("$%04X", word);
}

}  // namespace

WallClassGridLayout DescribeWallClassGrid(uint16_t class_id,
                                          size_t word_count) {
  switch (class_id) {
    case 0x001:
      return {2, 4, true, "Straight Walls", "$001 North Wall (Upper)"};
    case 0x002:
      return {2, 4, true, "Straight Walls", "$002 South Wall (Upper)"};
    case 0x003:
      return {2, 4, true, "Straight Walls", "$003 North Wall (Lower)"};
    case 0x004:
      return {2, 4, true, "Straight Walls", "$004 South Wall (Lower)"};
    case 0x061:
      return {4, 2, false, "Straight Walls", "$061 West Wall (Upper)"};
    case 0x062:
      return {4, 2, false, "Straight Walls", "$062 East Wall (Upper)"};
    case 0x063:
      return {4, 2, false, "Straight Walls", "$063 West Wall (Lower)"};
    case 0x064:
      return {4, 2, false, "Straight Walls", "$064 East Wall (Lower)"};
    case 0x100:
      return {4, 4, true, "Outer Corners (Upper)", "$100 NW Outer Corner"};
    case 0x101:
      return {4, 4, true, "Outer Corners (Upper)", "$101 SW Outer Corner"};
    case 0x102:
      return {4, 4, true, "Outer Corners (Upper)", "$102 NE Outer Corner"};
    case 0x103:
      return {4, 4, true, "Outer Corners (Upper)", "$103 SE Outer Corner"};
    case 0x104:
      return {4, 4, true, "Inner Corners (Upper)", "$104 NW Inner Corner"};
    case 0x105:
      return {4, 4, true, "Inner Corners (Upper)", "$105 SW Inner Corner"};
    case 0x106:
      return {4, 4, true, "Inner Corners (Upper)", "$106 NE Inner Corner"};
    case 0x107:
      return {4, 4, true, "Inner Corners (Upper)", "$107 SE Inner Corner"};
    case 0x108:
      return {4, 4, true, "Outer Corners (Lower)", "$108 NW Outer (Lower)"};
    case 0x109:
      return {4, 4, true, "Outer Corners (Lower)", "$109 SW Outer (Lower)"};
    case 0x10A:
      return {4, 4, true, "Outer Corners (Lower)", "$10A NE Outer (Lower)"};
    case 0x10B:
      return {4, 4, true, "Outer Corners (Lower)", "$10B SE Outer (Lower)"};
    case 0x10C:
      return {4, 4, true, "Inner Corners (Lower)", "$10C NW Inner (Lower)"};
    case 0x10D:
      return {4, 4, true, "Inner Corners (Lower)", "$10D SW Inner (Lower)"};
    case 0x10E:
      return {4, 4, true, "Inner Corners (Lower)", "$10E NE Inner (Lower)"};
    case 0x10F:
      return {4, 4, true, "Inner Corners (Lower)", "$10F SE Inner (Lower)"};
    case 0x009:
      return {1, 5, true, "45-Deg Diagonals", "$009 Diag NW (Upper A)"};
    case 0x00A:
      return {1, 5, true, "45-Deg Diagonals", "$00A Diag SW (Upper A)"};
    case 0x00B:
      return {1, 5, true, "45-Deg Diagonals", "$00B Diag NE (Upper A)"};
    case 0x00C:
      return {1, 5, true, "45-Deg Diagonals", "$00C Diag SE (Upper A)"};
    case 0x00D:
      return {1, 5, true, "45-Deg Diagonals", "$00D Diag NW (Upper B)"};
    case 0x00E:
      return {1, 5, true, "45-Deg Diagonals", "$00E Diag SW (Upper B)"};
    case 0x00F:
      return {1, 5, true, "45-Deg Diagonals", "$00F Diag NE (Upper B)"};
    case 0x010:
      return {1, 5, true, "45-Deg Diagonals", "$010 Diag SE (Upper B)"};
    case 0x011:
      return {1, 5, true, "45-Deg Diagonals", "$011 Diag NW (Lower)"};
    case 0x012:
      return {1, 5, true, "45-Deg Diagonals", "$012 Diag SW (Lower)"};
    case 0x013:
      return {1, 5, true, "45-Deg Diagonals", "$013 Diag NE (Lower)"};
    case 0x014:
      return {1, 5, true, "45-Deg Diagonals", "$014 Diag SE (Lower)"};
    case 0x03A:
      return {4, 3, true, "Trim & Dividers", "$03A Horiz Divider N"};
    case 0x03B:
      return {4, 3, true, "Trim & Dividers", "$03B Horiz Divider S"};
    case 0x076:
      return {3, 4, true, "Trim & Dividers", "$076 Vert Divider W"};
    case 0x077:
      return {3, 4, true, "Trim & Dividers", "$077 Vert Divider E"};
    case 0x081:
      return {3, 4, true, "Trim & Dividers", "$081 Vert Edge W"};
    case 0x082:
      return {3, 4, true, "Trim & Dividers", "$082 Vert Edge E"};
    default:
      break;
  }
  if (word_count == 16) {
    return {4, 4, true, "Other", "4x4 Class"};
  }
  if (word_count == 8) {
    return {2, 4, true, "Other", "2x4 Class"};
  }
  if (word_count == 5) {
    return {1, 5, true, "Other", "1x5 Class"};
  }
  return {static_cast<int>(std::max<size_t>(1, word_count)), 1, false, "Other",
          "Custom Class"};
}

std::vector<std::filesystem::path> DungeonWallWordsFile::DiscoverForProject(
    const std::filesystem::path& code_folder) {
  std::vector<std::filesystem::path> results;
  if (code_folder.empty()) {
    return results;
  }
  std::error_code ec;
  if (!std::filesystem::exists(code_folder, ec) ||
      !std::filesystem::is_directory(code_folder, ec)) {
    return results;
  }
  const std::array<std::filesystem::path, 3> roots = {
      code_folder / "Dungeons" / "Data" / "wall_profiles",
      code_folder / "Data" / "graphics" / "editable" / "mc_kits",
      code_folder / "Data" / "dungeons",
  };
  for (const auto& base : roots) {
    if (!std::filesystem::exists(base, ec) ||
        !std::filesystem::is_directory(base, ec)) {
      continue;
    }
    for (auto it = std::filesystem::recursive_directory_iterator(
             base, std::filesystem::directory_options::skip_permission_denied,
             ec);
         !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
      if (it.depth() > 3) {
        it.disable_recursion_pending();
        continue;
      }
      if (!it->is_regular_file(ec)) {
        continue;
      }
      const std::string fname = it->path().filename().string();
      if (fname.size() > 11 &&
          fname.compare(fname.size() - 11, 11, ".words.json") == 0) {
        results.push_back(it->path());
      }
    }
  }
  std::sort(results.begin(), results.end());
  results.erase(std::unique(results.begin(), results.end()), results.end());
  return results;
}

absl::StatusOr<DungeonWallWordsFile> DungeonWallWordsFile::Parse(
    std::string_view json_text) {
  ordered_json parsed;
  try {
    parsed = ordered_json::parse(json_text.begin(), json_text.end());
  } catch (const std::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid .words.json: %s", e.what()));
  }
  if (!parsed.is_object() || !parsed.contains("classes") ||
      !parsed["classes"].is_object()) {
    return absl::InvalidArgumentError(
        "Wall words JSON must contain an object 'classes' field");
  }

  DungeonWallWordsFile file;
  file.root_ = std::move(parsed);
  if (file.root_.contains("profile") && file.root_["profile"].is_string()) {
    file.profile_name_ = file.root_["profile"].get<std::string>();
  }
  if (file.root_.contains("note") && file.root_["note"].is_string()) {
    file.note_ = file.root_["note"].get<std::string>();
  } else if (file.root_.contains("notes") && file.root_["notes"].is_string()) {
    file.note_ = file.root_["notes"].get<std::string>();
  }

  for (const auto& [key, val] : file.root_["classes"].items()) {
    auto cid = ParseHexWordJson(ordered_json(key));
    if (!cid.has_value() || !val.is_array()) {
      continue;
    }
    std::vector<uint16_t> words;
    words.reserve(val.size());
    for (const auto& witem : val) {
      auto w = ParseHexWordJson(witem);
      if (!w.has_value()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Invalid tile word in class '%s'", key));
      }
      words.push_back(*w);
    }
    file.classes_[*cid] = std::move(words);
  }
  file.loaded_ = true;
  file.dirty_ = false;
  return file;
}

absl::StatusOr<DungeonWallWordsFile> DungeonWallWordsFile::LoadFromFile(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Could not open wall words file '%s'", path.string()));
  }
  const std::string bytes((std::istreambuf_iterator<char>(in)), {});
  auto parsed = Parse(bytes);
  if (!parsed.ok()) {
    return parsed.status();
  }
  parsed->source_path_ = path.string();
  return parsed;
}

std::string DungeonWallWordsFile::Serialize() const {
  return root_.dump(1) + "\n";
}

absl::Status DungeonWallWordsFile::SaveToFile(
    const std::filesystem::path& path) const {
  if (!loaded_) {
    return absl::FailedPreconditionError("No wall words file loaded");
  }
  return AtomicWriteString(path, Serialize());
}

const std::vector<uint16_t>* DungeonWallWordsFile::FindClass(
    uint16_t class_id) const {
  auto it = classes_.find(class_id);
  return it != classes_.end() ? &it->second : nullptr;
}

void DungeonWallWordsFile::SyncClassToJson(uint16_t class_id) {
  auto it = classes_.find(class_id);
  if (it == classes_.end()) {
    return;
  }
  ordered_json arr = ordered_json::array();
  for (uint16_t w : it->second) {
    arr.push_back(FormatWordHex(w));
  }
  root_["classes"][FormatClassKey(class_id)] = std::move(arr);
}

absl::Status DungeonWallWordsFile::SetWord(uint16_t class_id, size_t word_index,
                                           uint16_t word) {
  auto it = classes_.find(class_id);
  if (it == classes_.end()) {
    return absl::NotFoundError(
        absl::StrFormat("Class $%03X not present in words file", class_id));
  }
  if (word_index >= it->second.size()) {
    return absl::OutOfRangeError("Word index out of range");
  }
  if (it->second[word_index] != word) {
    it->second[word_index] = word;
    SyncClassToJson(class_id);
    dirty_ = true;
  }
  return absl::OkStatus();
}

absl::Status DungeonWallWordsFile::SetClassWords(
    uint16_t class_id, const std::vector<uint16_t>& words) {
  if (!loaded_) {
    return absl::FailedPreconditionError("No wall words file loaded");
  }
  classes_[class_id] = words;
  SyncClassToJson(class_id);
  dirty_ = true;
  return absl::OkStatus();
}

absl::Status DungeonWallWordsFile::CopyClass(uint16_t src_class,
                                             uint16_t dst_class) {
  auto it = classes_.find(src_class);
  if (it == classes_.end()) {
    return absl::NotFoundError(
        absl::StrFormat("Source class $%03X not found", src_class));
  }
  return SetClassWords(dst_class, it->second);
}

absl::Status DungeonWallWordsFile::SwapClasses(uint16_t class_a,
                                               uint16_t class_b) {
  auto it_a = classes_.find(class_a);
  auto it_b = classes_.find(class_b);
  if (it_a == classes_.end() || it_b == classes_.end()) {
    return absl::NotFoundError(absl::StrFormat(
        "Both classes $%03X and $%03X must exist to swap", class_a, class_b));
  }
  std::swap(it_a->second, it_b->second);
  SyncClassToJson(class_a);
  SyncClassToJson(class_b);
  dirty_ = true;
  return absl::OkStatus();
}

absl::Status DungeonWallWordsFile::SwapOuterAndInnerCorners(bool lower_tier) {
  const uint16_t outer_base = lower_tier ? 0x108 : 0x100;
  const uint16_t inner_base = lower_tier ? 0x10C : 0x104;
  for (uint16_t i = 0; i < 4; ++i) {
    if (!classes_.contains(outer_base + i) ||
        !classes_.contains(inner_base + i)) {
      return absl::NotFoundError(
          absl::StrFormat("Missing corner class $%03X or $%03X", outer_base + i,
                          inner_base + i));
    }
  }
  for (uint16_t i = 0; i < 4; ++i) {
    auto st = SwapClasses(outer_base + i, inner_base + i);
    if (!st.ok()) {
      return st;
    }
  }
  return absl::OkStatus();
}

absl::Status DungeonWallWordsFile::DeriveCornerQuadFromNw(uint16_t nw_class) {
  const auto* nw = FindClass(nw_class);
  if (nw == nullptr || nw->size() != 16) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "NW corner class $%03X must have exactly 16 words", nw_class));
  }
  // Column-major 4x4: nw[c*4 + r].
  std::vector<uint16_t> sw(16), ne(16), se(16);
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      sw[c * 4 + r] = static_cast<uint16_t>((*nw)[c * 4 + (3 - r)] ^ 0x8000);
      ne[c * 4 + r] = static_cast<uint16_t>((*nw)[(3 - c) * 4 + r] ^ 0x4000);
      se[c * 4 + r] =
          static_cast<uint16_t>((*nw)[(3 - c) * 4 + (3 - r)] ^ 0xC000);
    }
  }
  auto st = SetClassWords(nw_class + 1, sw);
  if (!st.ok())
    return st;
  st = SetClassWords(nw_class + 2, ne);
  if (!st.ok())
    return st;
  return SetClassWords(nw_class + 3, se);
}

absl::Status DungeonWallWordsFile::DeriveEastFromWest(uint16_t west_class) {
  const auto* west = FindClass(west_class);
  if (west == nullptr || west->size() != 8) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "West wall class $%03X must have exactly 8 words", west_class));
  }
  // Row-major 4x2: west[r*4 + c].
  std::vector<uint16_t> east(8);
  for (int r = 0; r < 2; ++r) {
    for (int c = 0; c < 4; ++c) {
      east[r * 4 + c] =
          static_cast<uint16_t>((*west)[r * 4 + (3 - c)] ^ 0x4000);
    }
  }
  return SetClassWords(west_class + 1, east);
}

absl::Status DungeonWallWordsFile::DeriveDiagQuadFromNw(
    uint16_t nw_diag_class) {
  const auto* nw = FindClass(nw_diag_class);
  if (nw == nullptr || nw->size() != 5) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "NW diagonal class $%03X must have exactly 5 words", nw_diag_class));
  }
  std::vector<uint16_t> sw(5), ne(5), se(5);
  for (int i = 0; i < 5; ++i) {
    sw[i] = static_cast<uint16_t>((*nw)[4 - i] ^ 0x8000);
    ne[i] = static_cast<uint16_t>((*nw)[i] ^ 0x4000);
    se[i] = static_cast<uint16_t>((*nw)[4 - i] ^ 0xC000);
  }
  auto st = SetClassWords(nw_diag_class + 1, sw);
  if (!st.ok())
    return st;
  st = SetClassWords(nw_diag_class + 2, ne);
  if (!st.ok())
    return st;
  return SetClassWords(nw_diag_class + 3, se);
}

}  // namespace yaze::zelda3
