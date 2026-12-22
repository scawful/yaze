#include "core/dungeon_registry_edit.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "util/file_util.h"
#include "util/json.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::core {

#if defined(YAZE_WITH_JSON)
namespace {

// Key order and unknown fields must survive a round trip.
using OrderedJson = nlohmann::ordered_json;

constexpr char kParked[] = "_parked";
constexpr char kParkedFrom[] = "parked_from";
constexpr char kKind[] = "kind";
constexpr std::string_view kNameSeparator = " — ";
constexpr std::array<const char*, 4> kRowKinds = {
    "stairs", "holewarps", "doors", "overworld_entrances"};

int ParseRoomId(const OrderedJson& value) {
  int id = -1;
  if (value.is_number_integer())
    return value.get<int>();
  if (value.is_string() &&
      absl::SimpleHexAtoi(value.get_ref<const std::string&>(), &id))
    return id;
  return -1;
}

int RoomIdOf(const OrderedJson& object, const char* key) {
  const auto it = object.find(key);
  return it == object.end() ? -1 : ParseRoomId(*it);
}

std::string FormatRoomId(int room_id) {
  return absl::StrFormat("0x%02X", room_id);
}

std::string DefaultRoomName(int room_id) {
  return absl::StrFormat("Room $%03X", room_id);
}

std::string TextOf(const OrderedJson& object, const char* key) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>()
                                               : std::string();
}

std::pair<std::string, std::string> SplitName(const std::string& name) {
  const auto at = name.find(kNameSeparator);
  if (at == std::string::npos)
    return {"", name};
  return {name.substr(0, at), name.substr(at + kNameSeparator.size())};
}

// Some dungeons label rooms with a different prefix than their own name
// (JABU uses "Inside Lord Jabu-Jabu"). Follow the prefix most rooms use.
std::string RoomNamePrefix(const OrderedJson& dungeon) {
  std::map<std::string, int> counts;
  std::string best = TextOf(dungeon, "name");
  int best_count = 0;
  for (const auto& room : dungeon.at("rooms")) {
    const auto prefix = SplitName(TextOf(room, "name")).first;
    if (!prefix.empty() && ++counts[prefix] > best_count) {
      best = prefix;
      best_count = counts[prefix];
    }
  }
  return best;
}

struct Document {
  OrderedJson root;
  std::string_view source;
  std::map<int, size_t> owner;

  OrderedJson& dungeons() { return root["dungeons"]; }
  OrderedJson* OwnerOf(int room_id) {
    const auto it = owner.find(room_id);
    return it == owner.end() ? nullptr : &dungeons()[it->second];
  }
  OrderedJson& Parked(const char* list) {
    auto& parked = root[kParked];
    if (!parked.is_object())
      parked = OrderedJson::object();
    auto& rows = parked[list];
    if (!rows.is_array())
      rows = OrderedJson::array();
    return rows;
  }
  std::string Finish() {
    if (auto it = root.find(kParked); it != root.end()) {
      for (const char* list : {"rooms", "links"}) {
        if (auto rows = it->find(list); rows != it->end() && rows->empty())
          it->erase(rows);
      }
      if (it->empty())
        root.erase(it);
    }
    std::string text = root.dump(2);
    if (absl::EndsWith(source, "\n"))
      text += '\n';
    return text;
  }
};

absl::Status IndexOwners(Document& doc) {
  doc.owner.clear();
  for (size_t i = 0; i < doc.dungeons().size(); ++i) {
    for (const auto& room : doc.dungeons()[i].at("rooms")) {
      const int id = RoomIdOf(room, "id");
      if (id < 0)
        return absl::FailedPreconditionError(absl::StrFormat(
            "The dungeon list has a room without a number in %s.",
            TextOf(doc.dungeons()[i], "name")));
      if (!doc.owner.emplace(id, i).second)
        return absl::FailedPreconditionError(absl::StrFormat(
            "Room $%03X is listed twice in the dungeon list.", id));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<Document> Open(std::string_view contents) {
  Document doc;
  doc.source = contents;
  doc.root = OrderedJson::parse(contents, nullptr, false);
  if (doc.root.is_discarded() || !doc.root.is_object() ||
      !doc.root.contains("dungeons") || !doc.root["dungeons"].is_array())
    return absl::FailedPreconditionError("The dungeon list can't be read.");
  for (auto& dungeon : doc.dungeons()) {
    if (!dungeon.is_object())
      return absl::FailedPreconditionError("The dungeon list can't be read.");
    if (!dungeon.contains("rooms"))
      dungeon["rooms"] = OrderedJson::array();
    if (!dungeon["rooms"].is_array())
      return absl::FailedPreconditionError("The dungeon list can't be read.");
  }
  RETURN_IF_ERROR(IndexOwners(doc));
  return doc;
}

absl::Status CheckRoom(int room_id) {
  if (room_id < 0 || room_id >= zelda3::kMaxExpandedDungeonRooms)
    return absl::InvalidArgumentError(
        absl::StrFormat("$%03X is not a dungeon room.", room_id));
  return absl::OkStatus();
}

std::pair<int, int> RowKey(const OrderedJson& row) {
  if (row.contains("room_id"))
    return {RoomIdOf(row, "room_id"), RoomIdOf(row, "entrance_id")};
  return {RoomIdOf(row, "from"), RoomIdOf(row, "to")};
}

template <typename Key>
void InsertSorted(OrderedJson& rows, OrderedJson row, Key key) {
  const auto value = key(row);
  auto at = rows.begin();
  while (at != rows.end() && !(value < key(*at)))
    ++at;
  rows.insert(at, std::move(row));
}

void InsertRoom(OrderedJson& rooms, OrderedJson room) {
  InsertSorted(rooms, std::move(room),
               [](const OrderedJson& r) { return RoomIdOf(r, "id"); });
}

std::optional<OrderedJson> TakeRoom(OrderedJson& rooms, int room_id) {
  for (auto it = rooms.begin(); it != rooms.end(); ++it) {
    if (RoomIdOf(*it, "id") == room_id) {
      OrderedJson room = std::move(*it);
      rooms.erase(it);
      return room;
    }
  }
  return std::nullopt;
}

// Dungeon index that owns every room the row names, or nothing.
std::optional<size_t> HomeOf(const Document& doc, const OrderedJson& row) {
  const auto owner = [&](const char* key) -> std::optional<size_t> {
    const auto it = doc.owner.find(RoomIdOf(row, key));
    return it == doc.owner.end() ? std::nullopt : std::optional(it->second);
  };
  if (row.contains("room_id"))
    return owner("room_id");
  const auto from = owner("from");
  return from == owner("to") ? from : std::nullopt;
}

// Puts every connection naming `rooms` where both of its ends now live.
void Rehome(Document& doc, const std::set<int>& rooms,
            DungeonRegistryEdit& edit) {
  const auto touches = [&](const OrderedJson& row) {
    return rooms.contains(RoomIdOf(row, "from")) ||
           rooms.contains(RoomIdOf(row, "to")) ||
           rooms.contains(RoomIdOf(row, "room_id"));
  };
  struct Moving {
    std::string kind;
    OrderedJson row;
    bool was_parked;
  };
  std::vector<Moving> moving;
  for (size_t i = 0; i < doc.dungeons().size(); ++i) {
    auto& dungeon = doc.dungeons()[i];
    for (const char* kind : kRowKinds) {
      auto rows = dungeon.find(kind);
      if (rows == dungeon.end() || !rows->is_array())
        continue;
      for (auto it = rows->begin(); it != rows->end();) {
        if (touches(*it) && HomeOf(doc, *it) != i) {
          moving.push_back({kind, std::move(*it), false});
          it = rows->erase(it);
        } else {
          ++it;
        }
      }
    }
  }
  if (doc.root.contains(kParked)) {
    auto& links = doc.Parked("links");
    for (auto it = links.begin(); it != links.end();) {
      if (touches(*it) && HomeOf(doc, *it).has_value()) {
        std::string kind = TextOf(*it, kKind);
        it->erase(kKind);
        moving.push_back({std::move(kind), std::move(*it), true});
        it = links.erase(it);
      } else {
        ++it;
      }
    }
  }
  for (auto& [kind, row, was_parked] : moving) {
    if (const auto home = HomeOf(doc, row)) {
      auto& rows = doc.dungeons()[*home][kind];
      if (!rows.is_array())
        rows = OrderedJson::array();
      InsertSorted(rows, std::move(row), RowKey);
      edit.restored += was_parked;
    } else {
      OrderedJson parked = {{kKind, kind}};
      parked.update(row);
      doc.Parked("links").push_back(std::move(parked));
      ++edit.parked;
    }
  }
}

void DropFromClusters(OrderedJson& dungeon, int room_id) {
  auto clusters = dungeon.find("spatial_clusters");
  if (clusters == dungeon.end() || !clusters->is_array())
    return;
  for (auto& cluster : *clusters) {
    if (!cluster.is_object() || !cluster.contains("rooms"))
      continue;
    auto& rooms = cluster["rooms"];
    for (auto it = rooms.begin(); it != rooms.end();)
      it = ParseRoomId(*it) == room_id ? rooms.erase(it) : std::next(it);
  }
}

absl::StatusOr<size_t> AddDungeon(Document& doc, const NewDungeon& create) {
  const std::string id =
      absl::AsciiStrToUpper(absl::StripAsciiWhitespace(create.id));
  const std::string name(absl::StripAsciiWhitespace(create.name));
  if (id.empty() || id.size() > 8 ||
      !std::all_of(id.begin(), id.end(),
                   [](unsigned char c) { return std::isalnum(c); }))
    return absl::InvalidArgumentError(
        "Use a short code of 1 to 8 letters or numbers.");
  if (name.empty())
    return absl::InvalidArgumentError("Name the dungeon.");
  for (const auto& dungeon : doc.dungeons()) {
    if (absl::EqualsIgnoreCase(TextOf(dungeon, "id"), id))
      return absl::AlreadyExistsError(
          absl::StrFormat("%s is already %s.", id, TextOf(dungeon, "name")));
    if (absl::EqualsIgnoreCase(TextOf(dungeon, "name"), name))
      return absl::AlreadyExistsError(
          absl::StrFormat("%s is already in the list.", name));
  }
  OrderedJson dungeon;
  dungeon["id"] = id;
  dungeon["name"] = name;
  dungeon["vanilla_name"] = "";
  dungeon["crystal_bit"] = nullptr;
  for (const char* key : {"rooms", "stairs", "holewarps", "doors"})
    dungeon[key] = OrderedJson::array();
  dungeon["features"] = OrderedJson::object();
  dungeon["overworld_entrances"] = OrderedJson::array();
  doc.dungeons().push_back(std::move(dungeon));
  return doc.dungeons().size() - 1;
}

absl::StatusOr<DungeonRegistryEdit> PlanAssignment(
    std::string_view contents, int room_id, std::string_view dungeon_id,
    const DungeonRegistryRoomFacts& facts,
    const std::optional<NewDungeon>& create) {
  RETURN_IF_ERROR(CheckRoom(room_id));
  ASSIGN_OR_RETURN(auto doc, Open(contents));
  DungeonRegistryEdit edit;
  edit.before = edit.after = std::string(contents);

  std::optional<size_t> target;
  if (create.has_value()) {
    ASSIGN_OR_RETURN(target, AddDungeon(doc, *create));
  } else if (!dungeon_id.empty()) {
    for (size_t i = 0; i < doc.dungeons().size(); ++i) {
      if (TextOf(doc.dungeons()[i], "id") == dungeon_id)
        target = i;
    }
    if (!target.has_value())
      return absl::NotFoundError(
          absl::StrFormat("%s is not in the dungeon list.", dungeon_id));
  }

  auto* source = doc.OwnerOf(room_id);
  const std::string source_id = source ? TextOf(*source, "id") : "";
  if (source)
    edit.from_dungeon = TextOf(*source, "name");
  if (target)
    edit.to_dungeon = TextOf(doc.dungeons()[*target], "name");
  if (target ? source == &doc.dungeons()[*target] : source == nullptr)
    return edit;

  std::optional<OrderedJson> room;
  if (source) {
    room = TakeRoom((*source)["rooms"], room_id);
    DropFromClusters(*source, room_id);
  } else if (doc.root.contains(kParked)) {
    room = TakeRoom(doc.Parked("rooms"), room_id);
  }

  if (target) {
    auto& dungeon = doc.dungeons()[*target];
    if (!room) {
      room = OrderedJson{{"id", FormatRoomId(room_id)},
                         {"name", facts.name},
                         {"grid_row", room_id >> 4},
                         {"grid_col", room_id & 0x0F},
                         {"type", "normal"},
                         {"palette", facts.palette},
                         {"blockset", facts.blockset},
                         {"spriteset", facts.spriteset},
                         {"tag1", facts.tag1},
                         {"tag2", facts.tag2}};
    }
    const std::string home = TextOf(*room, kParkedFrom);
    room->erase(kParkedFrom);
    // A room set aside and returned to the same dungeon comes back as it was.
    if (home.empty() || home != TextOf(dungeon, "id")) {
      std::string label = SplitName(TextOf(*room, "name")).second;
      if (label.empty())
        label = DefaultRoomName(room_id);
      (*room)["name"] =
          RoomNamePrefix(dungeon) + std::string(kNameSeparator) + label;
      room->erase("floor");  // Floors are numbered per dungeon.
    }
    InsertRoom(dungeon["rooms"], std::move(*room));
  } else {
    (*room)[kParkedFrom] = source_id;
    InsertRoom(doc.Parked("rooms"), std::move(*room));
  }

  RETURN_IF_ERROR(IndexOwners(doc));
  Rehome(doc, {room_id}, edit);
  edit.after = doc.Finish();
  return edit;
}

absl::StatusOr<DungeonRegistryEdit> PlanSwap(std::string_view contents,
                                             int first, int second) {
  RETURN_IF_ERROR(CheckRoom(first));
  RETURN_IF_ERROR(CheckRoom(second));
  if (first == second)
    return absl::InvalidArgumentError("Choose two different rooms.");
  ASSIGN_OR_RETURN(auto doc, Open(contents));
  DungeonRegistryEdit edit;
  edit.before = edit.after = std::string(contents);
  if (auto* owner = doc.OwnerOf(first))
    edit.from_dungeon = TextOf(*owner, "name");
  if (auto* owner = doc.OwnerOf(second))
    edit.to_dungeon = TextOf(*owner, "name");

  const auto other = [&](int id) {
    return id == first ? second : id == second ? first : id;
  };
  bool listed = false;
  const auto renumber = [&](OrderedJson& rooms) {
    std::vector<OrderedJson> moved;
    for (const int id : {first, second}) {
      auto room = TakeRoom(rooms, id);
      if (!room)
        continue;
      const int to = other(id);
      (*room)["id"] = FormatRoomId(to);
      if (room->contains("grid_row"))
        (*room)["grid_row"] = to >> 4;
      if (room->contains("grid_col"))
        (*room)["grid_col"] = to & 0x0F;
      auto [prefix, label] = SplitName(TextOf(*room, "name"));
      if (label == DefaultRoomName(id)) {
        (*room)["name"] =
            (prefix.empty() ? "" : prefix + std::string(kNameSeparator)) +
            DefaultRoomName(to);
      }
      moved.push_back(std::move(*room));
    }
    for (auto& room : moved)
      InsertRoom(rooms, std::move(room));
    listed |= !moved.empty();
  };
  // Header destinations travel with the room; what points at it does not.
  const auto reroute = [&](OrderedJson& row) {
    const int from = RoomIdOf(row, "from");
    if (from == first || from == second)
      row["from"] = FormatRoomId(other(from));
  };
  for (auto& dungeon : doc.dungeons()) {
    renumber(dungeon["rooms"]);
    for (const char* kind : {"stairs", "holewarps"}) {
      if (auto rows = dungeon.find(kind);
          rows != dungeon.end() && rows->is_array())
        for (auto& row : *rows)
          reroute(row);
    }
    if (auto clusters = dungeon.find("spatial_clusters");
        clusters != dungeon.end() && clusters->is_array()) {
      for (auto& cluster : *clusters) {
        if (!cluster.is_object() || !cluster.contains("rooms"))
          continue;
        for (auto& id : cluster["rooms"]) {
          const int room = ParseRoomId(id);
          if (room == first || room == second)
            id = FormatRoomId(other(room));
        }
      }
    }
  }
  if (doc.root.contains(kParked)) {
    renumber(doc.Parked("rooms"));
    for (auto& row : doc.Parked("links")) {
      const auto kind = TextOf(row, kKind);
      if (kind == "stairs" || kind == "holewarps")
        reroute(row);
    }
  }
  if (!listed)
    return edit;
  RETURN_IF_ERROR(IndexOwners(doc));
  Rehome(doc, {first, second}, edit);
  edit.after = doc.Finish();
  return edit;
}

// Wrongly typed fields surface as nlohmann exceptions.
template <typename Fn>
auto Guarded(Fn&& plan) -> decltype(plan()) {
  try {
    return plan();
  } catch (const std::exception& error) {
    return absl::FailedPreconditionError(
        absl::StrFormat("The dungeon list can't be edited: %s", error.what()));
  }
}

}  // namespace

absl::StatusOr<DungeonRegistryEdit> PlanDungeonRoomAssignment(
    std::string_view contents, int room_id, std::string_view dungeon_id,
    const DungeonRegistryRoomFacts& facts,
    const std::optional<NewDungeon>& create) {
  return Guarded([&] {
    return PlanAssignment(contents, room_id, dungeon_id, facts, create);
  });
}

absl::StatusOr<DungeonRegistryEdit> PlanDungeonRoomSwap(
    std::string_view contents, int first, int second) {
  return Guarded([&] { return PlanSwap(contents, first, second); });
}

std::vector<std::string> DungeonFeaturesNamingRoom(std::string_view contents,
                                                   int room_id) {
  std::vector<std::string> names;
  const auto root = OrderedJson::parse(contents, nullptr,
                                       /*allow_exceptions=*/false);
  if (!root.is_object() || !root.contains("dungeons") ||
      !root["dungeons"].is_array())
    return names;
  for (const auto& dungeon : root["dungeons"]) {
    if (!dungeon.is_object() || !dungeon.contains("features") ||
        !dungeon["features"].is_object())
      continue;
    const auto id = dungeon.find("id");
    for (const auto& [name, feature] : dungeon["features"].items()) {
      if (!feature.is_object() || !feature.contains("rooms") ||
          !feature["rooms"].is_array())
        continue;
      const auto& rooms = feature["rooms"];
      if (std::none_of(rooms.begin(), rooms.end(), [&](const auto& room) {
            return ParseRoomId(room) == room_id;
          }))
        continue;
      names.push_back(
          id != dungeon.end() && id->is_string()
              ? absl::StrFormat("%s %s", id->get<std::string>(), name)
              : name);
    }
  }
  return names;
}

#else

std::vector<std::string> DungeonFeaturesNamingRoom(std::string_view, int) {
  return {};
}

absl::StatusOr<DungeonRegistryEdit> PlanDungeonRoomAssignment(
    std::string_view, int, std::string_view, const DungeonRegistryRoomFacts&,
    const std::optional<NewDungeon>&) {
  return absl::UnimplementedError("This build can't edit the dungeon list.");
}

absl::StatusOr<DungeonRegistryEdit> PlanDungeonRoomSwap(std::string_view, int,
                                                        int) {
  return absl::UnimplementedError("This build can't edit the dungeon list.");
}

#endif

absl::StatusOr<std::string> ReadDungeonRegistry(
    const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open())
    return absl::NotFoundError("This project has no dungeon list.");
  std::string contents((std::istreambuf_iterator<char>(file)),
                       std::istreambuf_iterator<char>());
  if (file.bad())
    return absl::DataLossError("The dungeon list can't be read.");
  return contents;
}

absl::Status PublishDungeonRegistry(const std::filesystem::path& path,
                                    std::string_view expected,
                                    std::string_view replacement) {
  ASSIGN_OR_RETURN(const auto current, ReadDungeonRegistry(path));
  if (current != expected)
    return absl::AbortedError("The dungeon list changed on disk. Try again.");
  if (expected == replacement)
    return absl::OkStatus();
  return util::ReplaceFileWithBackup(path, replacement, "");
}

}  // namespace yaze::core
