#include "cli/handlers/game/dungeon_sprite_audits.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "cli/util/hex_util.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_sheet_slots.h"

namespace yaze::cli::handlers {
namespace {

int DamageClass(uint8_t bump) {
  return bump & 0x0F;
}

int PrizePack(uint8_t prize) {
  return prize & 0x0F;
}

bool IsEnemy(const SpriteProperty& property, bool overlord) {
  return !overlord && property.hp > 0 && property.hp < 255;
}

std::string Hex2(int id) {
  return absl::StrFormat("0x%02X", id);
}

std::string HexRoom(int id) {
  return absl::StrFormat("0x%03X", id);
}

absl::StatusOr<int> OptionalPositive(const resources::ArgumentParser& parser,
                                     absl::string_view name, int fallback) {
  const auto raw = parser.GetString(std::string(name));
  if (!raw.has_value() || raw->empty())
    return fallback;
  ASSIGN_OR_RETURN(const int value, parser.GetInt(std::string(name)));
  if (value < 1) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--%s must be a positive integer", name));
  }
  return value;
}

absl::StatusOr<std::optional<int>> OptionalHex(
    const resources::ArgumentParser& parser, absl::string_view name, int max_id,
    absl::string_view label) {
  const auto raw = parser.GetString(std::string(name));
  if (!raw.has_value() || raw->empty())
    return std::optional<int>{};
  int value = -1;
  if (!util::ParseHexString(*raw, &value) || value < 0 || value > max_id) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--%s must be a hex %s", name, label));
  }
  return std::optional<int>{value};
}

bool OwnerMatches(const std::string& owner, const std::string& filter) {
  if (filter.empty() || owner == filter)
    return true;
  std::string text = filter;
  if (!text.empty() && (text[0] == '$'))
    text.erase(text.begin());
  int id = 0;
  if (util::ParseHexString(text, &id)) {
    return owner == absl::StrFormat("ID%02X", id);
  }
  return false;
}

struct TypeAccum {
  int hp = 0;
  int damage = 0;
  int prize_pack = 0;
  int key_drop_count = 0;
  std::vector<EncounterPlacement> placements;
};

std::vector<EnemyRollup> FinishRollups(std::map<int, TypeAccum>* types,
                                       int* enemy_count, int* hp_sum,
                                       int* damage_sum, int* max_hp,
                                       int* max_damage) {
  std::vector<EnemyRollup> rollups;
  for (auto& [id, accum] : *types) {
    EnemyRollup rollup;
    rollup.sprite_id = id;
    rollup.count = static_cast<int>(accum.placements.size());
    rollup.hp = accum.hp;
    rollup.damage = accum.damage;
    rollup.prize_pack = accum.prize_pack;
    rollup.hp_sum = accum.hp * rollup.count;
    rollup.damage_sum = accum.damage * rollup.count;
    rollup.key_drop_count = accum.key_drop_count;
    rollup.placements = std::move(accum.placements);
    *enemy_count += rollup.count;
    *hp_sum += rollup.hp_sum;
    *damage_sum += rollup.damage_sum;
    *max_hp = std::max(*max_hp, rollup.hp);
    *max_damage = std::max(*max_damage, rollup.damage);
    rollups.push_back(std::move(rollup));
  }
  return rollups;
}

void AccumulateEnemy(const EncounterSprite& sprite,
                     const std::array<SpriteProperty, 256>& properties,
                     std::map<int, TypeAccum>* types) {
  if (sprite.id < 0 || sprite.id > 255)
    return;
  const SpriteProperty& property = properties[sprite.id];
  if (!IsEnemy(property, sprite.overlord))
    return;
  TypeAccum& accum = (*types)[sprite.id];
  accum.hp = property.hp;
  accum.damage = DamageClass(property.bump);
  accum.prize_pack = PrizePack(property.prize);
  if (sprite.key_drop > 0)
    ++accum.key_drop_count;
  accum.placements.push_back({sprite.x, sprite.y, sprite.key_drop});
}

void AddCountSpikes(const std::vector<EnemyRollup>& enemies, int spike_count,
                    std::vector<std::string>* reasons) {
  for (const EnemyRollup& enemy : enemies) {
    if (enemy.count >= spike_count) {
      reasons->push_back(
          absl::StrFormat("count:%s>=%d", Hex2(enemy.sprite_id), spike_count));
    }
  }
}

absl::Status ReadProperties(const Rom& rom,
                            std::array<SpriteProperty, 256>* out) {
  for (int id = 0; id < 256; ++id) {
    ASSIGN_OR_RETURN((*out)[id].hp, rom.ReadByte(kSpriteHealthPc + id));
    ASSIGN_OR_RETURN((*out)[id].bump, rom.ReadByte(kSpriteBumpPc + id));
    ASSIGN_OR_RETURN((*out)[id].prize, rom.ReadByte(kSpritePrizePackPc + id));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::array<uint8_t, 4>> ReadSpritesetValues(const Rom& rom,
                                                           int spriteset) {
  std::array<uint8_t, 4> values{};
  const int index = spriteset + kUnderworldSpritesetBase;
  if (spriteset < 0 || index < 0 || index >= kSpritesetCount) {
    return absl::OutOfRangeError(
        absl::StrFormat("spriteset 0x%02X is outside 0x00-0x%02X", spriteset,
                        kSpritesetCount - kUnderworldSpritesetBase - 1));
  }
  const int pc = kSpritesetTablePc + index * 4;
  for (int i = 0; i < 4; ++i) {
    ASSIGN_OR_RETURN(values[i], rom.ReadByte(pc + i));
  }
  return values;
}

SpriteDrawCost CostForSprite(int sprite_id, const SpriteProperty& property) {
  SpriteDrawCost cost;
  if (const zelda3::SpriteOamLayout* layout =
          zelda3::SpriteOamRegistry::GetLayout(
              static_cast<uint8_t>(sprite_id))) {
    cost.oam = static_cast<int>(layout->tiles.size());
    cost.cost = 0;
    for (const auto& tile : layout->tiles) {
      cost.cost += tile.size_16x16 ? 4 : 1;
    }
    if (const auto sheets = zelda3::SpriteOamRegistry::GetRequiredSheets(
            static_cast<uint8_t>(sprite_id));
        sheets.has_value()) {
      for (uint8_t sheet : *sheets) {
        if (sheet != 0)
          cost.required_sheets.push_back(sheet);
      }
    }
    return cost;
  }
  const bool enemy = IsEnemy(property, false);
  cost.oam = enemy ? 2 : 1;
  cost.cost = enemy ? 4 : 1;
  return cost;
}

void EmitRollups(resources::OutputFormatter& formatter,
                 const std::vector<EnemyRollup>& enemies) {
  formatter.BeginArray("enemies");
  for (const EnemyRollup& enemy : enemies) {
    formatter.BeginObject();
    formatter.AddField("sprite_id", Hex2(enemy.sprite_id));
    formatter.AddField("name", std::string(zelda3::ResolveSpriteName(
                                   static_cast<uint16_t>(enemy.sprite_id))));
    formatter.AddField("count", enemy.count);
    formatter.AddField("hp", enemy.hp);
    formatter.AddField("damage", enemy.damage);
    formatter.AddField("prize_pack", enemy.prize_pack);
    formatter.AddField("hp_sum", enemy.hp_sum);
    formatter.AddField("damage_sum", enemy.damage_sum);
    formatter.AddField("key_drop_count", enemy.key_drop_count);
    formatter.BeginArray("placements");
    for (const EncounterPlacement& placement : enemy.placements) {
      formatter.BeginObject();
      formatter.AddField("x", placement.x);
      formatter.AddField("y", placement.y);
      if (placement.key_drop > 0) {
        formatter.AddField("key_drop", placement.key_drop);
      }
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();
}

void EmitReasons(resources::OutputFormatter& formatter,
                 const std::vector<std::string>& reasons) {
  formatter.BeginArray("spike_reasons");
  for (const std::string& reason : reasons)
    formatter.AddArrayItem(reason);
  formatter.EndArray();
}

}  // namespace

EncounterCensus BuildEncounterCensus(
    const std::vector<EncounterRoom>& rooms,
    const std::vector<EncounterArea>& areas,
    const std::array<SpriteProperty, 256>& properties,
    const EncounterCensusOptions& options) {
  EncounterCensus census;
  for (const EncounterRoom& room : rooms) {
    std::map<int, TypeAccum> types;
    for (const EncounterSprite& sprite : room.sprites) {
      AccumulateEnemy(sprite, properties, &types);
    }
    if (types.empty())
      continue;
    RoomEncounterReport report;
    report.room_id = room.room_id;
    report.owner_id = room.owner_id;
    report.owner_name = room.owner_name;
    report.enemies =
        FinishRollups(&types, &report.enemy_count, &report.hp_sum,
                      &report.damage_sum, &report.max_hp, &report.max_damage);
    AddCountSpikes(report.enemies, options.spike_count, &report.spike_reasons);
    report.spike = !report.spike_reasons.empty();
    census.rooms.push_back(std::move(report));
  }
  std::sort(census.rooms.begin(), census.rooms.end(),
            [](const RoomEncounterReport& a, const RoomEncounterReport& b) {
              return a.room_id < b.room_id;
            });

  std::vector<std::string> owner_order;
  std::map<std::string, std::vector<RoomEncounterReport*>> groups;
  for (RoomEncounterReport& room : census.rooms) {
    if (room.owner_id.empty())
      continue;
    auto [it, inserted] = groups.try_emplace(room.owner_id);
    if (inserted)
      owner_order.push_back(room.owner_id);
    it->second.push_back(&room);
  }
  for (const std::string& owner_id : owner_order) {
    const auto& group = groups[owner_id];
    DungeonEncounterReport dungeon;
    dungeon.owner_id = owner_id;
    dungeon.owner_name = group.front()->owner_name;
    for (RoomEncounterReport* room : group) {
      dungeon.rooms.push_back(room->room_id);
      if (room->enemy_count <= 0)
        continue;
      ++dungeon.enemy_room_count;
      dungeon.enemy_count += room->enemy_count;
      dungeon.hp_sum += room->hp_sum;
      dungeon.damage_sum += room->damage_sum;
      if (room->hp_sum >= dungeon.max_room_hp) {
        dungeon.max_room_hp = room->hp_sum;
        dungeon.max_room_id = room->room_id;
      }
    }
    if (dungeon.enemy_room_count > 0) {
      dungeon.enemy_room_hp_mean = dungeon.hp_sum / dungeon.enemy_room_count;
    }
    if (dungeon.enemy_room_count >= 2 && dungeon.hp_sum > 0) {
      for (RoomEncounterReport* room : group) {
        if (room->hp_sum <= 0)
          continue;
        if (room->hp_sum * dungeon.enemy_room_count >= 2 * dungeon.hp_sum) {
          room->spike_reasons.push_back("hp_sum>=2x_dungeon_mean");
          room->spike = true;
        }
      }
    }
    for (RoomEncounterReport* room : group) {
      if (room->spike)
        dungeon.spike_rooms.push_back(room->room_id);
    }
    census.dungeons.push_back(std::move(dungeon));
  }

  for (const EncounterArea& area : areas) {
    std::map<int, TypeAccum> types;
    for (const EncounterSprite& sprite : area.sprites) {
      AccumulateEnemy(sprite, properties, &types);
    }
    if (types.empty())
      continue;
    AreaEncounterReport report;
    report.map_id = area.map_id;
    report.game_state = area.game_state;
    report.enemies =
        FinishRollups(&types, &report.enemy_count, &report.hp_sum,
                      &report.damage_sum, &report.max_hp, &report.max_damage);
    AddCountSpikes(report.enemies, options.spike_count, &report.spike_reasons);
    report.spike = !report.spike_reasons.empty();
    census.areas.push_back(std::move(report));
  }
  std::sort(census.areas.begin(), census.areas.end(),
            [](const AreaEncounterReport& a, const AreaEncounterReport& b) {
              if (a.map_id != b.map_id)
                return a.map_id < b.map_id;
              return a.game_state < b.game_state;
            });
  return census;
}

std::vector<RoomSpriteLoadReport> AuditSpriteLoads(
    const std::vector<RoomSpriteLoadInput>& rooms,
    const SpriteDrawLookup& lookup, const SpriteLoadThresholds& thresholds) {
  std::vector<RoomSpriteLoadReport> reports;
  for (const RoomSpriteLoadInput& room : rooms) {
    if (room.sprite_ids.empty() && room.spriteset_ok)
      continue;
    RoomSpriteLoadReport report;
    report.room_id = room.room_id;
    report.spriteset = room.spriteset;
    report.spriteset_ok = room.spriteset_ok;
    report.spriteset_values = room.spriteset_values;
    report.sheets = room.sheets;
    std::map<int, int> counts;
    for (int id : room.sprite_ids) {
      if (id < 0 || id > 255)
        continue;
      ++counts[id];
      ++report.sprite_count;
    }
    std::set<uint8_t> loaded(room.spriteset_values.begin(),
                             room.spriteset_values.end());
    std::set<uint8_t> missing_union;
    for (const auto& [id, count] : counts) {
      const SpriteDrawCost cost = lookup ? lookup(id) : SpriteDrawCost{};
      SpriteTypeLoad type;
      type.sprite_id = id;
      type.count = count;
      type.oam_each = cost.oam;
      type.cost_each = cost.cost;
      report.oam_estimate += cost.oam * count;
      report.cost_weight += cost.cost * count;
      if (!room.spriteset_ok) {
        type.missing_sheets = cost.required_sheets;
      } else {
        for (uint8_t sheet : cost.required_sheets) {
          if (sheet != 0 && loaded.count(sheet) == 0) {
            type.missing_sheets.push_back(sheet);
          }
        }
      }
      for (uint8_t sheet : type.missing_sheets)
        missing_union.insert(sheet);
      report.types.push_back(std::move(type));
    }
    report.missing_sheets.assign(missing_union.begin(), missing_union.end());
    report.missing_gfx = !room.spriteset_ok || !report.missing_sheets.empty();
    report.slow_risk = report.sprite_count >= thresholds.slow_sprites ||
                       report.oam_estimate >= thresholds.slow_oam ||
                       report.cost_weight >= thresholds.slow_cost;
    reports.push_back(std::move(report));
  }
  std::sort(reports.begin(), reports.end(),
            [](const RoomSpriteLoadReport& a, const RoomSpriteLoadReport& b) {
              return a.room_id < b.room_id;
            });
  return reports;
}

resources::CommandHandler::Descriptor
DungeonEncounterCensusCommandHandler::Describe() const {
  resources::CommandHandler::Descriptor descriptor;
  descriptor.display_name = GetName();
  descriptor.summary =
      "Per-room and per-dungeon enemy HP, damage and prize, plus overworld "
      "areas by game state. Flags repeated sprite ids and HP spikes.";
  descriptor.entries = {
      {"--room", "Limit the dungeon report to one room.", ""},
      {"--dungeon", "Limit dungeon groups to one census owner id.", ""},
      {"--map", "Limit overworld areas to one map.", ""},
      {"--spike-count", "Sprite-id repeat that counts as a spike.", "5"},
      {"--no-overworld", "Skip overworld sprite areas.", ""},
      {"--format", "json or text. JSON is the default.", "json"},
  };
  return descriptor;
}

absl::Status DungeonEncounterCensusCommandHandler::ValidateArgs(
    const resources::ArgumentParser&) {
  return absl::OkStatus();
}

absl::Status DungeonEncounterCensusCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  // The room walker visits every room in the ROM's layout (320 on expanded
  // Oracle ROMs), so size the per-room buffer from the same layout. A fixed
  // 296-room buffer was written past its end and corrupted the heap.
  ASSIGN_OR_RETURN(const auto room_layout,
                   zelda3::ResolveDungeonRoomLayout(rom->vector()));
  const int room_count = room_layout.room_count;
  ASSIGN_OR_RETURN(const auto only_room,
                   OptionalHex(parser, "room", room_count - 1, "room ID"));
  ASSIGN_OR_RETURN(
      const auto only_map,
      OptionalHex(parser, "map", zelda3::kExpandedMapCount - 1, "map ID"));
  ASSIGN_OR_RETURN(const int spike_count,
                   OptionalPositive(parser, "spike-count", 5));
  const bool skip_overworld =
      parser.HasFlag("no-overworld") || parser.HasFlag("skip-overworld");
  const std::string dungeon_filter = parser.GetString("dungeon").value_or("");

  std::array<SpriteProperty, 256> properties{};
  RETURN_IF_ERROR(ReadProperties(*rom, &properties));

  std::vector<EncounterRoom> rooms(room_count);
  zelda3::RoomCensusOptions census_options;
  census_options.room_visitor = [&](int room_id, const zelda3::Room& room) {
    if (room_id < 0 || room_id >= static_cast<int>(rooms.size()))
      return;
    EncounterRoom& dst = rooms[room_id];
    dst.room_id = room_id;
    dst.sprites.clear();
    for (const auto& sprite : room.GetSprites()) {
      if (sprite.deleted())
        continue;
      EncounterSprite placed;
      placed.id = sprite.id();
      placed.x = sprite.x();
      placed.y = sprite.y();
      placed.overlord = sprite.IsOverlord();
      placed.key_drop = sprite.key_drop();
      dst.sprites.push_back(placed);
    }
  };
  ASSIGN_OR_RETURN(const zelda3::RoomCensus census,
                   zelda3::ComputeRoomCensus(rom, census_options));
  for (const zelda3::RoomCensusEntry& entry : census.rooms) {
    if (entry.room_id < 0 || entry.room_id >= static_cast<int>(rooms.size())) {
      continue;
    }
    rooms[entry.room_id].room_id = entry.room_id;
    if (entry.owner_index < 0 ||
        entry.owner_index >= static_cast<int>(census.owners.size())) {
      continue;
    }
    rooms[entry.room_id].owner_id = census.owners[entry.owner_index].id;
    rooms[entry.room_id].owner_name = census.owners[entry.owner_index].name;
  }

  std::vector<EncounterArea> areas;
  if (!skip_overworld) {
    zelda3::Overworld overworld(rom);
    RETURN_IF_ERROR(overworld.Load(rom));
    RETURN_IF_ERROR(overworld.LoadSprites());
    std::map<std::pair<int, int>, EncounterArea> grouped;
    for (int state = 0; state < 3; ++state) {
      for (const auto& sprite : overworld.sprites(state)) {
        if (sprite.deleted())
          continue;
        if (only_map.has_value() && sprite.map_id() != *only_map)
          continue;
        EncounterArea& area = grouped[{sprite.map_id(), state}];
        area.map_id = sprite.map_id();
        area.game_state = state;
        EncounterSprite placed;
        placed.id = sprite.id();
        placed.x = sprite.x();
        placed.y = sprite.y();
        placed.overlord = sprite.IsOverlord();
        placed.key_drop = sprite.key_drop();
        area.sprites.push_back(placed);
      }
    }
    for (auto& [key, area] : grouped) {
      (void)key;
      areas.push_back(std::move(area));
    }
  }

  EncounterCensusOptions options;
  options.spike_count = spike_count;
  EncounterCensus built =
      BuildEncounterCensus(rooms, areas, properties, options);
  if (only_room.has_value()) {
    std::vector<RoomEncounterReport> kept;
    for (auto& room : built.rooms) {
      if (room.room_id == *only_room)
        kept.push_back(std::move(room));
    }
    built.rooms.swap(kept);
  }
  if (!dungeon_filter.empty()) {
    std::vector<DungeonEncounterReport> kept;
    for (auto& dungeon : built.dungeons) {
      if (OwnerMatches(dungeon.owner_id, dungeon_filter)) {
        kept.push_back(std::move(dungeon));
      }
    }
    built.dungeons.swap(kept);
  }

  int room_spikes = 0;
  for (const auto& room : built.rooms) {
    if (room.spike)
      ++room_spikes;
  }
  int area_spikes = 0;
  for (const auto& area : built.areas) {
    if (area.spike)
      ++area_spikes;
  }
  formatter.AddField("command", GetName());
  formatter.AddField("spike_count", spike_count);
  formatter.AddField("overworld_included", !skip_overworld);
  formatter.AddField("room_count", static_cast<int>(built.rooms.size()));
  formatter.AddField("room_spike_count", room_spikes);
  formatter.AddField("dungeon_count", static_cast<int>(built.dungeons.size()));
  formatter.AddField("area_count", static_cast<int>(built.areas.size()));
  formatter.AddField("area_spike_count", area_spikes);

  formatter.BeginArray("rooms");
  for (const RoomEncounterReport& room : built.rooms) {
    formatter.BeginObject();
    formatter.AddField("room", HexRoom(room.room_id));
    formatter.AddField("owner_id", room.owner_id);
    formatter.AddField("owner_name", room.owner_name);
    formatter.AddField("enemy_count", room.enemy_count);
    formatter.AddField("hp_sum", room.hp_sum);
    formatter.AddField("damage_sum", room.damage_sum);
    formatter.AddField("max_hp", room.max_hp);
    formatter.AddField("max_damage", room.max_damage);
    formatter.AddField("spike", room.spike);
    EmitReasons(formatter, room.spike_reasons);
    EmitRollups(formatter, room.enemies);
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("dungeons");
  for (const DungeonEncounterReport& dungeon : built.dungeons) {
    formatter.BeginObject();
    formatter.AddField("owner_id", dungeon.owner_id);
    formatter.AddField("owner_name", dungeon.owner_name);
    formatter.AddField("enemy_room_count", dungeon.enemy_room_count);
    formatter.AddField("enemy_count", dungeon.enemy_count);
    formatter.AddField("hp_sum", dungeon.hp_sum);
    formatter.AddField("damage_sum", dungeon.damage_sum);
    formatter.AddField("max_room_hp", dungeon.max_room_hp);
    if (dungeon.max_room_id >= 0) {
      formatter.AddField("max_room", HexRoom(dungeon.max_room_id));
    }
    formatter.AddField("enemy_room_hp_mean", dungeon.enemy_room_hp_mean);
    formatter.BeginArray("rooms");
    for (int room_id : dungeon.rooms)
      formatter.AddArrayItem(HexRoom(room_id));
    formatter.EndArray();
    formatter.BeginArray("spike_rooms");
    for (int room_id : dungeon.spike_rooms) {
      formatter.AddArrayItem(HexRoom(room_id));
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("areas");
  for (const AreaEncounterReport& area : built.areas) {
    formatter.BeginObject();
    formatter.AddField("map", Hex2(area.map_id));
    formatter.AddField("game_state", area.game_state);
    formatter.AddField("enemy_count", area.enemy_count);
    formatter.AddField("hp_sum", area.hp_sum);
    formatter.AddField("damage_sum", area.damage_sum);
    formatter.AddField("max_hp", area.max_hp);
    formatter.AddField("max_damage", area.max_damage);
    formatter.AddField("spike", area.spike);
    EmitReasons(formatter, area.spike_reasons);
    EmitRollups(formatter, area.enemies);
    formatter.EndObject();
  }
  formatter.EndArray();
  return absl::OkStatus();
}

resources::CommandHandler::Descriptor
DungeonSpriteLoadAuditCommandHandler::Describe() const {
  resources::CommandHandler::Descriptor descriptor;
  descriptor.display_name = GetName();
  descriptor.summary =
      "Per-room sprite count, spriteset sheets, OAM estimate and cost. Flags "
      "missing sheets and rooms over the slow thresholds.";
  descriptor.entries = {
      {"--room", "Limit the report to one room.", ""},
      {"--slow-sprites", "Sprite count that marks a room slow.", "8"},
      {"--slow-oam", "OAM estimate that marks a room slow.", "16"},
      {"--slow-cost", "Cost weight that marks a room slow.", "32"},
      {"--format", "json or text. JSON is the default.", "json"},
  };
  return descriptor;
}

absl::Status DungeonSpriteLoadAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser&) {
  return absl::OkStatus();
}

absl::Status DungeonSpriteLoadAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  ASSIGN_OR_RETURN(const auto room_layout,
                   zelda3::ResolveDungeonRoomLayout(rom->vector()));
  const int room_count = room_layout.room_count;
  ASSIGN_OR_RETURN(const auto only_room,
                   OptionalHex(parser, "room", room_count - 1, "room ID"));
  SpriteLoadThresholds thresholds;
  ASSIGN_OR_RETURN(thresholds.slow_sprites,
                   OptionalPositive(parser, "slow-sprites", 8));
  ASSIGN_OR_RETURN(thresholds.slow_oam,
                   OptionalPositive(parser, "slow-oam", 16));
  ASSIGN_OR_RETURN(thresholds.slow_cost,
                   OptionalPositive(parser, "slow-cost", 32));

  std::array<SpriteProperty, 256> properties{};
  RETURN_IF_ERROR(ReadProperties(*rom, &properties));

  std::vector<RoomSpriteLoadInput> inputs;
  const int first = only_room.value_or(0);
  const int last = only_room.value_or(room_count - 1);
  for (int room_id = first; room_id <= last; ++room_id) {
    zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
    room.LoadSprites();
    RoomSpriteLoadInput input;
    input.room_id = room_id;
    input.spriteset = room.spriteset();
    if (auto values = ReadSpritesetValues(*rom, input.spriteset); values.ok()) {
      input.spriteset_values = *values;
      input.sheets = zelda3::SpriteSheetSlots(input.spriteset_values, true);
    } else {
      input.spriteset_ok = false;
    }
    for (const auto& sprite : room.GetSprites()) {
      if (sprite.deleted())
        continue;
      input.sprite_ids.push_back(sprite.id());
    }
    inputs.push_back(std::move(input));
  }

  const auto reports = AuditSpriteLoads(
      inputs,
      [&](int sprite_id) {
        return CostForSprite(sprite_id, properties[sprite_id]);
      },
      thresholds);

  int missing_rooms = 0;
  int slow_rooms = 0;
  for (const auto& report : reports) {
    if (report.missing_gfx)
      ++missing_rooms;
    if (report.slow_risk)
      ++slow_rooms;
  }
  formatter.AddField("command", GetName());
  formatter.AddField("room_count", static_cast<int>(reports.size()));
  formatter.AddField("missing_gfx_rooms", missing_rooms);
  formatter.AddField("slow_rooms", slow_rooms);
  formatter.AddField("slow_sprites", thresholds.slow_sprites);
  formatter.AddField("slow_oam", thresholds.slow_oam);
  formatter.AddField("slow_cost", thresholds.slow_cost);
  formatter.BeginArray("rooms");
  for (const RoomSpriteLoadReport& report : reports) {
    formatter.BeginObject();
    formatter.AddField("room", HexRoom(report.room_id));
    formatter.AddField("spriteset", Hex2(report.spriteset));
    formatter.AddField("spriteset_ok", report.spriteset_ok);
    formatter.BeginArray("spriteset_values");
    for (uint8_t value : report.spriteset_values) {
      formatter.AddArrayItem(Hex2(value));
    }
    formatter.EndArray();
    formatter.BeginArray("sheets");
    for (uint8_t sheet : report.sheets)
      formatter.AddArrayItem(Hex2(sheet));
    formatter.EndArray();
    formatter.AddField("sprite_count", report.sprite_count);
    formatter.AddField("oam_estimate", report.oam_estimate);
    formatter.AddField("cost_weight", report.cost_weight);
    formatter.AddField("missing_gfx", report.missing_gfx);
    formatter.AddField("slow_risk", report.slow_risk);
    formatter.BeginArray("missing_sheets");
    for (uint8_t sheet : report.missing_sheets) {
      formatter.AddArrayItem(Hex2(sheet));
    }
    formatter.EndArray();
    formatter.BeginArray("sprites");
    for (const SpriteTypeLoad& type : report.types) {
      formatter.BeginObject();
      formatter.AddField("sprite_id", Hex2(type.sprite_id));
      formatter.AddField("name", std::string(zelda3::ResolveSpriteName(
                                     static_cast<uint16_t>(type.sprite_id))));
      formatter.AddField("count", type.count);
      formatter.AddField("oam_each", type.oam_each);
      formatter.AddField("cost_each", type.cost_each);
      formatter.BeginArray("missing_sheets");
      for (uint8_t sheet : type.missing_sheets) {
        formatter.AddArrayItem(Hex2(sheet));
      }
      formatter.EndArray();
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
