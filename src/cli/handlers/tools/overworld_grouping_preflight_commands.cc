#include "cli/handlers/tools/overworld_grouping_preflight_commands.h"

#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/hex.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_grouping_preflight.h"

namespace yaze::cli {
namespace {

absl::StatusOr<int> ParseMapId(absl::string_view text) {
  int value = 0;
  if (!util::ParseHexString(text, &value) || value < 0 || value > 0xBF)
    return absl::InvalidArgumentError(
        absl::StrFormat("Map id must be hex $00-$BF (got '%s')", text));
  return value;
}

absl::StatusOr<std::vector<int>> ParseMembers(absl::string_view text) {
  std::vector<int> members;
  for (absl::string_view part : absl::StrSplit(text, ',', absl::SkipEmpty())) {
    ASSIGN_OR_RETURN(int map_id, ParseMapId(absl::StripAsciiWhitespace(part)));
    members.push_back(map_id);
  }
  if (members.empty())
    return absl::InvalidArgumentError("--members must list at least one map");
  return members;
}

absl::StatusOr<zelda3::GroupingContactLabel> ParseContact(
    absl::string_view text) {
  const auto pos = text.find(':');
  if (pos == absl::string_view::npos || pos == 0 || pos + 1 >= text.size())
    return absl::InvalidArgumentError(
        "--contact expects id:label (design label only)");
  zelda3::GroupingContactLabel contact;
  contact.id = std::string(text.substr(0, pos));
  contact.label = std::string(text.substr(pos + 1));
  return contact;
}

}  // namespace

absl::Status OverworldGroupingPreflightCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded())
    return absl::FailedPreconditionError("ROM not loaded");

  ASSIGN_OR_RETURN(const int parent, ParseMapId(*parser.GetString("parent")));
  ASSIGN_OR_RETURN(const auto size,
                   zelda3::ParseAreaSizeName(*parser.GetString("size")));
  ASSIGN_OR_RETURN(const auto members,
                   ParseMembers(*parser.GetString("members")));

  std::vector<zelda3::GroupingContactLabel> contacts;
  if (auto contact = parser.GetString("contact"); contact.has_value()) {
    for (absl::string_view part :
         absl::StrSplit(*contact, ';', absl::SkipEmpty())) {
      ASSIGN_OR_RETURN(auto row,
                       ParseContact(absl::StripAsciiWhitespace(part)));
      contacts.push_back(std::move(row));
    }
  }

  // The command registry also runs in-process. A failed copy or preflight
  // must leave the caller's ROM, filename and experimental flags unchanged.
  Rom working(*rom);
  working.AdoptExperimentalPageTile16(*rom);
  rom = &working;
  if (parser.HasLyraWriteAdmission())
    rom->EnableExperimentalPageTile16();

  const auto layout = rom->InspectLyraLayout();
  if (rom::IsNativeSpecialOverworldLayout(layout) && layout.revision == 5 &&
      !parser.HasLyraWriteAdmission()) {
    return absl::FailedPreconditionError(
        "Revision5 native ROM requires --allow-lyra-layout-writes (or "
        "--experimental-page-tile16)");
  }

  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));

  zelda3::GroupingPreflightRequest request;
  request.parent = parent;
  request.size = size;
  request.members = members;
  request.contacts = std::move(contacts);

  const bool split = size == zelda3::AreaSizeEnum::SmallArea;
  auto footprint_size = size;
  if (split) {
    const auto* map = overworld.overworld_map(parent);
    if (!rom::IsNativeSpecialOverworldLayout(layout) || !map ||
        map->parent() != parent ||
        (map->area_size() != zelda3::AreaSizeEnum::WideArea &&
         map->area_size() != zelda3::AreaSizeEnum::TallArea))
      return absl::InvalidArgumentError(
          "A split requires the native root of a wide or tall pair");
    footprint_size = map->area_size();
  }
  ASSIGN_OR_RETURN(const auto footprint,
                   zelda3::ProposedGroupingFootprint(parent, footprint_size));
  std::set<int> needed(footprint.begin(), footprint.end());
  needed.insert(members.begin(), members.end());
  // Expand to every sibling of current multi-area parents that touch the
  // proposal so orphan detection can see displaced maps.
  for (bool grew = true; grew;) {
    grew = false;
    std::vector<int> seed(needed.begin(), needed.end());
    for (int map_id : seed) {
      if (map_id < 0 || map_id >= overworld.materialized_map_count())
        continue;
      const auto* map = overworld.overworld_map(map_id);
      if (map == nullptr)
        continue;
      auto absorb = [&](int parent_id, zelda3::AreaSizeEnum area_size) {
        if (area_size == zelda3::AreaSizeEnum::SmallArea)
          return;
        auto full = zelda3::ProposedGroupingFootprint(parent_id, area_size);
        if (!full.ok())
          return;
        for (int sibling : *full) {
          if (needed.insert(sibling).second)
            grew = true;
        }
      };
      const auto* parent_map = overworld.overworld_map(map->parent());
      absorb(map->parent(),
             parent_map ? parent_map->area_size() : map->area_size());
    }
  }
  for (int map_id : needed) {
    if (map_id < 0 || map_id >= overworld.materialized_map_count())
      return absl::InvalidArgumentError(
          absl::StrFormat("Map $%02X is outside this ROM's overworld", map_id));
    const auto* map = overworld.overworld_map(map_id);
    if (map == nullptr)
      return absl::FailedPreconditionError(
          absl::StrFormat("Overworld map $%02X is unavailable", map_id));
    zelda3::GroupingMapSnapshot snap;
    snap.map_id = map_id;
    snap.parent = map->parent();
    snap.size = map->area_size();
    snap.area_graphics = map->area_graphics();
    snap.area_palette = map->area_palette();
    snap.main_palette = map->main_palette();
    snap.animated_gfx = map->animated_gfx();
    snap.subscreen_overlay = map->subscreen_overlay();
    request.current.push_back(snap);
  }

  ASSIGN_OR_RETURN(const auto report,
                   zelda3::BuildGroupingPreflightReport(request));

  // Guarded copy-only apply. Never writes the source ROM: refuses without
  // Lyra write admission, on any blocking preflight finding, on an existing or
  // source-identical target, and unless --members is exactly the footprint.
  bool copied = false;
  if (auto out = parser.GetString("out"); out.has_value()) {
    if (!rom::IsNativeSpecialOverworldLayout(layout))
      return absl::FailedPreconditionError(
          "Copy-out requires native map storage");
    if (out->empty() || !parser.HasLyraWriteAdmission())
      return absl::FailedPreconditionError(
          "--out needs a path and --allow-lyra-layout-writes");
    if (!report.blocking.empty() || !report.profile_mismatches.empty() ||
        report.requested_members != report.proposed_footprint ||
        report.proposed_footprint.size() != 2 ||
        size == zelda3::AreaSizeEnum::LargeArea)
      return absl::FailedPreconditionError(
          "Copy-out supports only a clean wide/tall join or split whose "
          "--members equal the footprint");
    std::error_code ec;
    const std::filesystem::path target(*out);
    if (std::filesystem::symlink_status(target, ec).type() !=
        std::filesystem::file_type::not_found)
      return absl::AlreadyExistsError(
          "--out must be a new file different from the source ROM");
    RETURN_IF_ERROR(overworld.ConfigureMultiAreaMap(parent, size));
    RETURN_IF_ERROR(overworld.Save(rom));
    Rom::SaveSettings settings;
    settings.filename = *out;
    RETURN_IF_ERROR(rom->SaveToFile(settings));
    // Reload the copy and prove grouping, entrance positions and exit
    // owners/player positions survived.
    Rom copy;
    RETURN_IF_ERROR(copy.LoadFromFile(*out));
    copy.EnableExperimentalPageTile16();
    zelda3::Overworld reread(&copy);
    RETURN_IF_ERROR(reread.Load(&copy));
    for (int id : report.proposed_footprint) {
      const auto* m = reread.overworld_map(id);
      if (m == nullptr || m->parent() != (split ? id : parent) ||
          m->area_size() != size)
        return absl::DataLossError("Copy reload lost the grouping");
    }
    const auto& a = overworld.entrances();
    const auto& b = reread.entrances();
    if (a.size() != b.size())
      return absl::DataLossError("Copy reload changed entrance count");
    for (size_t i = 0; i < a.size(); ++i)
      if (a[i].deleted != b[i].deleted ||
          (!a[i].deleted &&
           (a[i].x_ != b[i].x_ || a[i].y_ != b[i].y_ ||
            a[i].map_id_ != b[i].map_id_ || a[i].map_pos_ != b[i].map_pos_ ||
            a[i].entrance_id_ != b[i].entrance_id_ ||
            a[i].is_hole_ != b[i].is_hole_)))
        return absl::DataLossError("Copy reload moved an entrance");
    const auto& ea = *overworld.exits();
    const auto& eb = *reread.exits();
    if (ea.size() != eb.size())
      return absl::DataLossError("Copy reload changed exit count");
    for (size_t i = 0; i < ea.size(); ++i) {
      const auto& x = ea[i];
      const auto& y = eb[i];
      if (x.deleted_ != y.deleted_ ||
          (!x.deleted_ &&
           (x.x_player_ != y.x_player_ || x.y_player_ != y.y_player_ ||
            x.room_id_ != y.room_id_ || x.map_id_ != y.map_id_ ||
            x.x_scroll_ != y.x_scroll_ || x.y_scroll_ != y.y_scroll_ ||
            x.x_camera_ != y.x_camera_ || x.y_camera_ != y.y_camera_ ||
            x.map_pos_ != y.map_pos_)))
        return absl::DataLossError("Copy reload changed an exit");
    }
    copied = true;
  }

  if (formatter.IsJson()) {
    const auto json =
        nlohmann::ordered_json::parse(zelda3::GroupingPreflightToJson(report));
    for (auto it = json.begin(); it != json.end(); ++it)
      formatter.AddRawJsonField(it.key(), it.value().dump());
  } else {
    formatter.AddRawText(zelda3::FormatGroupingPreflightText(report));
  }
  if (copied)
    formatter.AddField("copy_written", "true");
  return absl::OkStatus();
}

}  // namespace yaze::cli
