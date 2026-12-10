#include "zelda3/dungeon/dungeon_action_route.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <vector>

#include "absl/status/status.h"

namespace yaze::zelda3 {
namespace {
using Json = nlohmann::json;
struct Arc {
  std::string id, action, trace;
  size_t from, to;
  int hp, magic;
  std::vector<std::string> items;
  bool in_reach;
};
struct Label {
  size_t portal;
  int hp, magic;
  int parent, arc;
  bool live = true;
};

void Require(bool valid, const char* message) {
  if (!valid)
    throw std::invalid_argument(message);
}

std::string Text(const Json& value) {
  Require(value.is_string(), "Expected a nonempty string");
  auto s = value.get<std::string>();
  Require(!s.empty() && s.size() <= 4096, "Invalid name or evidence reference");
  return s;
}

int Amount(const Json& value) {
  Require(value.is_number_integer() && value >= 0 && value <= 2147483647,
          "Expected an exact nonnegative integer");
  return value.get<int>();
}

std::vector<std::string> Names(const Json& values) {
  Require(values.is_array(), "Expected a list of names");
  std::vector<std::string> names;
  std::set<std::string> unique;
  for (const auto& v : values) {
    auto name = Text(v);
    Require(unique.insert(name).second, "Duplicate list entry");
    names.push_back(std::move(name));
  }
  return names;
}

int Cost(const Json& tiers, const std::array<const char*, 3>& names,
         const std::string& tier) {
  Require(tiers.is_object() && tiers.size() == names.size(),
          "Expected three named cost tiers");
  for (const auto* key : names)
    Amount(tiers.at(key));
  return Amount(tiers.at(tier));
}
}  // namespace

absl::StatusOr<Json> FindDeclaredDungeonActionRoutes(
    std::string_view bytes, std::string_view sha,
    const DungeonActionBudget& q) {
  try {
    Require(bytes.size() <= 4 * 1024 * 1024, "Action graph exceeds 4 MiB");
    const Json graph = Json::parse(bytes);
    Require(graph.at("schema") == "yaze.dungeon.action_graph.v1",
            "Unknown action graph schema");
    Require(sha.size() == 64 && std::all_of(sha.begin(), sha.end(),
                                            [](char c) {
                                              return (c >= '0' && c <= '9') ||
                                                     (c >= 'a' && c <= 'f');
                                            }),
            "Expected a lowercase ROM SHA-256");
    const auto* graph_sha =
        graph.at("rom_sha256").get_ptr<const std::string*>();
    if (!graph_sha || std::string_view(*graph_sha) != sha)
      return absl::FailedPreconditionError(
          "Action graph ROM SHA-256 differs from the loaded cartridge");
    Require(q.hp > 0 && q.hp <= 160 && q.magic >= 0 && q.magic <= 128,
            "HP must be 1..160 and magic 0..128");
    auto carried = q.inventory;
    for (const auto& item : q.withheld)
      carried.erase(item);
    Require(q.mail == "green" || q.mail == "blue" || q.mail == "red",
            "Unknown mail");
    Require(q.magic_upgrade == "normal" || q.magic_upgrade == "half" ||
                q.magic_upgrade == "quarter",
            "Unknown magic upgrade");
    Require(q.mail == "green" || carried.contains(q.mail + "_mail"),
            "Selected mail must be carried and available");
    Require(q.magic_upgrade == "normal" ||
                carried.contains(q.magic_upgrade + "_magic"),
            "Selected magic upgrade must be carried and available");
    const auto names = Names(graph.at("portals"));
    Require(!names.empty() && names.size() <= 1024,
            "Expected 1..1024 named portals");
    std::map<std::string, size_t> portals;
    for (size_t i = 0; i < names.size(); ++i)
      portals.emplace(names[i], i);
    Require(portals.contains(q.from) && portals.contains(q.to),
            "Query endpoint missing from action graph");
    const auto missing = Names(graph.at("unmodeled_mechanics"));
    const auto& edges = graph.at("arcs");
    Require(edges.is_array() && edges.size() <= 4096,
            "Expected up to 4096 directed arcs");
    std::vector<Arc> arcs;
    std::vector<std::vector<int>> outgoing(names.size());
    std::set<std::string> ids;
    for (const auto& e : edges) {
      const auto from = Text(e.at("from")), to = Text(e.at("to"));
      Require(portals.contains(from) && portals.contains(to),
              "Arc references an undeclared portal");
      Arc arc{Text(e.at("id")),
              Text(e.at("action")),
              Text(e.at("trace_ref")),
              portals.at(from),
              portals.at(to),
              Cost(e.at("hp_cost"), {"green", "blue", "red"}, q.mail),
              Cost(e.at("magic_cost"), {"normal", "half", "quarter"},
                   q.magic_upgrade),
              Names(e.at("required_items")),
              true};
      Require(ids.insert(arc.id).second, "Duplicate arc ID");
      if (e.contains("reach")) {
        const auto& reach = e.at("reach");
        const auto unit = Text(reach.at("unit"));
        Require(unit == "pixels" || unit == "tile8" || unit == "tile16",
                "Reach unit must be pixels, tile8, or tile16");
        arc.in_reach =
            Amount(reach.at("distance")) <= Amount(reach.at("maximum"));
      }
      outgoing[arc.from].push_back(static_cast<int>(arcs.size()));
      arcs.push_back(std::move(arc));
    }
    std::vector<Label> labels{{portals.at(q.from), q.hp, q.magic, -1, -1}};
    std::vector<std::vector<int>> frontiers(names.size());
    frontiers[labels.front().portal].push_back(0);
    std::set<std::string> item_blocked, hp_blocked, magic_blocked,
        reach_blocked;
    for (size_t i = 0; i < labels.size(); ++i) {
      const auto current = labels[i];
      if (!current.live || current.portal == portals.at(q.to))
        continue;
      for (const int index : outgoing[current.portal]) {
        const auto& arc = arcs[index];
        bool usable = true;
        if (!arc.in_reach) {
          reach_blocked.insert(arc.id);
          usable = false;
        }
        if (std::any_of(
                arc.items.begin(), arc.items.end(),
                [&](const auto& item) { return !carried.contains(item); })) {
          item_blocked.insert(arc.id);
          usable = false;
        }
        const int hp = current.hp - arc.hp, mp = current.magic - arc.magic;
        if (hp <= 0) {
          hp_blocked.insert(arc.id);
          usable = false;
        }
        if (mp < 0) {
          magic_blocked.insert(arc.id);
          usable = false;
        }
        if (!usable)
          continue;
        auto& frontier = frontiers[arc.to];
        if (std::any_of(frontier.begin(), frontier.end(), [&](int j) {
              return labels[j].hp >= hp && labels[j].magic >= mp;
            }))
          continue;
        std::erase_if(frontier, [&](int j) {
          if (hp < labels[j].hp || mp < labels[j].magic)
            return false;
          labels[j].live = false;
          return true;
        });
        if (labels.size() >= 250000)
          return absl::ResourceExhaustedError(
              "Action route search exceeded 250000 labels");
        frontier.push_back(static_cast<int>(labels.size()));
        labels.push_back({arc.to, hp, mp, static_cast<int>(i), index});
      }
    }
    Json witnesses = Json::array();
    for (const int j : frontiers[portals.at(q.to)]) {
      Json witness = Json::array();
      for (int k = j; labels[k].parent >= 0; k = labels[k].parent) {
        const auto& l = labels[k];
        const auto& a = arcs[l.arc];
        Json step = {{"arc", a.id},           {"action", a.action},
                     {"from", names[a.from]}, {"to", names[a.to]},
                     {"trace_ref", a.trace},  {"required_items", a.items},
                     {"hp_spent", a.hp},      {"magic_spent", a.magic},
                     {"remaining_hp", l.hp},  {"remaining_magic", l.magic}};
        if (edges[l.arc].contains("reach"))
          step["reach"] = edges[l.arc]["reach"];
        witness.push_back(std::move(step));
      }
      std::reverse(witness.begin(), witness.end());
      witnesses.push_back({{"remaining_hp", labels[j].hp},
                           {"remaining_magic", labels[j].magic},
                           {"steps", std::move(witness)}});
    }
    return Json{
        {"schema", "yaze.dungeon.action_route.v1"},
        {"rom_sha256", *graph_sha},
        {"from", q.from},
        {"to", q.to},
        {"status", witnesses.empty() ? "unknown_no_feasible_declared_route"
                                     : "feasible_declared_route"},
        {"evidence_scope",
         "author-declared arcs and costs; trace references are citations; "
         "collision and gameplay unverified"},
        {"unmodeled_mechanics", missing},
        {"inventory", carried},
        {"withheld", q.withheld},
        {"starting_hp", q.hp},
        {"starting_magic", q.magic},
        {"mail", q.mail},
        {"magic_upgrade", q.magic_upgrade},
        {"hp_unit", "eighth_heart"},
        {"magic_unit", "meter_unit"},
        {"witnesses", std::move(witnesses)},
        {"arcs_blocked_at_explored_states",
         {{"items", item_blocked},
          {"hp", hp_blocked},
          {"magic", magic_blocked},
          {"reach", reach_blocked}}}};
  } catch (const std::exception& e) {
    return absl::InvalidArgumentError(
        std::string("Invalid dungeon action graph or budget: ") + e.what());
  }
}
}  // namespace yaze::zelda3
