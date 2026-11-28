#include "cli/handlers/game/dungeon_room_patterns.h"

#include <algorithm>
#include <map>
#include <set>
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/util/hex_util.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_pattern.h"

namespace yaze::cli::handlers {
namespace {
using Json = nlohmann::json;
using zelda3::WallBounds;
Json Box(WallBounds b) {
  return {b.x, b.y, b.width, b.height};
}
int AxisGap(int p, int span, int q, int length) {
  return std::max({0, p - q - length, q - p - span});
}

// Record the wall runs at a native door slot in their original draw lists.
// A layered backdrop and a doorway can intentionally have different owners.
Json DoorContacts(const Json& walls, const zelda3::Room::Door& door) {
  auto [px, py, pw, ph] = door.GetEditorBounds();
  WallBounds b{px / 8, py / 8, pw / 8, ph / 8};
  const bool horizontal = door.direction == zelda3::DoorDirection::North ||
                          door.direction == zelda3::DoorDirection::South;
  const int face =
      horizontal
          ? (door.direction == zelda3::DoorDirection::North ? 1 : 2)
          : (door.direction == zelda3::DoorDirection::West ? 0x61 : 0x62);
  Json contacts = Json::array();
  for (const auto& w : walls) {
    auto box = w.at("box");
    WallBounds wall{box[0], box[1], box[2], box[3]};
    if (!zelda3::PatternIntersects(wall, b))
      continue;
    auto contact = w;
    contact["matching_face"] = (w["id"] == face || w["id"] == face + 2);
    contacts.push_back(std::move(contact));
  }
  return contacts;
}

absl::StatusOr<Json> ReadPattern(Rom* rom, int id, bool oracle, int pot_count) {
  ASSIGN_OR_RETURN(auto stream, zelda3::ReadDungeonObjectStream(*rom, id));
  auto room =
      zelda3::LoadRoomFromRomWithObjectStream(rom, id, stream.encoded_stream);
  Json entries = Json::array(), rails = Json::array();
  std::vector<WallBounds> rail_bounds;
  if (oracle) {
    ASSIGN_OR_RETURN(auto collision, zelda3::CollisionRailBounds(rom, id));
    for (const auto& row : collision) {
      rails.push_back({{"source", row.label}, {"box", Box(row.bounds)}});
      rail_bounds.push_back(row.bounds);
    }
  }
  ASSIGN_OR_RETURN(auto shape,
                   zelda3::ReadFixedLayoutShape(*rom, room.layout_id()));
  Json layout_walls = Json::array(), wall_faces = Json::array();
  zelda3::RoomLayout fixed(rom);
  RETURN_IF_ERROR(fixed.LoadLayout(room.layout_id()));
  for (const auto& o : fixed.GetObjects()) {
    auto d = zelda3::DescribePatternObject(o, oracle);
    if (!d.ok())
      return d.status();
    Json entry = {{"id", o.id_},
                  {"size", o.size()},
                  {"anchor", {o.x(), o.y()}},
                  {"list", o.GetLayerValue()},
                  {"box", Box(d->bounds)},
                  {"source", "fixed-layout"}};
    layout_walls.push_back(entry);
    if (d->role == "wall")
      wall_faces.push_back(entry);
  }
  std::map<std::string, int> counts;
  std::vector<std::optional<WallBounds>> footprints;
  auto add = [&](Json e, std::optional<WallBounds> b) {
    ++counts[e.at("role").get<std::string>()];
    if (b)
      e["box"] = Box(*b);
    footprints.push_back(b);
    entries.push_back(std::move(e));
  };
  for (const auto& o : room.GetTileObjects()) {
    Json e = {{"id", o.id_},
              {"size", o.size()},
              {"list", o.GetLayerValue()},
              {"anchor", {o.x(), o.y()}},
              {"editor_index", entries.size()}};
    if (!zelda3::UsesRoomObjectStream(o)) {
      e["role"] = "ancillary-object";
      add(e, WallBounds{o.x(), o.y(), 2, 2});
      continue;
    }
    if (o.is_expanded_) {
      e["expanded_id"] = o.expanded_id_;
      e["expanded_flags"] = o.expanded_flags_;
    }
    auto description = zelda3::DescribePatternObject(o, oracle);
    if (!description.ok()) {
      e["role"] = "unmeasured";
      e["reason"] = std::string(description.status().message());
      add(e, std::nullopt);
      continue;
    }
    const auto& d = *description;
    if (zelda3::IsLayoutFloor(o)) {
      const auto fit = shape.Check(id, d.bounds, false);
      if (!fit.ok())
        e["layout_conflict"] = std::string(fit.message());
    }
    e["role"] = d.role;
    e["name"] = d.name;
    if (d.role == "wall")
      wall_faces.push_back({{"id", o.id_},
                            {"index", entries.size()},
                            {"list", o.GetLayerValue()},
                            {"box", Box(d.bounds)},
                            {"source", "authored"}});
    if (d.role == "cart-rail") {
      e["ports_n1_s2_w4_e8"] =
          zelda3::MinecartTrackVisualDirMask(o.id_, o.size());
      rail_bounds.push_back(d.bounds);
    }
    add(e, d.bounds);
  }
  for (const auto& door : room.GetDoors()) {
    const auto [x, y, w, h] = door.GetEditorBounds();
    Json entry = {{"role", "door"},
                  {"slot", door.position},
                  {"wall_contacts", DoorContacts(wall_faces, door)},
                  {"type", static_cast<int>(door.type)},
                  {"name", std::string(door.GetTypeName())},
                  {"facing", std::string(door.GetDirectionName())}};
    auto fit = zelda3::CheckDoorLayout(
        *rom, id, room.layout_id(), door.direction, door.position, door.type);
    if (!fit.ok())
      entry["layout_conflict"] = std::string(fit.message());
    add(std::move(entry), WallBounds{x / 8, y / 8, w / 8, h / 8});
  }
  room.LoadSprites(false);
  for (const auto& s : room.GetSprites())
    add({{"role", "sprite"},
         {"id", s.id()},
         {"subtype", s.subtype()},
         {"layer", s.layer()},
         {"key_drop", s.key_drop()}},
        WallBounds{2 * s.x(), 2 * s.y(), 2, 2});
  Json items = Json::array();
  if (id < pot_count) {
    room.LoadPotItems();
    for (const auto& item : room.GetPotItems())
      items.push_back({{"x", item.GetPixelX() / 8},
                       {"y", item.GetPixelY() / 8},
                       {"position", item.position},
                       {"item", item.item}});
  }
  for (size_t i = 0; i < entries.size(); ++i) {
    if (!footprints[i] || rail_bounds.empty() ||
        entries[i]["role"] == "cart-rail")
      continue;
    const auto b = *footprints[i];
    int best = 1000;
    for (auto r : rail_bounds) {
      int dx = AxisGap(b.x, b.width, r.x, r.width),
          dy = AxisGap(b.y, b.height, r.y, r.height);
      if (dx + dy > best ||
          (dx + dy == best && !zelda3::PatternIntersects(b, r)))
        continue;
      best = dx + dy;
      entries[i]["nearest_rail"] = {
          {"box", Box(r)},
          {"gap_x", dx},
          {"gap_y", dy},
          {"overlap", zelda3::PatternIntersects(b, r)}};
      if (best == 0 && zelda3::PatternIntersects(b, r))
        break;
    }
  }
  return Json{{"room", id},
              {"fixed_layout_objects", layout_walls},
              {"floor1", room.floor1()},
              {"floor2", room.floor2()},
              {"palette", room.palette()},
              {"blockset", room.blockset()},
              {"spriteset", room.spriteset()},
              {"layout", room.layout_id()},
              {"counts", counts},
              {"entries", entries},
              {"collision_rail_runs", rails},
              {"pot_item_table_available", id < pot_count},
              {"pot_payloads", items}};
}
}  // namespace
absl::Status DungeonRoomPatterns::Execute(Rom* rom,
                                          const resources::ArgumentParser& p,
                                          resources::OutputFormatter& f) {
  ASSIGN_OR_RETURN(auto layout,
                   zelda3::ResolveDungeonRoomLayout(rom->vector()));
  std::vector<int> ids;
  if (p.HasFlag("all")) {
    for (int id = 0; id < layout.room_count; ++id)
      ids.push_back(id);
  } else {
    std::set<int> seen;
    const auto fields = *p.GetString("rooms");
    for (auto field : absl::StrSplit(fields, ',')) {
      int id;
      if (!util::ParseHexString(std::string(field), &id) ||
          !layout.contains_room(id) || !seen.insert(id).second)
        return absl::InvalidArgumentError(
            "Expected distinct room IDs within ROM capacity");
      ids.push_back(id);
    }
  }
  Json samples = Json::array(), families = Json::object(),
       trim_examples = Json::array();
  std::optional<WallBounds> crop;
  Json assembly = Json::array();
  if (auto input = p.GetString("assembly")) {
    if (ids.size() != 1)
      return absl::InvalidArgumentError("Choose one donor room for --assembly");
    std::vector<std::string> fields = absl::StrSplit(*input, ',');
    std::array<int, 4> v{};
    if (fields.size() != 4)
      return absl::InvalidArgumentError(
          "Assembly needs x,y,width,height in Tile8");
    for (int n = 0; n < 4; ++n)
      if (!absl::SimpleAtoi(fields[n], &v[n]) || v[n] < 0 || v[n] > 64)
        return absl::InvalidArgumentError("Invalid Tile8 assembly coordinate");
    if (!v[2] || !v[3] || v[0] + v[2] > 64 || v[1] + v[3] > 64)
      return absl::InvalidArgumentError("Assembly must fit within one room");
    crop = WallBounds{v[0], v[1], v[2], v[3]};
  }
  for (int id : ids) {
    ASSIGN_OR_RETURN(auto data, ReadPattern(rom, id, p.HasFlag("oracle-rails"),
                                            layout.pot_item_room_count()));
    for (auto [role, count] : data["counts"].items()) {
      if (!families.contains(role))
        families[role] = {{"placements", 0}, {"donor_rooms", Json::array()}};
      auto& family = families[role];
      family["placements"] = family.value("placements", 0) + count.get<int>();
      family["donor_rooms"].push_back(id);
    }
    for (const auto& e : data["entries"]) {
      if (e["role"] == "carpet-trim" && e.contains("nearest_rail"))
        trim_examples.push_back({{"room", id},
                                 {"box", e["box"]},
                                 {"index", e["editor_index"]},
                                 {"list", e["list"]},
                                 {"rail", e["nearest_rail"]}});
      if (crop && e.contains("box")) {
        const auto& box = e["box"];
        WallBounds b{box[0], box[1], box[2], box[3]};
        if (!zelda3::PatternIntersects(b, *crop))
          continue;
        auto member = e;
        member["relative_box_origin"] = {b.x - crop->x, b.y - crop->y};
        member["fully_contained"] = b.x >= crop->x && b.y >= crop->y &&
                                    b.x + b.width <= crop->x + crop->width &&
                                    b.y + b.height <= crop->y + crop->height;
        assembly.push_back(std::move(member));
      }
    }
    if (!p.HasFlag("summary-only"))
      samples.push_back(std::move(data));
  }
  const auto& bytes = rom->vector();
  f.AddField("version", 1);
  f.AddField("rom_sha256",
             core::ComputeSourceArtifactSha256(std::string_view(
                 reinterpret_cast<const char*>(bytes.data()), bytes.size())));
  f.AddField("room_capacity", layout.room_count);
  f.AddField("oracle_rails", p.HasFlag("oracle-rails"));
  f.AddField("units",
             "Tile8; box=[x,y,width,height]; gaps count clear tiles between "
             "bounding boxes");
  f.AddField("rooms_scanned", static_cast<int>(ids.size()));
  f.AddField("count_basis",
             "placements per selected room slot, including aliases; gaps and "
             "layer contacts are observations");
  f.AddRawJsonField("families", families.dump());
  f.AddRawJsonField("trim_near_rails", trim_examples.dump());
  if (crop)
    f.AddRawJsonField("assembly", Json({{"room", ids.front()},
                                        {"crop", Box(*crop)},
                                        {"members", assembly}})
                                      .dump());
  if (!p.HasFlag("summary-only"))
    f.AddRawJsonField("rooms", samples.dump());
  return absl::OkStatus();
}
}  // namespace yaze::cli::handlers
