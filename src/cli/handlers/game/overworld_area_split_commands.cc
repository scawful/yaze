#include "cli/handlers/game/overworld_area_split_commands.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_format.h"
#include "core/features.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::cli {
namespace {

using Json = nlohmann::json;
using Endpoint = zelda3::OverworldAreaSplitEndpoint;

std::string Hex(int value, int width = 2) {
  return absl::StrFormat("$%0*X", width, value);
}

absl::Status CheckInputUnchanged(const std::filesystem::path& path,
                                 const std::vector<uint8_t>& expected) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return absl::FailedPreconditionError("Input ROM is no longer readable");
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
  if (bytes != expected)
    return absl::FailedPreconditionError(
        "Input ROM changed or has a copier header; nothing was published");
  return absl::OkStatus();
}

// Stored endpoint fields in row order. Rows keep their index across a save.
using EntranceRow = std::tuple<int, int, int, bool, bool>;
using ReturnRow = std::array<int, 14>;

std::vector<EntranceRow> EntranceRows(
    const std::vector<zelda3::OverworldEntrance>& list) {
  std::vector<EntranceRow> rows;
  for (const auto& e : list)
    rows.emplace_back(e.deleted ? -1 : e.map_id_, e.deleted ? -1 : e.map_pos_,
                      e.entrance_id_, e.is_hole_ && !e.deleted, e.deleted);
  return rows;
}

std::vector<ReturnRow> ReturnRows(
    const std::vector<zelda3::OverworldExit>& list) {
  std::vector<ReturnRow> rows;
  for (const auto& e : list)
    rows.push_back({e.room_id_, e.map_id_, e.map_pos_, e.y_scroll_, e.x_scroll_,
                    e.deleted_ ? 0xFFFF : e.y_player_,
                    e.deleted_ ? 0xFFFF : e.x_player_, e.y_camera_, e.x_camera_,
                    e.scroll_mod_y_, e.scroll_mod_x_, e.door_type_1_,
                    e.door_type_2_, e.deleted_});
  return rows;
}

// Live sprites of one phase as (id, owner, x, y, identity). Save groups rows
// by owner, so a reload may reorder them; the set is what must survive.
using ActorKey = std::tuple<int, int, int, int, std::optional<uint32_t>>;

std::vector<ActorKey> Actors(const zelda3::Overworld& overworld,
                             const zelda3::OverworldAreaSnapshot& areas,
                             int phase) {
  std::vector<ActorKey> actors;
  const auto sprites = overworld.sprites(phase);
  for (size_t row = 0;
       row < sprites.size() && row < areas.sprites[phase].size(); ++row) {
    if (sprites[row].deleted())
      continue;
    const auto& area = areas.sprites[phase][row];
    actors.emplace_back(sprites[row].id(), area.owner, area.x, area.y,
                        area.placement_id);
  }
  std::sort(actors.begin(), actors.end());
  return actors;
}

using ItemKey = std::tuple<int, int, int, int>;

std::vector<ItemKey> Items(const zelda3::Overworld& overworld,
                           const zelda3::OverworldAreaSnapshot& areas) {
  std::vector<ItemKey> items;
  const auto& list = overworld.all_items();
  for (size_t row = 0; row < list.size() && row < areas.items.size(); ++row) {
    if (list[row].deleted)
      continue;
    const auto& area = areas.items[row];
    items.emplace_back(list[row].id_, area.owner, area.x, area.y);
  }
  std::sort(items.begin(), items.end());
  return items;
}

Json EndpointValues(const Endpoint& endpoint, const Endpoint::Values& values) {
  Json json = {{"map", Hex(values.map)}, {"position", Hex(values.position, 4)}};
  if (endpoint.kind == Endpoint::Kind::kReturn) {
    json["x_scroll"] = values.x_scroll;
    json["y_scroll"] = values.y_scroll;
    json["x_camera"] = values.x_camera;
    json["y_camera"] = values.y_camera;
  }
  return json;
}

absl::Status SplitLargeArea(Rom* rom, const resources::ArgumentParser& parser,
                            resources::OutputFormatter& formatter,
                            const resources::CommandInvocationContext& context,
                            const project::YazeProject* project) {
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError("Target must be a loaded native ROM");
  int map = 0;
  if (!util::ParseHexString(*parser.GetString("map"), &map) || map < 0 ||
      map > 0xBF)
    return absl::InvalidArgumentError("--map must be hex $00-$BF");
  const bool write = parser.HasFlag("write");
  const auto output_arg = parser.GetString("output");
  if (write && !output_arg)
    return absl::InvalidArgumentError(
        "--write publishes only to an explicit new --output file");
  // Preserve the active project and scoped policy before copying the ROM.
  const auto policy = rom->CheckLayoutSaveable();
  if (absl::IsPermissionDenied(policy))
    return policy;
  if (project &&
      project->rom_metadata.write_policy == project::RomWritePolicy::kReadOnly)
    return absl::PermissionDeniedError(
        "Area split refused by read_only project policy");
  const auto before = rom->vector();
  const auto saved_addresses = core::RomSettings::Get().address_overrides();
  if (project)
    core::RomSettings::Get().SetAddressOverrides(
        project->rom_address_overrides);
  auto restore_addresses = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(saved_addresses); });
  std::optional<std::filesystem::path> output;
  if (output_arg) {
    ASSIGN_OR_RETURN(output, resources::ResolveStableArtifactPath(*output_arg));
    RETURN_IF_ERROR(
        resources::RejectArtifactRomAliases("output", *output, context));
    std::error_code ec;
    if (std::filesystem::exists(*output, ec) || ec)
      return absl::AlreadyExistsError("--output must be a new file");
  }

  Rom staged;
  Rom::LoadOptions load_options;
  load_options.load_resource_labels = false;
  RETURN_IF_ERROR(staged.LoadFromData(before, load_options));
  if (parser.HasLyraWriteAdmission())
    staged.EnableExperimentalPageTile16();
  RETURN_IF_ERROR(staged.CheckLayoutSaveable());
  const auto layout = staged.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(layout))
    return absl::FailedPreconditionError("Area split requires native layout");
  if (layout.revision == 5 && !parser.HasLyraWriteAdmission())
    return absl::FailedPreconditionError(
        "Revision5 requires --allow-lyra-layout-writes (or "
        "--experimental-page-tile16)");
  zelda3::Overworld target(&staged);
  RETURN_IF_ERROR(target.Load(&staged));
  ASSIGN_OR_RETURN(const auto baseline, target.CaptureNativeAreaSnapshot());
  ASSIGN_OR_RETURN(const auto rows_before,
                   zelda3::PlanExpandedOverworldGeometry(baseline.geometry));
  const auto terrain_before = target.map_tiles();
  const auto entrances_before = EntranceRows(target.entrances());
  const auto holes_before = EntranceRows(target.holes());
  const auto returns_before = ReturnRows(*target.mutable_exits());

  ASSIGN_OR_RETURN(const auto split,
                   target.SplitNativeLargeAreaIntoWides(
                       map, parser.HasFlag("accept-south-sprite-sets")));
  ASSIGN_OR_RETURN(const auto rows_after,
                   zelda3::PlanExpandedOverworldGeometry(split.after.geometry));
  const std::array<int, 4> members = {split.north, split.north + 1, split.south,
                                      split.south + 1};
  auto is_member = [&](int id) {
    return std::find(members.begin(), members.end(), id) != members.end();
  };
  // Every screen is compared. Only the four members may change owner or size.
  Json geometry = Json::array();
  for (size_t id = 0; id < rows_after.size(); ++id) {
    const auto& was = rows_before[id];
    const auto& now = rows_after[id];
    if (was == now)
      continue;
    if ((was.parent != now.parent || was.size != now.size) &&
        !is_member(static_cast<int>(id)))
      return absl::InternalError(absl::StrFormat(
          "Split would regroup foreign map $%02X", static_cast<int>(id)));
    Json row = {{"map", Hex(static_cast<int>(id))}};
    if (was.parent != now.parent)
      row["parent"] = {Hex(was.parent), Hex(now.parent)};
    if (was.size != now.size)
      row["size"] = {static_cast<int>(was.size), static_cast<int>(now.size)};
    for (size_t word = 0; word < was.words.size(); ++word)
      if (was.words[word] != now.words[word])
        row[absl::StrFormat("table%d", static_cast<int>(word) + 8)] = {
            Hex(was.words[word], 4), Hex(now.words[word], 4)};
    geometry.push_back(std::move(row));
  }
  // Nothing outside the split area may move before the save either.
  int foreign_changes = 0;
  for (size_t id = 0; id < baseline.geometry.size(); ++id) {
    if (is_member(static_cast<int>(id)))
      continue;
    foreign_changes += baseline.geometry[id] != split.after.geometry[id];
    foreign_changes += baseline.profiles[id] != split.after.profiles[id];
  }
  foreign_changes += baseline.pages != split.after.pages;
  for (int phase = 0; phase < 3; ++phase)
    for (size_t row = 0; row < baseline.sprites[phase].size(); ++row)
      foreign_changes +=
          baseline.sprites[phase][row] != split.after.sprites[phase][row] &&
          !is_member(baseline.sprites[phase][row].owner);
  for (size_t row = 0; row < baseline.items.size(); ++row)
    foreign_changes += baseline.items[row] != split.after.items[row] &&
                       !is_member(baseline.items[row].owner);
  if (foreign_changes)
    return absl::InternalError(absl::StrFormat(
        "Split would change %d values outside area $%02X; nothing was saved",
        foreign_changes, map));

  const auto old_flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = old_flags; });
  auto& flags = core::FeatureFlags::get();
  flags.overworld.kSaveOverworldMaps = false;
  flags.overworld.kSaveOverworldProperties = true;
  flags.overworld.kSaveOverworldSprites = true;
  flags.overworld.kSaveOverworldEntrances = true;
  flags.overworld.kSaveOverworldExits = true;
  flags.overworld.kSaveOverworldItems = true;
  flags.kSaveAllPalettes = false;
  flags.kSaveGfxGroups = false;
  flags.dungeon.kSavePalettes = false;
  const auto allowed_ranges = target.GetProjectedWriteRanges();
  RETURN_IF_ERROR(target.SaveNativeTerrain());
  if (staged.size() != before.size())
    return absl::DataLossError("Area split save resized the ROM");
  const auto after_layout = staged.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(after_layout) ||
      after_layout.capacity != layout.capacity ||
      after_layout.entries.size() != layout.entries.size())
    return absl::DataLossError("Area split changed native directory identity");
  for (const auto& entry : layout.entries) {
    const auto found =
        std::find_if(after_layout.entries.begin(), after_layout.entries.end(),
                     [&](const auto& item) { return item.id == entry.id; });
    if (found == after_layout.entries.end() ||
        found->pc_address != entry.pc_address || found->count != entry.count ||
        found->stride != entry.stride)
      return absl::DataLossError(absl::StrFormat(
          "Area split relocated or reshaped native table %d", entry.id));
  }
  size_t changed_bytes = 0;
  for (size_t pc = 0; pc < staged.size(); ++pc) {
    if (staged.vector()[pc] == before[pc])
      continue;
    ++changed_bytes;
    if (std::none_of(allowed_ranges.begin(), allowed_ranges.end(),
                     [pc](const auto& range) {
                       return pc >= range.first && pc < range.second;
                     }))
      return absl::DataLossError(absl::StrFormat(
          "Area split changed unowned byte PC $%06X; nothing was published",
          static_cast<int>(pc)));
  }

  Rom reopened;
  RETURN_IF_ERROR(reopened.LoadFromData(staged.vector(), load_options));
  if (parser.HasLyraWriteAdmission())
    reopened.EnableExperimentalPageTile16();
  zelda3::Overworld fresh(&reopened);
  RETURN_IF_ERROR(fresh.Load(&reopened));
  ASSIGN_OR_RETURN(const auto saved, fresh.CaptureNativeAreaSnapshot());
  if (saved.geometry != split.after.geometry)
    return absl::DataLossError("Split geometry did not read back");
  if (saved.pages != split.after.pages)
    return absl::DataLossError("Page properties did not read back");
  for (size_t id = 0; id < saved.geometry.size(); ++id)
    if (saved.geometry[id].parent == static_cast<int>(id) &&
        saved.profiles[id] != split.after.profiles[id])
      return absl::DataLossError(absl::StrFormat(
          "Area $%02X profile did not read back", static_cast<int>(id)));
  for (int phase = 0; phase < 3; ++phase)
    if (Actors(fresh, saved, phase) != Actors(target, split.after, phase))
      return absl::DataLossError(absl::StrFormat(
          "Phase %d sprites or their identities did not read back", phase));
  if (Items(fresh, saved) != Items(target, split.after))
    return absl::DataLossError("Items did not read back");
  if (EntranceRows(fresh.entrances()) != EntranceRows(target.entrances()) ||
      EntranceRows(fresh.holes()) != EntranceRows(target.holes()))
    return absl::DataLossError("Entrance or hole cold readback differs");
  if (ReturnRows(*fresh.mutable_exits()) != ReturnRows(*target.mutable_exits()))
    return absl::DataLossError("Return cold readback differs");
  const auto terrain_after = fresh.map_tiles();
  if (terrain_after.light_world != terrain_before.light_world ||
      terrain_after.dark_world != terrain_before.dark_world ||
      terrain_after.special_world != terrain_before.special_world)
    return absl::DataLossError("Area split changed terrain");
  // Endpoints outside the split area keep every stored value.
  auto foreign_rows = [&](const auto& was, const auto& now,
                          const auto& touched) {
    if (was.size() != now.size())
      return false;
    for (size_t row = 0; row < was.size(); ++row) {
      const bool ours =
          std::any_of(touched.begin(), touched.end(),
                      [&](const auto& entry) { return entry.first == row; });
      if (!ours && was[row] != now[row])
        return false;
    }
    return true;
  };
  if (!foreign_rows(entrances_before, EntranceRows(fresh.entrances()),
                    split.rows_after.entrances) ||
      !foreign_rows(holes_before, EntranceRows(fresh.holes()),
                    split.rows_after.holes) ||
      !foreign_rows(returns_before, ReturnRows(*fresh.mutable_exits()),
                    split.rows_after.returns))
    return absl::DataLossError(
        "Area split changed an endpoint outside the split area");

  if (rom->vector() != before)
    return absl::FailedPreconditionError(
        "Input model changed before publication");
  if (context.active_rom_path)
    RETURN_IF_ERROR(CheckInputUnchanged(*context.active_rom_path, before));
  if (write) {
    if (!context.active_rom_path)
      return absl::FailedPreconditionError(
          "Publishing requires an identified target input file");
    RETURN_IF_ERROR(project::WriteProjectFileAtomically(
        output->string(),
        absl::string_view(reinterpret_cast<const char*>(staged.data()),
                          staged.size()),
        false));
  }

  formatter.BeginObject("Overworld Split Large Area");
  formatter.AddField("write_status", write ? "new-output" : "dry-run");
  formatter.AddField("north", Hex(split.north));
  formatter.AddField("south", Hex(split.south));
  formatter.AddField("geometry_rows_compared",
                     static_cast<int>(rows_after.size()));
  formatter.AddField("geometry_rows_changed",
                     static_cast<int>(geometry.size()));
  formatter.BeginArray("geometry");
  for (const auto& row : geometry)
    formatter.AddRawJsonArrayItem(row.dump());
  formatter.EndArray();
  formatter.BeginArray("endpoints");
  for (const auto& endpoint : split.endpoints) {
    const char* kind = endpoint.kind == Endpoint::Kind::kEntrance ? "entrance"
                       : endpoint.kind == Endpoint::Kind::kHole   ? "hole"
                                                                  : "return";
    Json row = {{"kind", kind},
                {"row", endpoint.row},
                {"id", Hex(endpoint.id,
                           endpoint.kind == Endpoint::Kind::kReturn ? 3 : 2)},
                {"world_x", endpoint.world_x},
                {"world_y", endpoint.world_y},
                {"changed", !(endpoint.before == endpoint.after)},
                {"before", EndpointValues(endpoint, endpoint.before)},
                {"after", EndpointValues(endpoint, endpoint.after)}};
    formatter.AddRawJsonArrayItem(row.dump());
  }
  formatter.EndArray();
  formatter.BeginArray("actors");
  for (const auto& actor : split.actors) {
    Json row = {
        {"phase", actor.phase},
        {"row", actor.row},
        {"id", Hex(actor.id)},
        {"before", {Hex(actor.before.owner), actor.before.x, actor.before.y}},
        {"after", {Hex(actor.after.owner), actor.after.x, actor.after.y}}};
    if (actor.after.placement_id)
      row["placement_id"] = *actor.after.placement_id;
    row["identity_kept"] =
        actor.before.placement_id == actor.after.placement_id;
    formatter.AddRawJsonArrayItem(row.dump());
  }
  formatter.EndArray();
  formatter.BeginArray("appearance");
  for (const auto& change : split.appearance) {
    using Field = zelda3::OverworldAreaSplitAppearance::Field;
    Json row = {
        {"map", Hex(split.south)},
        {"field", change.field == Field::kSpriteGraphics ? "sprite_graphics"
                                                         : "sprite_palette"},
        {"phase", change.phase},
        {"before", Hex(change.before)},
        {"after", Hex(change.after)},
        {"moved_sprites", change.moved_sprites}};
    formatter.AddRawJsonArrayItem(row.dump());
  }
  formatter.EndArray();
  formatter.BeginArray("items");
  for (const auto& item : split.items) {
    Json row = {
        {"row", item.row},
        {"id", Hex(item.id)},
        {"before", {Hex(item.before.owner), item.before.x, item.before.y}},
        {"after", {Hex(item.after.owner), item.after.x, item.after.y}}};
    formatter.AddRawJsonArrayItem(row.dump());
  }
  formatter.EndArray();
  formatter.AddField("foreign_changes", 0);
  formatter.AddField("changed_bytes", static_cast<int>(changed_bytes));
  formatter.AddField("verified_reload", true);
  if (output)
    formatter.AddField("output", output->string());
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace

absl::Status OverworldSplitLargeAreaCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext context;
  if (rom && !rom->filename().empty()) {
    context.source_rom_path = rom->filename();
    context.active_rom_path = rom->filename();
  }
  return ExecuteWithContext(rom, parser, formatter, context);
}

absl::Status OverworldSplitLargeAreaCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  return SplitLargeArea(rom, parser, formatter, invocation_context, project_);
}

}  // namespace yaze::cli
