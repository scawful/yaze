#include "cli/handlers/game/dungeon_fun_metrics_commands.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/util/hex_util.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_fun_metrics.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_census.h"

namespace yaze {
namespace cli {
namespace handlers {

using util::ParseHexString;

namespace {

absl::StatusOr<std::vector<int>> ParseRoomList(const std::string& text,
                                               int room_count) {
  std::vector<int> rooms;
  std::set<int> seen;
  for (absl::string_view token : absl::StrSplit(text, ',', absl::SkipEmpty())) {
    int room_id = 0;
    const std::string trimmed(absl::StripAsciiWhitespace(token));
    if (!ParseHexString(trimmed, &room_id) || room_id < 0) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Invalid room id '%s'. Must be hex (e.g., 0x25).", trimmed));
    }
    if (room_id >= room_count) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Dungeon room ID must be in 0x000..0x%03X", room_count - 1));
    }
    if (seen.insert(room_id).second) {
      rooms.push_back(room_id);
    }
  }
  if (rooms.empty()) {
    return absl::InvalidArgumentError("No rooms were listed.");
  }
  return rooms;
}

void AddDoubleField(resources::OutputFormatter& formatter,
                    const std::string& key, double value) {
  const std::string formatted = absl::StrFormat("%.3f", value);
  if (formatter.IsJson()) {
    formatter.AddRawJsonField(key, formatted);
  } else {
    formatter.AddField(key, formatted);
  }
}

absl::StatusOr<zelda3::DungeonRoutePacing> LoadRoutePacing(
    Rom* rom, const std::vector<int>& visits,
    zelda3::FunMetricsOptions options) {
  const auto tables = zelda3::SpritePropertyTable::FromRom(rom);
  options.property_table = &tables;
  std::map<int, zelda3::RoomFunMetrics> metrics;
  std::vector<zelda3::RoomFunMetrics> ordered;
  for (int id : visits) {
    if (id >= zelda3::ResolveRoomCount(rom->vector())) {
      return absl::OutOfRangeError(
          absl::StrFormat("Room $%03X outside ROM", id));
    }
    if (!metrics.contains(id)) {
      auto room = zelda3::LoadRoomFromRom(rom, id);
      if (!room.object_load_status().ok())
        return room.object_load_status();
      room.LoadSprites(/*resolve_names=*/false);
      if (!room.AreSpritesLoaded()) {
        return absl::FailedPreconditionError(
            absl::StrFormat("Sprite roster unavailable for $%03X", id));
      }
      metrics.emplace(id, zelda3::EvaluateRoomFunMetrics(room, options));
    }
    ordered.push_back(metrics.at(id));
  }
  return zelda3::DescribeDungeonRoutePacing(ordered);
}

void EmitRoutePacing(resources::OutputFormatter& out, const char* field,
                     const Rom& rom, const zelda3::DungeonRoutePacing& route) {
  const auto& bytes = rom.vector();
  out.BeginObject(field);
  out.AddField("rom_payload_sha256",
               core::ComputeSourceArtifactSha256(std::string_view(
                   reinterpret_cast<const char*>(bytes.data()), bytes.size())));
  out.AddField("revisits", route.revisits);
  out.AddField("longest_encounter_stretch", route.longest_encounter_stretch);
  out.BeginArray("visits");
  for (const auto& v : route.visits) {
    out.BeginObject();
    out.AddHexField("room", v.room_id, 3);
    out.AddField("previous_visit_index", v.previous_visit);
    out.AddField("authored_enemies", v.enemy_count);
    AddDoubleField(out, "peak_hit_hearts", v.peak_hit_hearts);
    out.AddField("doorway_hazards", v.doorway_hazards);
    out.EndObject();
  }
  out.EndArray();
  out.EndObject();
}

bool MatchesDungeonFilter(const zelda3::RoomCensusOwner& owner,
                          const std::string& filter) {
  const std::string needle =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(filter));
  if (needle.empty()) {
    return false;
  }
  if (absl::AsciiStrToLower(owner.id) == needle ||
      absl::AsciiStrToLower(owner.name) == needle) {
    return true;
  }
  int numeric_id = -1;
  if (ParseHexString(needle, &numeric_id) && numeric_id == owner.dungeon_id) {
    return true;
  }
  // Oracle stop labels (D1..D8) map onto the reused ALTTP dungeon_id slots that
  // room-census still exposes as ID0C / "Palace of Darkness", etc.
  static constexpr struct {
    const char* label;
    int dungeon_id;
  } kOracleAliases[] = {
      {"d1", 0x0C},  // Mushroom Grotto (PoD slot)
      {"mushroom", 0x0C}, {"mushroom_grotto", 0x0C}, {"mushroom grotto", 0x0C},
      {"d2", 0x0A},  // Tail Palace
      {"d3", 0x02},  // Kalyxo Castle
      {"d4", 0x0B},  // Zora Temple
      {"d5", 0x0D},  // Glacia Estate
      {"d6", 0x0E},  // Goron Mines
      {"d7", 0x08},  // Dragon Ship
  };
  for (const auto& alias : kOracleAliases) {
    if (needle == alias.label && owner.dungeon_id == alias.dungeon_id) {
      return true;
    }
  }
  return false;
}

void EmitRoomMetrics(resources::OutputFormatter& formatter,
                     const zelda3::RoomFunMetrics& rm) {
  formatter.BeginObject();
  formatter.AddField("room_id", rm.room_id);
  formatter.AddHexField("room_id_hex", rm.room_id, 3);
  formatter.AddField("expected_hearts", rm.expected_hearts);
  formatter.AddField("mail", zelda3::MailTierName(rm.mail_tier));
  formatter.AddField("max_hit_hp", rm.max_hit_hp);
  AddDoubleField(formatter, "max_hit_hearts", rm.max_hit_hearts);
  AddDoubleField(formatter, "damage_to_heart_ratio", rm.damage_to_heart_ratio);
  formatter.AddField("severity", zelda3::FunMetricSeverityName(rm.severity));
  formatter.AddField("enemy_count", rm.enemy_count);
  formatter.AddField("is_zero_enemy_rest_beat", rm.is_zero_enemy_rest_beat);
  formatter.AddField("is_low_threat_breather", rm.is_low_threat_breather);
  formatter.AddField("sprite_slot_count", rm.sprite_slot_count);
  formatter.AddField("sprite_slot_limit", zelda3::kSpriteSlotErrorThreshold);
  formatter.AddField("sprite_slot_severity",
                     zelda3::FunMetricSeverityName(rm.sprite_slot_severity));
  formatter.AddField("flagged", rm.flagged);

  formatter.BeginArray("doorway_hazards");
  for (const auto& haz : rm.doorway_hazards) {
    formatter.BeginObject();
    formatter.AddField("sprite_id", haz.sprite_id);
    formatter.AddHexField("sprite_id_hex", haz.sprite_id, 2);
    formatter.AddField("name", haz.name);
    formatter.AddField("x", haz.x);
    formatter.AddField("y", haz.y);
    formatter.AddField("anchor_x", haz.anchor_x);
    formatter.AddField("anchor_y", haz.anchor_y);
    formatter.AddField("distance", haz.distance);
    AddDoubleField(formatter, "hit_hearts", haz.hit_hearts);
    formatter.AddField("reason", haz.reason);
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("tag_warnings");
  for (const auto& warn : rm.tag_warnings) {
    formatter.BeginObject();
    formatter.AddField("tag_slot", warn.tag_slot);
    formatter.AddField("tag_value", static_cast<int>(warn.tag_value));
    formatter.AddField("tag_name", warn.tag_name);
    formatter.AddField("code", warn.code);
    formatter.AddField("message", warn.message);
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("per_sprite_breakdown");
  for (const auto& sp : rm.per_sprite_breakdown) {
    formatter.BeginObject();
    formatter.AddField("sprite_id", sp.sprite_id);
    formatter.AddHexField("sprite_id_hex", sp.sprite_id, 2);
    formatter.AddField("subtype", sp.subtype);
    formatter.AddField("name", sp.name);
    formatter.AddField("x", sp.x);
    formatter.AddField("y", sp.y);
    formatter.AddField("layer", sp.layer);
    formatter.AddField("damage_class", sp.damage_class);
    AddDoubleField(formatter, "damage_green", sp.damage_green);
    AddDoubleField(formatter, "damage_blue", sp.damage_blue);
    AddDoubleField(formatter, "damage_red", sp.damage_red);
    AddDoubleField(formatter, "effective_damage", sp.effective_damage);
    formatter.AddField("hp", sp.hp);
    formatter.AddField("is_enemy", sp.is_enemy);
    formatter.AddField("is_overlord", sp.is_overlord);
    formatter.AddField("harmless", sp.harmless);
    formatter.AddField("hazard_exempt", sp.hazard_exempt);
    formatter.AddField("from_registry", sp.from_registry);
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.EndObject();
}

void EmitVanillaReference(resources::OutputFormatter& formatter,
                          const zelda3::VanillaDungeonReference& ref) {
  formatter.BeginObject("vanilla_reference");
  formatter.AddField("id", std::string(ref.id));
  formatter.AddField("name", std::string(ref.name));
  formatter.AddField("world", std::string(ref.world));
  formatter.AddField("tier", std::string(ref.tier));
  formatter.AddField("room_count", ref.room_count);
  formatter.AddField("dungeon_item", std::string(ref.dungeon_item));
  formatter.AddField("expected_hearts", ref.expected_hearts);
  formatter.AddField("expected_mail", zelda3::MailTierName(ref.expected_mail));
  AddDoubleField(formatter, "damage_to_heart_ratio", ref.damage_to_heart_ratio);
  AddDoubleField(formatter, "max_hit_hearts", ref.max_hit_hearts);
  AddDoubleField(formatter, "combat_rest_rhythm", ref.combat_rest_rhythm);
  AddDoubleField(formatter, "breather_ratio", ref.breather_ratio);
  formatter.AddField("max_pressure_streak", ref.max_pressure_streak);
  formatter.AddField("flagged_rooms", ref.flagged_rooms);
  formatter.AddField("one_hit_danger_rooms", ref.one_hit_danger_rooms);
  formatter.AddField("hazard_near_path_rooms", ref.hazard_near_path_rooms);
  formatter.EndObject();
}

}  // namespace

absl::Status DungeonFunScoreCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const bool route = parser.GetString("route").has_value();
  const auto profiles = parser.GetString("entry-profiles");
  const auto stop = parser.GetString("entry-stop");
  if (profiles.has_value() != stop.has_value() ||
      ((profiles || stop) && !route))
    return absl::InvalidArgumentError(
        "--entry-profiles and --entry-stop require each other and --route");
  for (const char* name : {"route", "baseline-rom", "route-plan",
                           "entry-profiles", "entry-stop"}) {
    if ((parser.HasFlag(name) || parser.HasExplicitValue(name)) &&
        parser.GetString(name).value_or("").empty()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s requires a value", name));
    }
  }
  if (route && (parser.GetString("room") || parser.GetString("rooms") ||
                parser.GetString("dungeon"))) {
    return absl::InvalidArgumentError(
        "--route requires an exclusive visit sequence");
  }
  if ((parser.HasFlag("baseline-rom") || parser.GetString("baseline-rom")) &&
      !route) {
    return absl::InvalidArgumentError("--baseline-rom requires --route");
  }
  if ((parser.HasFlag("route-plan") || parser.GetString("route-plan")) &&
      !route)
    return absl::InvalidArgumentError("--route-plan requires --route");
  if (!parser.GetString("room").has_value() &&
      !parser.GetString("rooms").has_value() &&
      !parser.GetString("dungeon").has_value() && !route) {
    return absl::InvalidArgumentError(
        "Missing required args. Use --room <hex>, --rooms <hex,...>, or "
        "--dungeon <id>, or --route <hex,hex,...>.");
  }
  if (const auto mail = parser.GetString("mail"); mail.has_value()) {
    if (!zelda3::ParseMailTier(*mail).has_value()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Invalid --mail '%s'. Expected green, blue, or red.", *mail));
    }
  }
  if (const auto hearts = parser.GetString("hearts"); hearts.has_value()) {
    int parsed = 0;
    if (!absl::SimpleAtoi(*hearts, &parsed) || parsed < 1 || parsed > 20) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Invalid --hearts '%s'. Expected integer in 1..20.", *hearts));
    }
  }
  return absl::OkStatus();
}

absl::Status DungeonFunScoreCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("A loaded ROM is required.");
  }

  const int room_count = zelda3::ResolveRoomCount(rom->vector());
  const bool vanilla_mode = parser.HasFlag("vanilla");

  std::optional<zelda3::VanillaDungeonReference> vanilla_ref;
  std::vector<int> target_rooms;
  std::set<int> seen_rooms;
  const auto add_room = [&](int rid) {
    if (seen_rooms.insert(rid).second) {
      target_rooms.push_back(rid);
    }
  };

  if (const auto room_arg = parser.GetString("room"); room_arg.has_value()) {
    auto parsed = ParseRoomList(*room_arg, room_count);
    if (!parsed.ok()) {
      return parsed.status();
    }
    for (int rid : *parsed) {
      add_room(rid);
    }
  }

  if (const auto rooms_arg = parser.GetString("rooms"); rooms_arg.has_value()) {
    auto parsed = ParseRoomList(*rooms_arg, room_count);
    if (!parsed.ok()) {
      return parsed.status();
    }
    for (int rid : *parsed) {
      add_room(rid);
    }
  }

  std::string dungeon_label;
  if (const auto dungeon_arg = parser.GetString("dungeon");
      dungeon_arg.has_value()) {
    dungeon_label = *dungeon_arg;
    vanilla_ref = zelda3::FindVanillaDungeonReference(*dungeon_arg);

    zelda3::RoomCensusOptions census_opts;
    auto census = zelda3::ComputeRoomCensus(rom, census_opts);
    if (!census.ok()) {
      return census.status();
    }
    for (const auto& entry : census->rooms) {
      if (entry.owner_index < 0 ||
          entry.owner_index >= static_cast<int>(census->owners.size())) {
        continue;
      }
      if (MatchesDungeonFilter(census->owners[entry.owner_index],
                               *dungeon_arg)) {
        add_room(entry.room_id);
      }
    }
    if (target_rooms.empty()) {
      return absl::NotFoundError(absl::StrFormat(
          "No rooms matched --dungeon '%s' in ROM room census.", *dungeon_arg));
    }
  }

  zelda3::FunMetricsOptions options;
  options.vanilla_mode = vanilla_mode;
  options.expected_hearts =
      vanilla_ref.has_value() ? vanilla_ref->expected_hearts : 6;
  if (const auto hearts_arg = parser.GetString("hearts");
      hearts_arg.has_value()) {
    int parsed_hearts = 6;
    if (absl::SimpleAtoi(*hearts_arg, &parsed_hearts)) {
      options.expected_hearts = parsed_hearts;
    }
  }

  options.mail_tier = zelda3::MailTier::kGreen;
  if (const auto mail_arg = parser.GetString("mail"); mail_arg.has_value()) {
    options.mail_tier = *zelda3::ParseMailTier(*mail_arg);
  }

  // Load sprite metrics registry unless --vanilla is set.
  std::optional<zelda3::SpriteMetricsRegistry> loaded_registry;
  if (!vanilla_mode) {
    if (const auto reg_arg = parser.GetString("registry");
        reg_arg.has_value()) {
      auto reg = zelda3::SpriteMetricsRegistry::LoadFromFile(
          std::filesystem::path(*reg_arg));
      if (!reg.ok()) {
        return reg.status();
      }
      loaded_registry = std::move(*reg);
    } else if (!rom->filename().empty()) {
      if (auto discovered =
              zelda3::SpriteMetricsRegistry::FindDefaultRegistryPath(
                  std::filesystem::path(rom->filename()));
          discovered.has_value()) {
        auto reg = zelda3::SpriteMetricsRegistry::LoadFromFile(*discovered);
        if (reg.ok()) {
          loaded_registry = std::move(*reg);
        }
      }
    }
  }
  if (loaded_registry.has_value()) {
    options.registry = &(*loaded_registry);
  }

  if (const auto sequence = parser.GetString("route"); sequence.has_value()) {
    auto visits = zelda3::ParseDungeonRouteVisits(*sequence, room_count);
    if (!visits.ok())
      return visits.status();
    auto route = LoadRoutePacing(rom, *visits, options);
    if (!route.ok())
      return route.status();
    std::optional<zelda3::DungeonEntryProfile> entry;
    std::vector<zelda3::DungeonRoutePacing> by_mail;
    if (auto path = parser.GetString("entry-profiles")) {
      auto profile = zelda3::ReadDungeonEntryProfile(
          *path, *parser.GetString("entry-stop"));
      if (!profile.ok())
        return profile.status();
      entry = std::move(*profile);
      for (auto tier : entry->mail) {
        auto tier_options = options;
        tier_options.mail_tier = tier;
        tier_options.expected_hearts = entry->capacity_reference;
        auto sample = LoadRoutePacing(rom, *visits, tier_options);
        if (!sample.ok())
          return sample.status();
        by_mail.push_back(std::move(*sample));
      }
    }
    std::optional<zelda3::DungeonRouteLegs> notes;
    const auto plan = parser.GetString("route-plan");
    if (plan) {
      auto legs = zelda3::LoadDungeonRouteLegs(*plan, room_count);
      if (!legs.ok())
        return legs.status();
      notes = std::move(*legs);
    }
    Rom baseline;
    std::optional<zelda3::DungeonRoutePacing> before;
    if (const auto path = parser.GetString("baseline-rom"); path.has_value()) {
      auto status =
          baseline.LoadFromFile(*path, {.load_resource_labels = false});
      if (!status.ok())
        return status;
      auto pacing = LoadRoutePacing(&baseline, *visits, options);
      if (!pacing.ok())
        return pacing.status();
      before = std::move(*pacing);
    }
    formatter.BeginObject("Dungeon Route Pacing");
    formatter.AddField("schema_version", 1);
    formatter.AddField("scope",
                       std::string("authored_rosters_in_supplied_visit_order"));
    formatter.AddField("expected_hearts", options.expected_hearts);
    formatter.AddField("mail", zelda3::MailTierName(options.mail_tier));
    formatter.AddField("registry_source", loaded_registry
                                              ? loaded_registry->source_path()
                                              : std::string("vanilla"));
    EmitRoutePacing(formatter, "candidate", *rom, *route);
    if (entry) {
      const auto& p = *entry;
      formatter.BeginObject("entry_profile");
      formatter.AddField("stop", p.stop);
      formatter.AddField("name", p.name);
      formatter.AddField("source", p.source);
      formatter.AddField("profiles_path", *parser.GetString("entry-profiles"));
      formatter.AddField(
          "scope",
          std::string("author_scenarios_without_observed_arrival_or_refills"));
      auto strings = [&](const char* key,
                         const std::vector<std::string>& values) {
        formatter.BeginArray(key);
        for (const auto& x : values)
          formatter.AddArrayItem(x);
        formatter.EndArray();
      };
      strings("available_items", p.available_items);
      strings("optional_items", p.optional_items);
      strings("earned_inside", p.earned_inside);
      strings("magic_upgrades", p.magic_upgrades);
      formatter.AddField("low_capacity_hearts", p.capacity_min);
      formatter.AddField("reference_capacity_hearts", p.capacity_reference);
      formatter.AddField("high_capacity_hearts", p.capacity_max);
      formatter.AddField("minimum_current_hp_eighths", p.current_hp_min);
      formatter.AddField("minimum_magic", p.magic_min);
      formatter.AddField("maximum_magic", p.magic_max);
      formatter.BeginArray("incoming_hits");
      for (size_t j = 0; j < p.mail.size(); ++j) {
        for (size_t i = 0; i < by_mail[j].visits.size(); ++i) {
          const auto& v = by_mail[j].visits[i];
          int damage = static_cast<int>(std::round(v.peak_hit_hearts * 8));
          formatter.BeginObject();
          formatter.AddField("visit_index", static_cast<int>(i));
          formatter.AddHexField("room", v.room_id, 3);
          formatter.AddField("mail", zelda3::MailTierName(p.mail[j]));
          formatter.AddField("peak_hit_hp_eighths", damage);
          // A hit for D HP knocks out a player at D HP or below.
          formatter.AddField("minimum_hp_to_survive_one_peak_hit", damage + 1);
          formatter.AddField("low_current_hp_survives_one_hit",
                             p.current_hp_min > damage);
          formatter.AddField("reference_full_hp_survives_one_hit",
                             p.capacity_reference * 8 > damage);
          formatter.AddField("high_full_hp_survives_one_hit",
                             p.capacity_max * 8 > damage);
          formatter.EndObject();
        }
      }
      formatter.EndArray();
      formatter.BeginArray("resource_budgets");
      for (const auto& a : p.actions)
        for (const auto& up : p.magic_upgrades) {
          int cost = a.magic_cost[up == "normal" ? 0 : (up == "half" ? 1 : 2)];
          formatter.BeginObject();
          formatter.AddField("action", a.name);
          formatter.AddField("requires_item", a.item);
          formatter.AddField(
              "item_optional",
              std::find(p.optional_items.begin(), p.optional_items.end(),
                        a.item) != p.optional_items.end());
          formatter.AddField("magic_upgrade", up);
          formatter.AddField("magic_per_use", cost);
          formatter.AddField("uses_at_minimum_magic",
                             a.UsesAt(p.magic_min, up));
          formatter.AddField("uses_at_maximum_magic",
                             a.UsesAt(p.magic_max, up));
          formatter.AddField("source", a.source);
          formatter.EndObject();
        }
      formatter.EndArray();
      formatter.EndObject();
    }
    if (before) {
      EmitRoutePacing(formatter, "baseline", baseline, *before);
      formatter.BeginArray("changed_visits");
      for (size_t i = 0; i < route->visits.size(); ++i) {
        const auto& v = route->visits[i];
        const auto& b = before->visits[i];
        if (v.enemy_count == b.enemy_count &&
            v.peak_hit_hearts == b.peak_hit_hearts &&
            v.doorway_hazards == b.doorway_hazards)
          continue;
        formatter.BeginObject();
        formatter.AddField("visit_index", static_cast<int>(i));
        formatter.AddHexField("room", v.room_id, 3);
        formatter.AddField("enemy_count_delta", v.enemy_count - b.enemy_count);
        AddDoubleField(formatter, "peak_hit_hearts_delta",
                       v.peak_hit_hearts - b.peak_hit_hearts);
        formatter.AddField("doorway_hazards_delta",
                           v.doorway_hazards - b.doorway_hazards);
        formatter.EndObject();
      }
      formatter.EndArray();
    }
    if (notes) {
      formatter.AddField("route_plan", *plan);
      formatter.BeginArray("declared_legs_in_visited_rooms");
      std::set<int> emitted;
      for (int id : *visits) {
        if (!emitted.insert(id).second || !notes->contains(id))
          continue;
        for (const auto& leg : notes->at(id)) {
          formatter.BeginObject();
          formatter.AddHexField("room", id, 3);
          formatter.AddField("id", leg.id);
          formatter.AddField("from", leg.from);
          formatter.AddField("to", leg.to);
          formatter.AddField("advisory", leg.advisory);
          formatter.AddField("mechanic", leg.mechanic);
          formatter.AddField("note", leg.note);
          formatter.AddField("known_issue", leg.known_issue);
          formatter.AddField("author_evidence", leg.evidence);
          formatter.BeginArray("capabilities");
          for (const auto& cap : leg.capabilities)
            formatter.AddArrayItem(cap);
          formatter.EndArray();
          formatter.BeginArray("design_references");
          for (const auto& ref : leg.references) {
            formatter.BeginObject();
            formatter.AddField("work", ref.work);
            formatter.AddField("example", ref.example);
            formatter.AddField("player_action", ref.player_action);
            formatter.AddField("review_question", ref.review_question);
            formatter.AddField("source", ref.source);
            formatter.EndObject();
          }
          formatter.EndArray();
          formatter.EndObject();
        }
      }
      formatter.EndArray();
    }
    formatter.EndObject();
    return absl::OkStatus();
  }

  const zelda3::SpritePropertyTable prop_table =
      zelda3::SpritePropertyTable::FromRom(rom);
  options.property_table = &prop_table;

  std::vector<zelda3::Room> loaded_rooms;
  loaded_rooms.reserve(target_rooms.size());
  std::vector<const zelda3::Room*> room_ptrs;
  room_ptrs.reserve(target_rooms.size());
  for (int room_id : target_rooms) {
    zelda3::Room room = zelda3::LoadRoomFromRom(rom, room_id);
    room.LoadSprites(/*resolve_names=*/false);
    loaded_rooms.push_back(std::move(room));
  }
  for (const auto& room : loaded_rooms) {
    room_ptrs.push_back(&room);
  }

  const zelda3::DungeonFunRollup rollup =
      zelda3::EvaluateDungeonFunRollup(room_ptrs, options);

  formatter.BeginObject("Dungeon Fun Score");
  formatter.AddField("schema_version", 1);
  formatter.AddField("profile", vanilla_mode ? "vanilla" : "custom");
  formatter.AddField("registry_source", loaded_registry.has_value()
                                            ? loaded_registry->source_path()
                                            : std::string("vanilla"));
  if (!dungeon_label.empty()) {
    formatter.AddField("dungeon", dungeon_label);
  }
  formatter.AddField("expected_hearts", options.expected_hearts);
  formatter.AddField("mail", zelda3::MailTierName(options.mail_tier));

  // Rollup summary fields.
  formatter.BeginObject("rollup");
  formatter.AddField("room_count", rollup.room_count);
  formatter.AddField("flagged_rooms", rollup.flagged_rooms);
  formatter.AddField("zero_enemy_rooms", rollup.zero_enemy_rooms);
  formatter.AddField("low_threat_rooms", rollup.low_threat_rooms);
  AddDoubleField(formatter, "peak_hit_hearts", rollup.peak_hit_hearts);
  AddDoubleField(formatter, "peak_damage_to_heart",
                 rollup.peak_damage_to_heart);
  formatter.AddField("peak_severity",
                     zelda3::FunMetricSeverityName(rollup.peak_severity));
  AddDoubleField(formatter, "combat_rest_rhythm", rollup.combat_rest_rhythm);
  AddDoubleField(formatter, "breather_ratio", rollup.breather_ratio);
  formatter.AddField("max_pressure_streak", rollup.max_pressure_streak);
  formatter.AddField("total_doorway_hazards", rollup.total_doorway_hazards);
  formatter.AddField("total_tag_warnings", rollup.total_tag_warnings);
  // Oracle Act I/II target band for zero-enemy combat rest rhythm (AGENTS /
  // alttp-dungeon-design). Outside the band is a design smell, not a hard fail.
  constexpr double kRestRhythmMin = 0.18;
  constexpr double kRestRhythmMax = 0.45;
  const char* rest_gate = "ok";
  if (rollup.combat_rest_rhythm < kRestRhythmMin) {
    rest_gate = "low";
  } else if (rollup.combat_rest_rhythm > kRestRhythmMax) {
    rest_gate = "high";
  }
  formatter.AddField("combat_rest_rhythm_gate", rest_gate);
  AddDoubleField(formatter, "combat_rest_rhythm_min", kRestRhythmMin);
  AddDoubleField(formatter, "combat_rest_rhythm_max", kRestRhythmMax);
  formatter.EndObject();

  if (vanilla_ref.has_value()) {
    EmitVanillaReference(formatter, *vanilla_ref);
  }

  formatter.BeginArray("rooms");
  for (const auto& rm : rollup.rooms) {
    EmitRoomMetrics(formatter, rm);
  }
  formatter.EndArray();

  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
