#include "cli/handlers/game/dungeon_sprite_audits.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

#include <nlohmann/json.hpp>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "app/service/project_render_data.h"
#include "cli/handlers/tools/diagnostic_types.h"
#include "cli/util/hex_util.h"
#include "core/project.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/overworld_entrance_context.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_sprite_io.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_requirements.h"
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

std::string FormatHexList(const std::vector<uint8_t>& bytes) {
  std::vector<std::string> parts;
  parts.reserve(bytes.size());
  for (uint8_t b : bytes) {
    parts.push_back(Hex2(b));
  }
  return absl::StrJoin(parts, ",");
}

void EmitFindingObject(resources::OutputFormatter& formatter,
                       const DiagnosticFinding& finding) {
  formatter.BeginObject();
  formatter.AddField("id", finding.id);
  formatter.AddField("severity", SeverityToString(finding.severity));
  formatter.AddField("message", finding.message);
  formatter.AddField("location", finding.location);
  formatter.AddField("suggested_action", finding.suggested_action);
  formatter.AddField("fixable", finding.fixable);
  if (!finding.finding_key.empty()) {
    formatter.AddField("finding_key", finding.finding_key);
  }
  if (finding.jump_target.has_value()) {
    formatter.BeginObject("jump_target");
    formatter.AddField("kind", finding.jump_target->kind);
    formatter.AddField("id", finding.jump_target->id);
    formatter.AddField("x", finding.jump_target->x);
    formatter.AddField("y", finding.jump_target->y);
    formatter.EndObject();
  }
  formatter.EndObject();
}

// Sheet selection happens before dynamic uploads. A satisfied reader may
// still lose its entire slot. Sparse writes require tile-level evidence.
void CheckSlotOverwrites(const zelda3::SpriteRequirementsCatalog& catalog,
                         const zelda3::SpriteLocationContext& context,
                         const std::set<zelda3::SpriteActorRef>& present,
                         const zelda3::SpriteLoadEvaluation& reader, int index,
                         int x, int y, std::vector<SpriteSlotOverwrite>& out) {
  using Scope = zelda3::SpriteRequirementScope;
  const auto* entry = catalog.Find(reader.sprite_id);
  if (!entry || (entry->scope != Scope::kBoth &&
                 entry->scope != context.scope && !reader.matched_override))
    return;
  std::set<int> slots;
  if (reader.matched_slot >= 0)
    slots.insert(reader.matched_slot);
  if (reader.status == zelda3::SpriteLoadStatus::kExemptDynamic) {
    if (const auto* reader_dyn =
            zelda3::ResolveEffectiveDynamicVram(entry, context, &catalog)) {
      slots.insert(reader_dyn->reads_slots.begin(),
                   reader_dyn->reads_slots.end());
    }
  }
  if (slots.empty())
    return;
  std::set<std::pair<uint8_t, int>> reported;
  for (const auto& [id, subtype] : present) {
    if (id == reader.sprite_id && subtype == context.actor_subtype)
      continue;
    auto writer_context = context;
    writer_context.actor_subtype = subtype;
    const auto* writer = catalog.Find(id);
    const auto* writer_dyn =
        zelda3::ResolveEffectiveDynamicVram(writer, writer_context, &catalog);
    if (!writer_dyn)
      continue;
    const auto& full = writer_dyn->full_slots;
    for (int slot : slots) {
      if (slot < 4 && std::find(full.begin(), full.end(), slot) != full.end() &&
          reported.emplace(id, slot).second)
        out.push_back(
            {id, reader.sprite_id, slot, index, x, y,
             zelda3::EvaluateSpriteLocationLoad(id, writer_context, &catalog)
                 .resolved_name,
             reader.resolved_name});
    }
  }
}

void EmitVramConflicts(
    resources::OutputFormatter& formatter,
    const std::vector<zelda3::DynamicVramSlotConflict>& rows) {
  formatter.BeginArray("dynamic_vram_conflicts");
  for (const auto& vc : rows) {
    formatter.BeginObject();
    formatter.AddField("slot", static_cast<int>(vc.slot));
    formatter.AddField("dynamic_sprite_id", Hex2(vc.dynamic_sprite_id));
    formatter.AddField("dynamic_sprite_name", vc.dynamic_sprite_name);
    formatter.AddField("static_sprite_id", Hex2(vc.static_sprite_id));
    formatter.AddField("static_sprite_name", vc.static_sprite_name);
    formatter.BeginArray("static_allowed_sheets");
    for (uint8_t s : vc.static_allowed_sheets) {
      formatter.AddArrayItem(Hex2(s));
    }
    formatter.EndArray();
    formatter.AddField("basis", std::string(vc.full_slot ? "full_slot"
                                            : vc.overlapping_tiles.empty()
                                                ? "unknown_tiles"
                                                : "tile_intersection"));
    formatter.BeginArray("overlapping_tiles");
    for (uint8_t tile : vc.overlapping_tiles)
      formatter.AddArrayItem(Hex2(tile));
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();
}

void EmitOverwrites(resources::OutputFormatter& formatter,
                    const std::vector<SpriteSlotOverwrite>& rows) {
  formatter.BeginArray("slot_overwrites");
  for (const auto& row : rows) {
    formatter.BeginObject();
    formatter.AddField("writer_id", Hex2(row.writer_id));
    formatter.AddField("writer_name", row.writer_name);
    formatter.AddField("reader_id", Hex2(row.reader_id));
    formatter.AddField("reader_name", row.reader_name);
    formatter.AddField("slot", row.slot);
    formatter.AddField("actor_index", row.actor_index);
    formatter.AddField("x", row.x);
    formatter.AddField("y", row.y);
    formatter.EndObject();
  }
  formatter.EndArray();
}

DiagnosticFinding OverwriteFinding(const SpriteSlotOverwrite& row, int id,
                                   int phase) {
  DiagnosticFinding f;
  const std::string kind = phase < 0 ? "dungeon" : "overworld";
  f.id = kind + "_sprite_slot_overwrite";
  f.severity = DiagnosticSeverity::kError;
  f.location = phase < 0 ? HexRoom(id)
                         : absl::StrFormat("map %s phase %d", Hex2(id), phase);
  f.finding_key = absl::StrFormat("%s.%d.p%d.i%d.w%02X.s%d", f.id, id, phase,
                                  row.actor_index, row.writer_id, row.slot);
  f.message = absl::StrFormat("%s (%s) writes all of slot %d used by %s (%s)",
                              row.writer_name, Hex2(row.writer_id), row.slot,
                              row.reader_name, Hex2(row.reader_id));
  f.suggested_action =
      "Check simultaneous use and move the upload or reader to a compatible "
      "slot.";
  f.jump_target = JumpTarget{kind, id, row.x, row.y};
  return f;
}

void EmitPlacementIssue(resources::OutputFormatter& formatter,
                        const SpriteAuditPlacementIssue& issue) {
  formatter.BeginObject();
  formatter.AddField("actor_index", issue.actor_index);
  formatter.AddField("sprite_id", Hex2(issue.sprite_id));
  formatter.AddField("sprite_name", issue.sprite_name);
  formatter.AddField("x", issue.x);
  formatter.AddField("y", issue.y);
  formatter.AddField("status", issue.status);
  formatter.AddField("diagnostic_code", issue.diagnostic_code);
  formatter.AddField("required_slot", issue.required_slot);
  formatter.AddField("loaded_sheet", Hex2(issue.loaded_sheet));
  formatter.BeginArray("expected_sheets");
  for (uint8_t sheet : issue.expected_sheets) {
    formatter.AddArrayItem(Hex2(sheet));
  }
  formatter.EndArray();
  if (issue.alt_slot.has_value()) {
    formatter.BeginObject("alt_slot");
    formatter.AddField("slot", static_cast<int>(issue.alt_slot->slot));
    formatter.BeginArray("allowed_sheets");
    for (uint8_t sheet : issue.alt_slot->allowed_sheets) {
      formatter.AddArrayItem(Hex2(sheet));
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  if (!issue.note.empty()) {
    formatter.AddField("note", issue.note);
  }
  formatter.EndObject();
}

struct ResolvedRequirements {
  zelda3::SpriteRequirementsCatalog catalog;
  std::string source = "vanilla_fallback";
  std::string path;
};

absl::StatusOr<ResolvedRequirements> ResolveRequirementsCatalog(
    const Rom* rom, const resources::ArgumentParser& parser) {
  namespace fs = std::filesystem;
  std::filesystem::path code_root;
  if (auto code_arg = parser.GetString("code-folder");
      code_arg.has_value() && !code_arg->empty()) {
    code_root = fs::path(*code_arg);
  }

  // 1. Explicit --requirements <json> (canonicalized; fails closed).
  if (auto req_arg = parser.GetString("requirements");
      req_arg.has_value() && !req_arg->empty()) {
    std::error_code ec;
    fs::path abs_req = fs::absolute(fs::path(*req_arg), ec);
    if (ec) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid --requirements path '%s'", *req_arg));
    }
    fs::path canonical_req = fs::weakly_canonical(abs_req, ec);
    if (ec) {
      canonical_req = abs_req;
    }
    if (!fs::is_regular_file(canonical_req, ec) || ec) {
      return absl::NotFoundError(absl::StrFormat(
          "--requirements file not found: '%s'", canonical_req.string()));
    }
    ASSIGN_OR_RETURN(auto catalog,
                     zelda3::SpriteRequirementsCatalog::LoadFromFile(
                         canonical_req, code_root));
    return ResolvedRequirements{std::move(catalog), "project_json",
                                canonical_req.string()};
  }

  // 2. Explicit --project or --project-context <path.yaze|.yazeproj>.
  auto proj_arg = parser.GetString("project");
  if (!proj_arg.has_value() || proj_arg->empty()) {
    proj_arg = parser.GetString("project-context");
  }
  if (proj_arg.has_value() && !proj_arg->empty()) {
    project::YazeProject project;
    RETURN_IF_ERROR(project.Open(*proj_arg));
    if (code_root.empty() && !project.code_folder.empty()) {
      code_root = fs::path(project.GetAbsolutePath(project.code_folder));
    }
    const std::string req_path = project.SpriteRequirementsPath();
    if (!req_path.empty()) {
      ASSIGN_OR_RETURN(auto catalog,
                       zelda3::SpriteRequirementsCatalog::LoadFromFile(
                           fs::path(req_path), code_root));
      return ResolvedRequirements{std::move(catalog), "project_json", req_path};
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Project '%s' does not provide %s (pass --requirements <json> "
        "explicitly)",
        *proj_arg, zelda3::kProjectSpriteRequirementsPath));
  }

  // 3. Explicit --code-folder <dir>.
  if (!code_root.empty()) {
    const fs::path candidate =
        code_root / zelda3::kProjectSpriteRequirementsPath;
    std::error_code ec;
    if (fs::is_regular_file(candidate, ec)) {
      ASSIGN_OR_RETURN(auto catalog,
                       zelda3::SpriteRequirementsCatalog::LoadFromFile(
                           candidate, code_root));
      return ResolvedRequirements{std::move(catalog), "project_json",
                                  candidate.string()};
    }
  }

  // 4. Auto-discover from ROM path parent directories.
  if (rom != nullptr && !rom->filename().empty()) {
    std::error_code ec;
    fs::path dir = fs::path(rom->filename()).parent_path();
    for (int depth = 0; depth < 4 && !dir.empty(); ++depth) {
      const fs::path candidate = dir / zelda3::kProjectSpriteRequirementsPath;
      if (fs::is_regular_file(candidate, ec)) {
        ASSIGN_OR_RETURN(
            auto catalog,
            zelda3::SpriteRequirementsCatalog::LoadFromFile(candidate, dir));
        return ResolvedRequirements{std::move(catalog), "project_json",
                                    candidate.string()};
      }
      const fs::path parent = dir.parent_path();
      if (parent == dir)
        break;
      dir = parent;
    }
  }

  return ResolvedRequirements{
      zelda3::SpriteRequirementsCatalog::BuiltinVanillaFallback(),
      "vanilla_fallback", ""};
}

absl::StatusOr<int> ResolveOverworldParentId(
    const Rom& rom, const zelda3::OverworldLayout& ow_layout, int map_id) {
  if (rom::IsNativeSpecialOverworldLayout(ow_layout.lyra_layout)) {
    auto rec = rom::LyraLayoutRecord(ow_layout.lyra_layout, rom.data(),
                                     rom.size(), 7, map_id);
    if (!rec || rec->empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Native parent_id unavailable for map 0x%02X", map_id));
    }
    return static_cast<int>((*rec)[0]);
  }
  if (ow_layout.supports_area_enum && map_id < zelda3::kNumOverworldMaps) {
    ASSIGN_OR_RETURN(
        uint8_t parent,
        rom.ReadByte(zelda3::kOverworldMapParentIdExpanded + map_id));
    return static_cast<int>(parent);
  }
  if (map_id < zelda3::kDarkWorldMapIdStart) {
    ASSIGN_OR_RETURN(uint8_t parent,
                     rom.ReadByte(zelda3::kOverworldMapParentId + map_id));
    return static_cast<int>(parent);
  }
  if (map_id < zelda3::kSpecialWorldMapIdStart) {
    ASSIGN_OR_RETURN(uint8_t lw_parent,
                     rom.ReadByte(zelda3::kOverworldMapParentId +
                                  (map_id - zelda3::kDarkWorldMapIdStart)));
    return static_cast<int>(lw_parent + zelda3::kDarkWorldMapIdStart);
  }
  if (map_id == 0x81 || map_id == 0x82 || map_id == 0x89 || map_id == 0x8A) {
    return 0x81;
  }
  return map_id;
}

absl::StatusOr<uint8_t> ResolveOverworldSprGfx(
    const Rom& rom, const zelda3::OverworldLayout& ow_layout, int parent_id,
    int phase) {
  if (parent_id < zelda3::kDarkWorldMapIdStart) {
    return rom.ReadByte(zelda3::kOverworldSpriteset + parent_id +
                        phase * zelda3::kDarkWorldMapIdStart);
  }
  if (parent_id < zelda3::kSpecialWorldMapIdStart) {
    return rom.ReadByte(zelda3::kOverworldSpriteset + parent_id +
                        zelda3::kSpecialWorldMapIdStart);
  }
  if (rom::IsNativeSpecialOverworldLayout(ow_layout.lyra_layout)) {
    constexpr std::array<uint16_t, 3> kGfxIds = {24, 36, 39};
    auto rec = rom::LyraLayoutRecord(ow_layout.lyra_layout, rom.data(),
                                     rom.size(), kGfxIds[phase], parent_id);
    if (!rec || rec->empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Native sprite_gfx unavailable for parent 0x%02X phase %d", parent_id,
          phase));
    }
    return (*rec)[0];
  }
  if (ow_layout.supports_area_enum) {
    return rom.ReadByte(zelda3::kOverworldSpecialSpriteGfxGroupExpandedTemp +
                        (parent_id - zelda3::kSpecialWorldMapIdStart));
  }
  return rom.ReadByte(zelda3::kOverworldSpecialSpriteGFXGroup +
                      (parent_id - zelda3::kSpecialWorldMapIdStart));
}

int EstimateOverworldSpriteOam(uint8_t sprite_id,
                               const zelda3::SpriteLoadEvaluation& eval) {
  if (eval.oam_tiles_max.has_value() && *eval.oam_tiles_max > 0) {
    return *eval.oam_tiles_max;
  }
  if (const auto* layout = zelda3::SpriteOamRegistry::GetLayout(sprite_id)) {
    return static_cast<int>(layout->tiles.size());
  }
  return 2;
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
    const SpriteDrawLookup& lookup, const SpriteLoadThresholds& thresholds,
    const zelda3::SpriteRequirementsCatalog* requirements) {
  const bool use_project_catalog =
      requirements != nullptr && requirements->is_project_catalog();
  std::vector<RoomSpriteLoadReport> reports;
  for (const RoomSpriteLoadInput& room : rooms) {
    const bool has_placements = !room.sprite_placements.empty();
    if (!has_placements && room.sprite_ids.empty() && room.spriteset_ok)
      continue;
    RoomSpriteLoadReport report;
    report.room_id = room.room_id;
    report.spriteset = room.spriteset;
    report.effective_spr_gfx =
        room.effective_spr_gfx != 0
            ? room.effective_spr_gfx
            : zelda3::DungeonEffectiveSprGfx(
                  room.room_id, static_cast<uint8_t>(room.spriteset));
    report.spriteset_ok = room.spriteset_ok;
    report.spriteset_values = room.spriteset_values;
    report.effective_sheets = room.effective_sheets;
    if (report.effective_sheets == std::array<uint8_t, 4>{0, 0, 0, 0} &&
        room.spriteset_ok) {
      const auto raw_global =
          zelda3::RawSpritesetToGlobalSheets(room.spriteset_values);
      report.effective_sheets =
          use_project_catalog
              ? zelda3::ApplyLoadTimeSheetOverrides(
                    raw_global, zelda3::SpriteRequirementScope::kDungeon,
                    room.room_id, report.effective_spr_gfx, {},
                    &requirements->contracts())
              : raw_global;
    }
    report.sheets = room.sheets;

    std::map<int, int> counts;
    std::set<zelda3::SpriteActorRef> present;
    if (has_placements) {
      for (const auto& sp : room.sprite_placements) {
        if (sp.overlord || sp.id < 0 || sp.id > 255)
          continue;
        present.insert({static_cast<uint8_t>(sp.id), sp.subtype});
        ++counts[sp.id];
        ++report.sprite_count;
      }
    } else {
      for (int id : room.sprite_ids) {
        if (id < 0 || id > 255)
          continue;
        present.insert({static_cast<uint8_t>(id), std::nullopt});
        ++counts[id];
        ++report.sprite_count;
      }
    }

    std::set<uint8_t> loaded(room.spriteset_values.begin(),
                             room.spriteset_values.end());
    std::set<uint8_t> missing_union;

    zelda3::SpriteLocationContext loc_ctx;
    loc_ctx.scope = zelda3::SpriteRequirementScope::kDungeon;
    loc_ctx.context_id = room.room_id;
    loc_ctx.parent_id = room.room_id;
    loc_ctx.phase = -1;
    loc_ctx.effective_spr_gfx = report.effective_spr_gfx;
    loc_ctx.raw_sheets =
        zelda3::RawSpritesetToGlobalSheets(room.spriteset_values);
    loc_ctx.effective_sheets = report.effective_sheets;
    loc_ctx.spark_slot2_draw = room.spark_slot2_draw;
    loc_ctx.castle_upload = room.castle_upload;
    loc_ctx.saved_world = room.saved_world;
    report.saved_world = room.saved_world;
    report.reaching_worlds = room.reaching_worlds;

    std::map<int, zelda3::SpriteLoadEvaluation> by_type;
    if (use_project_catalog) {
      int actor_index = 0;
      auto eval_one = [&](int id, int x, int y,
                          std::optional<uint8_t> subtype) {
        auto placement = loc_ctx;
        placement.actor_subtype = subtype;
        const auto eval = zelda3::EvaluateSpriteLocationLoad(
            static_cast<uint8_t>(id), placement, requirements);
        // A shared sprite id may have multiple draw paths in one room.
        // Prefer a failed placement, then an explicit override for the summary.
        auto [it, inserted] = by_type.try_emplace(id, eval);
        if (!inserted && it->second.ok() &&
            (!eval.ok() || eval.matched_override))
          it->second = eval;
        if (eval.world_gate_mismatch && room.saved_world.has_value() &&
            eval.world_gate.has_value()) {
          report.world_gate_issues.push_back(SpriteWorldGateIssue{
              .actor_index = actor_index,
              .sprite_id = static_cast<uint8_t>(id),
              .sprite_name = eval.resolved_name,
              .x = x,
              .y = y,
              .required_world = *eval.world_gate,
              .room_world = *room.saved_world,
          });
        }
        if (room.spriteset_ok) {
          CheckSlotOverwrites(*requirements, placement, present, eval,
                              actor_index, x, y, report.slot_overwrites);
        }
        if (room.spriteset_ok && !eval.ok()) {
          SpriteAuditPlacementIssue issue;
          issue.actor_index = actor_index;
          issue.sprite_id = static_cast<uint8_t>(id);
          issue.sprite_name = eval.resolved_name;
          issue.x = x;
          issue.y = y;
          issue.status = eval.status == zelda3::SpriteLoadStatus::kUnmapped
                             ? "unmapped"
                             : "missing_sheet";
          issue.diagnostic_code = eval.diagnostic_code;
          issue.note = eval.note;
          if (eval.expected_primary.has_value()) {
            issue.required_slot = static_cast<int>(eval.expected_primary->slot);
            issue.loaded_sheet = eval.actual_primary_sheet;
            issue.expected_sheets = eval.expected_primary->allowed_sheets;
            for (uint8_t s : issue.expected_sheets) {
              missing_union.insert(s);
            }
          }
          issue.alt_slot = eval.expected_alt;
          report.placement_issues.push_back(std::move(issue));
        }
        ++actor_index;
      };
      if (has_placements) {
        for (const auto& sp : room.sprite_placements) {
          if (sp.overlord || sp.id < 0 || sp.id > 255)
            continue;
          eval_one(sp.id, sp.x, sp.y, sp.subtype);
        }
      } else {
        for (int id : room.sprite_ids) {
          if (id < 0 || id > 255)
            continue;
          eval_one(id, 0, 0, std::nullopt);
        }
      }
      const std::vector<zelda3::SpriteActorRef> variants(present.begin(),
                                                         present.end());
      report.dynamic_vram_conflicts = zelda3::FindDynamicVramPlacementConflicts(
          variants, loc_ctx, requirements);
    }

    for (const auto& [id, count] : counts) {
      SpriteDrawCost cost = lookup ? lookup(id) : SpriteDrawCost{};
      if (use_project_catalog) {
        if (const auto* entry = requirements->Find(static_cast<uint8_t>(id));
            entry != nullptr && entry->oam_tiles_max.has_value()) {
          cost.oam = *entry->oam_tiles_max;
        }
      }
      SpriteTypeLoad type;
      type.sprite_id = id;
      type.count = count;
      type.oam_each = cost.oam;
      type.cost_each = cost.cost;
      report.oam_estimate += cost.oam * count;
      report.cost_weight += cost.cost * count;
      if (!room.spriteset_ok) {
        type.missing_sheets = cost.required_sheets;
        for (uint8_t sheet : type.missing_sheets)
          missing_union.insert(sheet);
      } else if (use_project_catalog) {
        const auto& eval = by_type.at(id);
        type.resolved_name = eval.resolved_name;
        if (!eval.ok() && eval.expected_primary.has_value()) {
          type.missing_sheets = eval.expected_primary->allowed_sheets;
        }
      } else {
        for (uint8_t sheet : cost.required_sheets) {
          if (sheet != 0 && loaded.count(sheet) == 0) {
            type.missing_sheets.push_back(sheet);
          }
        }
        for (uint8_t sheet : type.missing_sheets)
          missing_union.insert(sheet);
      }
      report.types.push_back(std::move(type));
    }
    report.missing_sheets.assign(missing_union.begin(), missing_union.end());
    report.missing_gfx = !room.spriteset_ok || !report.missing_sheets.empty() ||
                         !report.placement_issues.empty();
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

absl::StatusOr<OverworldSpriteLoadAuditResult> AuditOverworldSpriteLoads(
    const Rom& rom, const OverworldSpriteLoadAuditOptions& options,
    const zelda3::SpriteRequirementsCatalog* requirements) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  const auto ow_layout = zelda3::InspectOverworldLayout(
      rom, zelda3::OverworldLayoutOptions::Defaults());
  const bool native_special =
      rom::IsNativeSpecialOverworldLayout(ow_layout.lyra_layout);
  const int raw_capacity = native_special ? ow_layout.lyra_layout.capacity
                                          : zelda3::kNumOverworldMaps;
  const int map_capacity =
      options.include_tail ? raw_capacity
                           : std::min(raw_capacity, zelda3::kNumOverworldMaps);
  const auto sprite_layout = zelda3::ResolveOverworldSpriteLayout(ow_layout);
  const bool use_project_catalog =
      requirements != nullptr && requirements->is_project_catalog();
  const zelda3::SpriteRuntimeContracts* contracts =
      use_project_catalog ? &requirements->contracts() : nullptr;

  OverworldSpriteLoadAuditResult result;
  result.map_capacity = map_capacity;

  const int first_map = options.map_id.value_or(0);
  const int last_map = options.map_id.value_or(map_capacity - 1);
  if (first_map < 0 || last_map >= map_capacity) {
    return absl::InvalidArgumentError(
        absl::StrFormat("map ID out of range 0x00..0x%02X", map_capacity - 1));
  }
  const int first_state = options.game_state.value_or(0);
  const int last_state = options.game_state.value_or(2);
  if (first_state < 0 || last_state > 2) {
    return absl::InvalidArgumentError("--state must be 0, 1, or 2");
  }

  for (int map_id = first_map; map_id <= last_map; ++map_id) {
    ASSIGN_OR_RETURN(const int parent_id,
                     ResolveOverworldParentId(rom, ow_layout, map_id));
    if (options.roots_only && parent_id != map_id) {
      continue;
    }
    for (int state = first_state; state <= last_state; ++state) {
      OverworldAreaPhaseSpriteAudit audit;
      audit.map_id = map_id;
      audit.parent_map_id = parent_id;
      audit.game_state = state;

      auto spr_gfx_or =
          ResolveOverworldSprGfx(rom, ow_layout, parent_id, state);
      if (!spr_gfx_or.ok()) {
        audit.spriteset_ok = false;
        audit.stream_error = std::string(spr_gfx_or.status().message());
        result.areas.push_back(std::move(audit));
        continue;
      }
      audit.spr_gfx = *spr_gfx_or;

      // Read raw sprite stream for (map_id, state) without full Overworld::Load().
      absl::StatusOr<zelda3::OverworldSpriteBytes> bytes_or;
      if (native_special) {
        bytes_or = zelda3::ReadOverworldSpriteList(rom, ow_layout.lyra_layout,
                                                   state, map_id);
      } else if (map_id < sprite_layout.counts[state]) {
        bytes_or = zelda3::ReadOverworldSpriteList(
            rom, sprite_layout.tables[state] + map_id * 2);
      } else {
        bytes_or = zelda3::OverworldSpriteBytes{0xFF};
      }
      if (!bytes_or.ok()) {
        audit.stream_error = std::string(bytes_or.status().message());
        if (!options.only_issues || !audit.stream_error.empty()) {
          result.areas.push_back(std::move(audit));
        }
        continue;
      }

      struct RawOwActor {
        uint8_t y = 0;
        uint8_t x = 0;
        uint8_t id = 0;
      };
      std::vector<RawOwActor> actors;
      std::vector<uint8_t> present_ids;
      const auto& bytes = *bytes_or;
      for (size_t pos = 0; pos + 2 < bytes.size() && bytes[pos] != 0xFF;
           pos += 3) {
        const uint8_t sy = bytes[pos] & 0x3F;
        const uint8_t sx = bytes[pos + 1] & 0x3F;
        const uint8_t sid = bytes[pos + 2];
        if (sid >= 0xF3) {
          ++audit.overlord_count;
          continue;
        }
        actors.push_back(RawOwActor{sy, sx, sid});
        present_ids.push_back(sid);
      }
      audit.sprite_count = static_cast<int>(actors.size());

      auto loc_or = zelda3::BuildOverworldSpriteLocationContext(
          rom, map_id, parent_id, state, audit.spr_gfx, present_ids,
          /*apply_oracle_load_overrides=*/use_project_catalog, contracts);
      if (!loc_or.ok()) {
        audit.spriteset_ok = false;
        audit.stream_error = std::string(loc_or.status().message());
        result.areas.push_back(std::move(audit));
        continue;
      }
      const auto& loc = *loc_or;
      audit.effective_sheets = loc.effective_sheets;
      std::set<zelda3::SpriteActorRef> present;
      for (auto id : present_ids)
        present.insert({id, std::nullopt});

      for (size_t idx = 0; idx < actors.size(); ++idx) {
        const auto& actor = actors[idx];
        const auto eval =
            zelda3::EvaluateSpriteLocationLoad(actor.id, loc, requirements);
        audit.estimated_oam_tiles += EstimateOverworldSpriteOam(actor.id, eval);
        if (use_project_catalog)
          CheckSlotOverwrites(*requirements, loc, present, eval,
                              static_cast<int>(idx), actor.x, actor.y,
                              audit.slot_overwrites);
        if (!eval.ok()) {
          SpriteAuditPlacementIssue issue;
          issue.actor_index = static_cast<int>(idx);
          issue.sprite_id = actor.id;
          issue.sprite_name = eval.resolved_name;
          issue.x = actor.x;
          issue.y = actor.y;
          issue.status = eval.status == zelda3::SpriteLoadStatus::kUnmapped
                             ? "unmapped"
                             : "missing_sheet";
          issue.diagnostic_code = eval.diagnostic_code;
          issue.note = eval.note;
          if (eval.expected_primary.has_value()) {
            issue.required_slot = static_cast<int>(eval.expected_primary->slot);
            issue.loaded_sheet = eval.actual_primary_sheet;
            issue.expected_sheets = eval.expected_primary->allowed_sheets;
          }
          issue.alt_slot = eval.expected_alt;
          audit.missing_gfx.push_back(std::move(issue));
        }
      }

      audit.likely_lag =
          audit.sprite_count >= options.slow_sprite_threshold ||
          audit.estimated_oam_tiles >= options.slow_tile_threshold;

      if (use_project_catalog && audit.spriteset_ok) {
        audit.dynamic_vram_conflicts = zelda3::FindDynamicVramSlotConflicts(
            present_ids, loc, requirements);
        // Full-slot overwrites already have precise actor coordinates.
        std::erase_if(audit.dynamic_vram_conflicts,
                      [](const auto& hit) { return hit.full_slot; });
      }
      const bool has_issue = !audit.dynamic_vram_conflicts.empty() ||
                             !audit.slot_overwrites.empty() ||
                             !audit.missing_gfx.empty() ||
                             !audit.stream_error.empty() || !audit.spriteset_ok;
      if (!options.only_issues || has_issue) {
        result.areas.push_back(std::move(audit));
      }
    }
  }
  return result;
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

namespace {

absl::Status EmitAuditComparison(
    const std::string& command, const resources::ArgumentParser& parser,
    const std::vector<DiagnosticFinding>& current_findings,
    resources::OutputFormatter& formatter) {
  auto compare_arg = parser.GetString("compare");
  if (!compare_arg.has_value() || compare_arg->empty()) {
    return absl::OkStatus();
  }
  std::ifstream in(*compare_arg);
  if (!in.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("--compare file not found: '%s'", *compare_arg));
  }
  const auto doc =
      nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
  if (doc.is_discarded() || !doc.is_object() || !doc.contains("findings") ||
      !doc["findings"].is_array()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--compare file '%s' must be audit JSON containing a 'findings' array",
        *compare_arg));
  }

  if (doc.contains("command") && doc["command"] != command) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--compare expects a %s report", command));
  }

  // Two placements may report the same warning at one location. Keep the
  // multiplicity so removing one of those placements still produces a delta.
  using FindingKey = std::tuple<std::string, std::string, std::string>;
  std::multiset<FindingKey> base_set;
  for (const auto& f : doc["findings"]) {
    if (!f.is_object() || !f.contains("id") || !f["id"].is_string() ||
        !f.contains("location") || !f["location"].is_string() ||
        !f.contains("message") || !f["message"].is_string()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--compare finding %d requires text id, location and message",
          base_set.size() + 1));
    }
    base_set.emplace(f["id"].get<std::string>(),
                     f["location"].get<std::string>(),
                     f["message"].get<std::string>());
  }
  std::multiset<FindingKey> cur_set;
  for (const auto& f : current_findings) {
    cur_set.emplace(f.id, f.location, f.message);
  }
  const auto difference = [](const auto& lhs, const auto& rhs) {
    std::vector<FindingKey> result;
    std::set_difference(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                        std::back_inserter(result));
    return result;
  };
  const auto added = difference(cur_set, base_set);
  const auto removed = difference(base_set, cur_set);
  auto emit_diff_list = [&](const char* field,
                            const std::vector<FindingKey>& delta) {
    formatter.BeginArray(field);
    for (const auto& k : delta) {
      formatter.BeginObject();
      formatter.AddField("id", std::get<0>(k));
      formatter.AddField("location", std::get<1>(k));
      formatter.AddField("message", std::get<2>(k));
      formatter.EndObject();
    }
    formatter.EndArray();
  };
  formatter.BeginObject("comparison");
  formatter.AddField("baseline_path", *compare_arg);
  formatter.AddField("baseline_count", static_cast<int>(base_set.size()));
  formatter.AddField("current_count", static_cast<int>(cur_set.size()));
  formatter.AddField("added_count", static_cast<int>(added.size()));
  formatter.AddField("removed_count", static_cast<int>(removed.size()));
  emit_diff_list("added", added);
  emit_diff_list("removed", removed);
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace

resources::CommandHandler::Descriptor
DungeonSpriteLoadAuditCommandHandler::Describe() const {
  resources::CommandHandler::Descriptor descriptor;
  descriptor.display_name = GetName();
  descriptor.summary =
      "Per-room sprite count, spriteset sheets, OAM estimate and cost. Flags "
      "missing sheets (slot-aware with project sprite_requirements.json) and "
      "rooms over the slow thresholds.";
  descriptor.entries = {
      {"--room", "Limit the report to one room.", ""},
      {"--project",
       "Project file (.yaze/.yazeproj) to locate sprite_requirements.json.",
       ""},
      {"--code-folder",
       "Project code folder containing Data/qa/sprite_requirements.json.", ""},
      {"--requirements", "Explicit path to sprite_requirements.json.", ""},
      {"--compare", "Baseline audit JSON to emit added/removed finding deltas.",
       ""},
      {"--only-issues",
       "Only emit rooms with missing graphics or unreadable spritesets.", ""},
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
  const bool only_issues = parser.HasFlag("only-issues");

  ASSIGN_OR_RETURN(const auto resolved_req,
                   ResolveRequirementsCatalog(rom, parser));
  const zelda3::SpriteRequirementsCatalog* req_ptr =
      resolved_req.catalog.is_project_catalog() ? &resolved_req.catalog
                                                : nullptr;

  std::array<SpriteProperty, 256> properties{};
  RETURN_IF_ERROR(ReadProperties(*rom, &properties));

  std::vector<zelda3::RoomDefaultEntrance> default_entrances;
  zelda3::EntrancePlacementMaps placement_maps;
  bool has_reaching_worlds = false;
  if (req_ptr != nullptr) {
    if (auto placements_or = zelda3::ReadEntrancePlacementMaps(*rom);
        placements_or.ok()) {
      placement_maps = std::move(*placements_or);
      default_entrances = zelda3::ComputeRoomDefaultEntrances(*rom);
      has_reaching_worlds = true;
    }
  }

  std::vector<RoomSpriteLoadInput> inputs;
  const int first = only_room.value_or(0);
  const int last = only_room.value_or(room_count - 1);
  for (int room_id = first; room_id <= last; ++room_id) {
    zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
    room.LoadSprites();
    RoomSpriteLoadInput input;
    input.room_id = room_id;
    input.spriteset = room.spriteset();
    if (has_reaching_worlds && room_id >= 0 &&
        room_id < static_cast<int>(default_entrances.size())) {
      const auto rw = zelda3::ResolveRoomReachingWorlds(
          default_entrances[room_id], placement_maps);
      input.saved_world = rw.unambiguous_world();
      input.reaching_worlds = rw.worlds;
    }
    input.effective_spr_gfx = zelda3::DungeonEffectiveSprGfx(
        room_id, static_cast<uint8_t>(room.spriteset()));
    if (auto values =
            zelda3::ReadSpriteBlocksetRaw(*rom, input.effective_spr_gfx);
        values.ok()) {
      input.spriteset_values = *values;
      input.sheets = zelda3::SpriteSheetSlots(input.spriteset_values, true);
      input.effective_sheets =
          zelda3::RawSpritesetToGlobalSheets(input.spriteset_values);
    } else {
      input.spriteset_ok = false;
    }
    for (const auto& sprite : room.GetSprites()) {
      if (sprite.deleted())
        continue;
      // Underworld Overlord check ($09:C353 CMP #$E0 -> subtype low 3 bits == 7).
      const bool is_overlord =
          sprite.IsOverlord() || ((sprite.subtype() & 0x07) == 0x07);
      if (is_overlord) {
        continue;
      }
      input.sprite_ids.push_back(sprite.id());
      input.sprite_placements.push_back(EncounterSprite{
          sprite.id(), sprite.nx(), sprite.ny(), false, sprite.key_drop(),
          static_cast<uint8_t>(sprite.subtype())});
    }
    if (req_ptr && input.spriteset_ok) {
      // Resolve the same cartridge-backed readers as the in-editor inspector.
      const std::vector<uint8_t> placement_ids(input.sprite_ids.begin(),
                                               input.sprite_ids.end());
      auto loc = zelda3::BuildDungeonSpriteLocationContext(
          *rom, room_id, static_cast<uint8_t>(input.spriteset), placement_ids,
          true, &req_ptr->contracts());
      if (!loc.ok())
        return loc.status();
      input.effective_sheets = loc->effective_sheets;
      input.spark_slot2_draw = loc->spark_slot2_draw;
      input.castle_upload = loc->castle_upload;
    }
    inputs.push_back(std::move(input));
  }

  const auto all_reports = AuditSpriteLoads(
      inputs,
      [&](int sprite_id) {
        return CostForSprite(sprite_id, properties[sprite_id]);
      },
      thresholds, req_ptr);

  int missing_rooms = 0;
  int overwrites = 0;
  int missing_placements = 0;
  int unmapped_placements = 0;
  int world_gate_mismatch_placements = 0;
  int dynamic_vram_conflict_count = 0;
  int slow_rooms = 0;
  std::vector<DiagnosticFinding> findings;
  std::vector<const RoomSpriteLoadReport*> emitted_reports;
  for (const auto& report : all_reports) {
    for (const auto& row : report.slot_overwrites) {
      ++overwrites;
      findings.push_back(OverwriteFinding(row, report.room_id, -1));
    }
    if (report.missing_gfx)
      ++missing_rooms;
    if (report.slow_risk)
      ++slow_rooms;
    for (const auto& issue : report.placement_issues) {
      if (issue.status == "unmapped") {
        ++unmapped_placements;
      } else {
        ++missing_placements;
      }
      DiagnosticFinding f;
      f.id = issue.status == "unmapped" ? "dungeon_sprite_unmapped"
                                        : "dungeon_sprite_missing_gfx";
      f.severity = DiagnosticSeverity::kError;
      f.location = absl::StrFormat("room %s (%d,%d)", HexRoom(report.room_id),
                                   issue.x, issue.y);
      f.finding_key = absl::StrFormat(
          "dungeon_sprite_load_audit.%s.r%03X.i%d.s%02X",
          issue.status == "unmapped" ? "unmapped" : "missing_gfx",
          report.room_id, issue.actor_index, issue.sprite_id);
      if (issue.status == "unmapped") {
        f.message = absl::StrFormat(
            "%s: unmapped sprite %s (%s) in room %s", issue.diagnostic_code,
            Hex2(issue.sprite_id), issue.sprite_name, HexRoom(report.room_id));
        f.suggested_action =
            "Add a sprite rule in Data/qa/sprite_requirements.json";
      } else {
        f.message = absl::StrFormat(
            "%s: sprite %s (%s) requires slot %d in [%s], loaded %s (ss=%s)",
            issue.diagnostic_code, Hex2(issue.sprite_id), issue.sprite_name,
            issue.required_slot, FormatHexList(issue.expected_sheets),
            Hex2(issue.loaded_sheet), Hex2(report.spriteset));
        f.suggested_action =
            "Change the room spriteset or swap the sprite to match loaded "
            "Page-1 sheets";
      }
      f.jump_target = JumpTarget{"dungeon", report.room_id, issue.x, issue.y};
      findings.push_back(std::move(f));
    }
    if (!report.spriteset_ok) {
      DiagnosticFinding f;
      f.id = "dungeon_spriteset_invalid";
      f.severity = DiagnosticSeverity::kError;
      f.location = absl::StrFormat("room %s", HexRoom(report.room_id));
      f.finding_key = absl::StrFormat(
          "dungeon_sprite_load_audit.invalid_spriteset.r%03X", report.room_id);
      f.message =
          absl::StrFormat("Room %s has out-of-range spriteset %s",
                          HexRoom(report.room_id), Hex2(report.spriteset));
      f.suggested_action = "Set a valid dungeon spriteset index";
      f.jump_target = JumpTarget{"dungeon", report.room_id, 0, 0};
      findings.push_back(std::move(f));
    }
    for (const auto& wg : report.world_gate_issues) {
      ++world_gate_mismatch_placements;
      DiagnosticFinding f;
      f.id = "dungeon_sprite_world_gate_mismatch";
      f.severity = DiagnosticSeverity::kError;
      f.location = absl::StrFormat("room %s (%d,%d)", HexRoom(report.room_id),
                                   wg.x, wg.y);
      f.finding_key = absl::StrFormat(
          "dungeon_sprite_load_audit.world_gate.r%03X.i%d.s%02X",
          report.room_id, wg.actor_index, wg.sprite_id);
      f.message = absl::StrFormat(
          "SPR-WORLD-001: sprite %s (%s) requires world %s ($7EF3CA), room %s "
          "is reached from world %s: never spawns in this world",
          Hex2(wg.sprite_id), wg.sprite_name, Hex2(wg.required_world),
          HexRoom(report.room_id), Hex2(wg.room_world));
      f.suggested_action =
          "Move the sprite to a room in the required world, replace it, or "
          "lift the world gate in ASM";
      f.jump_target = JumpTarget{"dungeon", report.room_id, wg.x, wg.y};
      findings.push_back(std::move(f));
    }
    for (const auto& vc : report.dynamic_vram_conflicts) {
      ++dynamic_vram_conflict_count;
      DiagnosticFinding f;
      f.id = "dungeon_sprite_dynamic_vram_overlap";
      f.severity = DiagnosticSeverity::kWarning;
      f.location =
          absl::StrFormat("room %s slot %d", HexRoom(report.room_id), vc.slot);
      f.finding_key = absl::StrFormat(
          "dungeon_sprite_load_audit.dynamic_vram.r%03X.slot%d.d%02X.s%02X",
          report.room_id, vc.slot, vc.dynamic_sprite_id, vc.static_sprite_id);
      f.message = absl::StrFormat(
          "SPR-VRAM-001: dynamic VRAM slot %d owner %s (%s) overlaps static "
          "slot %d resident %s (%s) [%s]",
          vc.slot, Hex2(vc.dynamic_sprite_id), vc.dynamic_sprite_name, vc.slot,
          Hex2(vc.static_sprite_id), vc.static_sprite_name,
          FormatHexList(vc.static_allowed_sheets));
      f.suggested_action =
          "Remove or relocate the static slot resident or dynamic VRAM owner "
          "so they do not share the same Page-1 slot";
      f.jump_target = JumpTarget{"dungeon", report.room_id, 0, 0};
      findings.push_back(std::move(f));
    }
    const bool has_issue = report.missing_gfx ||
                           !report.world_gate_issues.empty() ||
                           !report.dynamic_vram_conflicts.empty() ||
                           !report.slot_overwrites.empty();
    if (!only_issues || has_issue) {
      emitted_reports.push_back(&report);
    }
  }

  formatter.AddField("command", GetName());
  formatter.AddField("requirements_source", resolved_req.source);
  formatter.AddField("requirements_path", resolved_req.path);
  formatter.AddField("room_count", static_cast<int>(emitted_reports.size()));
  formatter.AddField("missing_gfx_rooms", missing_rooms);
  formatter.AddField("slot_overwrite_count", overwrites);
  formatter.AddField("missing_gfx_placements", missing_placements);
  formatter.AddField("unmapped_placements", unmapped_placements);
  formatter.AddField("world_gate_mismatch_placements",
                     world_gate_mismatch_placements);
  formatter.AddField("dynamic_vram_conflicts", dynamic_vram_conflict_count);
  formatter.AddField("slow_rooms", slow_rooms);
  formatter.AddField("slow_sprites", thresholds.slow_sprites);
  formatter.AddField("slow_oam", thresholds.slow_oam);
  formatter.AddField("slow_cost", thresholds.slow_cost);
  formatter.BeginArray("rooms");
  for (const RoomSpriteLoadReport* report_ptr : emitted_reports) {
    const RoomSpriteLoadReport& report = *report_ptr;
    formatter.BeginObject();
    formatter.AddField("room", HexRoom(report.room_id));
    formatter.AddField("spriteset", Hex2(report.spriteset));
    formatter.AddField("effective_spr_gfx", Hex2(report.effective_spr_gfx));
    formatter.AddField("spriteset_ok", report.spriteset_ok);
    formatter.BeginArray("spriteset_values");
    for (uint8_t value : report.spriteset_values) {
      formatter.AddArrayItem(Hex2(value));
    }
    formatter.EndArray();
    formatter.BeginArray("effective_sheets");
    for (uint8_t sheet : report.effective_sheets) {
      formatter.AddArrayItem(Hex2(sheet));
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
    EmitOverwrites(formatter, report.slot_overwrites);
    formatter.AddField("slow_risk", report.slow_risk);
    formatter.BeginArray("missing_sheets");
    for (uint8_t sheet : report.missing_sheets) {
      formatter.AddArrayItem(Hex2(sheet));
    }
    formatter.EndArray();
    formatter.BeginArray("mismatches");
    for (const auto& issue : report.placement_issues) {
      EmitPlacementIssue(formatter, issue);
    }
    formatter.EndArray();
    if (report.saved_world.has_value()) {
      formatter.AddField("saved_world", Hex2(*report.saved_world));
    }
    formatter.BeginArray("reaching_worlds");
    for (uint8_t world : report.reaching_worlds) {
      formatter.AddArrayItem(Hex2(world));
    }
    formatter.EndArray();
    formatter.BeginArray("world_gate_mismatches");
    for (const auto& wg : report.world_gate_issues) {
      formatter.BeginObject();
      formatter.AddField("actor_index", wg.actor_index);
      formatter.AddField("sprite_id", Hex2(wg.sprite_id));
      formatter.AddField("sprite_name", wg.sprite_name);
      formatter.AddField("x", wg.x);
      formatter.AddField("y", wg.y);
      formatter.AddField("required_world", Hex2(wg.required_world));
      formatter.AddField("room_world", Hex2(wg.room_world));
      formatter.EndObject();
    }
    formatter.EndArray();
    EmitVramConflicts(formatter, report.dynamic_vram_conflicts);
    formatter.BeginArray("sprites");
    for (const SpriteTypeLoad& type : report.types) {
      formatter.BeginObject();
      formatter.AddField("sprite_id", Hex2(type.sprite_id));
      formatter.AddField("name",
                         type.resolved_name.empty()
                             ? std::string(zelda3::ResolveSpriteName(
                                   static_cast<uint16_t>(type.sprite_id)))
                             : type.resolved_name);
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

  formatter.BeginArray("findings");
  for (const auto& f : findings) {
    EmitFindingObject(formatter, f);
  }
  formatter.EndArray();
  return EmitAuditComparison(GetName(), parser, findings, formatter);
}

resources::CommandHandler::Descriptor
OverworldSpriteLoadAuditCommandHandler::Describe() const {
  resources::CommandHandler::Descriptor descriptor;
  descriptor.display_name = GetName();
  descriptor.summary =
      "Read-only audit of overworld sprite sheets, Page-1 VRAM slots, and OAM "
      "load across areas ($00-$BF) and game states (0..2).";
  descriptor.entries = {
      {"--map", "Limit the audit to one overworld map (hex 0x00..0xBF).", ""},
      {"--state", "Limit the audit to one game state (0, 1, or 2).", ""},
      {"--project",
       "Project file (.yaze/.yazeproj) to locate sprite_requirements.json.",
       ""},
      {"--code-folder",
       "Project code folder containing Data/qa/sprite_requirements.json.", ""},
      {"--requirements", "Explicit path to sprite_requirements.json.", ""},
      {"--compare", "Baseline audit JSON to emit added/removed finding deltas.",
       ""},
      {"--no-tail", "Skip tail special-world maps 0xA0..0xBF.", ""},
      {"--roots-only", "Only audit root parent maps (parent == map_id).", ""},
      {"--slow-sprites", "Sprite count that marks an area-phase slow.", "12"},
      {"--slow-tiles", "OAM tile estimate that marks an area-phase slow.",
       "44"},
      {"--only-issues",
       "Only emit area-phases with missing graphics or stream errors.", ""},
      {"--format", "json or text. JSON is the default.", "json"},
  };
  return descriptor;
}

absl::Status OverworldSpriteLoadAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser&) {
  return absl::OkStatus();
}

absl::Status OverworldSpriteLoadAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  OverworldSpriteLoadAuditOptions options;
  options.include_tail = !parser.HasFlag("no-tail");
  options.roots_only = parser.HasFlag("roots-only");
  options.only_issues = parser.HasFlag("only-issues");
  ASSIGN_OR_RETURN(
      options.map_id,
      OptionalHex(parser, "map", zelda3::kExpandedMapCount - 1, "map ID"));
  if (auto state_str = parser.GetString("state");
      state_str.has_value() && !state_str->empty()) {
    ASSIGN_OR_RETURN(const int state_val, parser.GetInt("state"));
    if (state_val < 0 || state_val > 2) {
      return absl::InvalidArgumentError("--state must be 0, 1, or 2");
    }
    options.game_state = state_val;
  }
  ASSIGN_OR_RETURN(options.slow_sprite_threshold,
                   OptionalPositive(parser, "slow-sprites", 12));
  ASSIGN_OR_RETURN(options.slow_tile_threshold,
                   OptionalPositive(parser, "slow-tiles", 44));

  ASSIGN_OR_RETURN(const auto resolved_req,
                   ResolveRequirementsCatalog(rom, parser));
  const zelda3::SpriteRequirementsCatalog* req_ptr =
      resolved_req.catalog.is_project_catalog() ? &resolved_req.catalog
                                                : nullptr;

  ASSIGN_OR_RETURN(const auto audit_result,
                   AuditOverworldSpriteLoads(*rom, options, req_ptr));

  int missing_area_phases = 0;
  int partial_conflicts = 0;
  int overwrites = 0;
  int missing_placements = 0;
  int unmapped_placements = 0;
  int stream_error_count = 0;
  int slow_area_phases = 0;
  std::vector<DiagnosticFinding> findings;

  for (const auto& area : audit_result.areas) {
    for (const auto& row : area.slot_overwrites) {
      ++overwrites;
      findings.push_back(OverwriteFinding(row, area.map_id, area.game_state));
    }
    for (const auto& vc : area.dynamic_vram_conflicts) {
      ++partial_conflicts;
      DiagnosticFinding f;
      f.id = "overworld_sprite_dynamic_vram_overlap";
      f.severity = DiagnosticSeverity::kWarning;
      f.location = absl::StrFormat("map %s phase %d slot %d", Hex2(area.map_id),
                                   area.game_state, vc.slot);
      f.finding_key = absl::StrFormat(
          "overworld_sprite_load_audit.dynamic_vram.m%02X.p%d.slot%d.d%02X.s%"
          "02X",
          area.map_id, area.game_state, vc.slot, vc.dynamic_sprite_id,
          vc.static_sprite_id);
      f.message =
          vc.overlapping_tiles.empty()
              ? absl::StrFormat(
                    "%s and %s share slot %d. Check the draw tiles.",
                    vc.dynamic_sprite_name, vc.static_sprite_name, vc.slot)
              : absl::StrFormat("%s writes %s tiles %s", vc.dynamic_sprite_name,
                                vc.static_sprite_name,
                                FormatHexList(vc.overlapping_tiles));
      f.jump_target = JumpTarget{"overworld", area.map_id};
      findings.push_back(std::move(f));
    }
    if (!area.missing_gfx.empty())
      ++missing_area_phases;
    if (!area.stream_error.empty() || !area.spriteset_ok)
      ++stream_error_count;
    if (area.likely_lag)
      ++slow_area_phases;

    if (!area.stream_error.empty()) {
      DiagnosticFinding f;
      f.id = "overworld_sprite_stream_error";
      f.severity = DiagnosticSeverity::kError;
      f.location = absl::StrFormat("map %s phase %d", Hex2(area.map_id),
                                   area.game_state);
      f.finding_key =
          absl::StrFormat("overworld_sprite_load_audit.stream_error.m%02X.p%d",
                          area.map_id, area.game_state);
      f.message = absl::StrFormat("Map %s phase %d sprite stream error: %s",
                                  Hex2(area.map_id), area.game_state,
                                  area.stream_error);
      f.suggested_action = "Inspect overworld sprite pointer table and stream";
      f.jump_target = JumpTarget{"overworld", area.map_id, 0, 0};
      findings.push_back(std::move(f));
    }

    for (const auto& issue : area.missing_gfx) {
      if (issue.status == "unmapped") {
        ++unmapped_placements;
      } else {
        ++missing_placements;
      }
      DiagnosticFinding f;
      f.id = issue.status == "unmapped" ? "overworld_sprite_unmapped"
                                        : "overworld_sprite_missing_gfx";
      f.severity = DiagnosticSeverity::kError;
      f.location = absl::StrFormat("map %s phase %d (%d,%d)", Hex2(area.map_id),
                                   area.game_state, issue.x, issue.y);
      f.finding_key = absl::StrFormat(
          "overworld_sprite_load_audit.%s.m%02X.p%d.i%d.s%02X",
          issue.status == "unmapped" ? "unmapped" : "missing_gfx", area.map_id,
          area.game_state, issue.actor_index, issue.sprite_id);
      if (issue.status == "unmapped") {
        f.message = absl::StrFormat(
            "%s: unmapped sprite %s (%s) on map %s phase %d",
            issue.diagnostic_code, Hex2(issue.sprite_id), issue.sprite_name,
            Hex2(area.map_id), area.game_state);
        f.suggested_action =
            "Add a sprite rule in Data/qa/sprite_requirements.json";
      } else {
        f.message = absl::StrFormat(
            "%s: sprite %s (%s) requires slot %d in [%s], loaded %s (ss=%s)",
            issue.diagnostic_code, Hex2(issue.sprite_id), issue.sprite_name,
            issue.required_slot, FormatHexList(issue.expected_sheets),
            Hex2(issue.loaded_sheet), Hex2(area.spr_gfx));
        f.suggested_action =
            "Change the area sprite graphicset or swap the sprite to match "
            "loaded Page-1 sheets";
      }
      f.jump_target = JumpTarget{"overworld", area.map_id, issue.x, issue.y};
      findings.push_back(std::move(f));
    }
  }

  formatter.AddField("command", GetName());
  formatter.AddField("requirements_source", resolved_req.source);
  formatter.AddField("requirements_path", resolved_req.path);
  formatter.AddField("map_capacity", audit_result.map_capacity);
  formatter.AddField("area_phase_count",
                     static_cast<int>(audit_result.areas.size()));
  formatter.AddField("missing_gfx_area_phases", missing_area_phases);
  formatter.AddField("dynamic_vram_conflicts", partial_conflicts);
  formatter.AddField("slot_overwrite_count", overwrites);
  formatter.AddField("missing_gfx_placements", missing_placements);
  formatter.AddField("unmapped_placements", unmapped_placements);
  formatter.AddField("stream_error_count", stream_error_count);
  formatter.AddField("slow_area_phases", slow_area_phases);

  formatter.BeginArray("areas");
  for (const auto& area : audit_result.areas) {
    formatter.BeginObject();
    formatter.AddField("map_id", Hex2(area.map_id));
    formatter.AddField("parent_id", Hex2(area.parent_map_id));
    formatter.AddField("state", area.game_state);
    formatter.AddField("spriteset", Hex2(area.spr_gfx));
    formatter.AddField("spriteset_ok", area.spriteset_ok);
    formatter.BeginArray("effective_sheets");
    for (uint8_t sheet : area.effective_sheets) {
      formatter.AddArrayItem(Hex2(sheet));
    }
    formatter.EndArray();
    formatter.AddField("sprite_count", area.sprite_count);
    formatter.AddField("overlord_count", area.overlord_count);
    formatter.AddField("estimated_oam_tiles", area.estimated_oam_tiles);
    formatter.AddField("likely_lag", area.likely_lag);
    if (!area.stream_error.empty()) {
      formatter.AddField("stream_error", area.stream_error);
    }
    EmitOverwrites(formatter, area.slot_overwrites);
    EmitVramConflicts(formatter, area.dynamic_vram_conflicts);
    formatter.BeginArray("missing_gfx");
    for (const auto& issue : area.missing_gfx) {
      EmitPlacementIssue(formatter, issue);
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("findings");
  for (const auto& f : findings) {
    EmitFindingObject(formatter, f);
  }
  formatter.EndArray();
  return EmitAuditComparison(GetName(), parser, findings, formatter);
}

}  // namespace yaze::cli::handlers
