#include "cli/handlers/game/overworld_scratch_commands.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "app/service/project_render_data.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/util/hex_util.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/scratch_workspace.h"

namespace yaze::cli::handlers {
namespace {

struct RectSpec {
  int x = 0;
  int y = 0;
  int w = 1;
  int h = 1;
};

absl::StatusOr<std::filesystem::path> ResolveScratchFilePath(
    const resources::ArgumentParser& parser,
    const project::YazeProject* project) {
  if (auto file_arg = parser.GetString("file");
      file_arg.has_value() && !file_arg->empty()) {
    return std::filesystem::path(*file_arg);
  }
  if (project != nullptr) {
    const std::string proj_path = project->OverworldScratchPath();
    if (!proj_path.empty()) {
      return std::filesystem::path(proj_path);
    }
  }
  return absl::InvalidArgumentError(
      "Provide --file=<path> or --project-context=<project.yaze>");
}

absl::StatusOr<RectSpec> ParseRectArg(const std::string& raw) {
  const std::vector<std::string> parts =
      absl::StrSplit(raw, ',', absl::SkipEmpty());
  if (parts.size() != 4) {
    return absl::InvalidArgumentError(
        "--rect must be four comma-separated integers: x,y,w,h");
  }
  RectSpec r;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(parts[0]), &r.x) ||
      !absl::SimpleAtoi(absl::StripAsciiWhitespace(parts[1]), &r.y) ||
      !absl::SimpleAtoi(absl::StripAsciiWhitespace(parts[2]), &r.w) ||
      !absl::SimpleAtoi(absl::StripAsciiWhitespace(parts[3]), &r.h)) {
    return absl::InvalidArgumentError(
        "--rect entries must be valid integers: x,y,w,h");
  }
  if (r.x < 0 || r.y < 0 || r.w < 1 || r.h < 1 || r.w > 32 || r.h > 32 ||
      r.x + r.w > 32 || r.y + r.h > 32) {
    return absl::InvalidArgumentError(
        "--rect must lie within 0..31 local map tiles (w,h in 1..32)");
  }
  return r;
}

int MapCountForRom(const Rom* rom) {
  if (rom != nullptr) {
    const auto layout = rom->InspectLyraLayout();
    if (rom::IsNativeSpecialOverworldLayout(layout)) {
      return layout.capacity;
    }
  }
  return zelda3::kNumOverworldMaps;
}

class ScopedProjectRomAddresses {
 public:
  explicit ScopedProjectRomAddresses(const project::YazeProject* project)
      : active_(project != nullptr),
        saved_(core::RomSettings::Get().address_overrides()) {
    if (project != nullptr) {
      core::RomSettings::Get().SetAddressOverrides(
          project->rom_address_overrides);
    }
  }
  ~ScopedProjectRomAddresses() {
    if (active_) {
      core::RomSettings::Get().SetAddressOverrides(saved_);
    }
  }

 private:
  bool active_ = false;
  core::RomAddressOverrides saved_;
};

int CountOpaqueCells(const zelda3::ScratchPage& page) {
  if (!page.in_use) {
    return 0;
  }
  int count = 0;
  for (int y = 0; y < page.height; ++y) {
    for (int x = 0; x < page.width; ++x) {
      const int tid = page.tile_data[x][y];
      if (!zelda3::TileBrush::IsTransparent(tid)) {
        ++count;
      }
    }
  }
  return count;
}

std::optional<std::string> OutputPathArg(
    const resources::ArgumentParser& parser) {
  if (auto out = parser.GetString("out"); out.has_value() && !out->empty()) {
    return out;
  }
  if (auto out = parser.GetString("output"); out.has_value() && !out->empty()) {
    return out;
  }
  return std::nullopt;
}

}  // namespace

// ============================================================================
// overworld-scratch-list
// ============================================================================

resources::CommandHandler::Descriptor
OverworldScratchListCommandHandler::Describe() const {
  Descriptor d;
  d.display_name = "Overworld Scratch List";
  d.summary = GetDescription();
  d.entries = {
      {"--file", "Path to scratch_sets.json or ScratchPad.dat", ""},
      {"--category", "Optional category filter (case-insensitive)", ""},
  };
  return d;
}

absl::Status OverworldScratchListCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ResolveScratchFilePath(parser, project_).status();
}

absl::Status OverworldScratchListCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const auto path, ResolveScratchFilePath(parser, project_));
  zelda3::ScratchWorkspace ws;
  RETURN_IF_ERROR(ws.Load(path));

  const std::string cat_filter =
      absl::AsciiStrToLower(parser.GetString("category").value_or(""));

  nlohmann::json sets_json = nlohmann::json::array();
  int total_patterns = 0;
  for (const auto& page : ws.state().pages) {
    if (!cat_filter.empty() &&
        absl::AsciiStrToLower(page.category) != cat_filter) {
      continue;
    }
    nlohmann::json pats = nlohmann::json::array();
    for (const auto& pat : page.patterns) {
      pats.push_back({
          {"name", pat.name},
          {"role", pat.role},
          {"rect",
           {{"x", pat.x},
            {"y", pat.y},
            {"width", pat.width},
            {"height", pat.height}}},
      });
      ++total_patterns;
    }
    nlohmann::json slots = nlohmann::json::object();
    for (const auto& [slot, sheet] : page.gfx_slot_overrides) {
      slots[std::to_string(slot)] = absl::StrFormat("0x%02X", sheet);
    }
    nlohmann::json entry = {
        {"id", page.id},
        {"name", page.name},
        {"category", page.category},
        {"width", page.width},
        {"height", page.height},
        {"in_use", page.in_use},
        {"opaque_cells", CountOpaqueCells(page)},
        {"lock_preview_map", page.lock_preview_map},
        {"gfx_slot_overrides", std::move(slots)},
        {"tags", page.tags},
        {"pattern_count", static_cast<int>(page.patterns.size())},
        {"patterns", std::move(pats)},
    };
    if (page.source_map >= 0) {
      entry["preview_map"] = absl::StrFormat("0x%02X", page.source_map);
    } else {
      entry["preview_map"] = nullptr;
    }
    if (page.palette_override.has_value()) {
      entry["palette_override"] =
          absl::StrFormat("0x%02X", *page.palette_override);
    } else {
      entry["palette_override"] = nullptr;
    }
    sets_json.push_back(std::move(entry));
  }

  formatter.AddField("file", path.string());
  formatter.AddField("set_count", static_cast<int>(sets_json.size()));
  formatter.AddField("pattern_count", total_patterns);
  formatter.AddField("tile_label_count",
                     static_cast<int>(ws.state().tile_labels.size()));
  formatter.AddRawJsonField("sets", sets_json.dump());
  return absl::OkStatus();
}

// ============================================================================
// overworld-scratch-import
// ============================================================================

bool OverworldScratchImportCommandHandler::RequiresRomForArgs(
    const resources::ArgumentParser& parser) const {
  return parser.GetString("from-map").has_value();
}

resources::CommandHandler::Descriptor
OverworldScratchImportCommandHandler::Describe() const {
  Descriptor d;
  d.display_name = "Overworld Scratch Import";
  d.summary = GetDescription();
  d.entries = {
      {"--file", "Destination scratch_sets.json or ScratchPad.dat path", ""},
      {"--from-json", "Import/merge from a v1 or v2 pattern book JSON file",
       ""},
      {"--from-map",
       "Extract a Tile16 rect directly from hex map ID (0x00..0xBF)", ""},
      {"--rect", "Local Tile16 rectangle x,y,w,h (used with --from-map)", ""},
      {"--set", "Target scratch set name", ""},
      {"--name", "Optional named pattern label for --from-map extraction", ""},
      {"--role", "Optional pattern role (default: landmark)", "landmark"},
      {"--category", "Optional category label for target set", ""},
      {"--merge", "Merge into existing sets rather than replacing", "true"},
  };
  return d;
}

absl::Status OverworldScratchImportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ResolveScratchFilePath(parser, project_).status());
  const bool has_json = parser.GetString("from-json").has_value();
  const bool has_map = parser.GetString("from-map").has_value();
  if (has_json == has_map) {
    return absl::InvalidArgumentError(
        "Specify exactly one of --from-json=<path> or --from-map=<hex>");
  }
  if (has_map) {
    int map_id = -1;
    if (!util::ParseHexString(*parser.GetString("from-map"), &map_id) ||
        map_id < 0 || map_id >= zelda3::kExpandedMapCount) {
      return absl::InvalidArgumentError(
          "--from-map must be a hex map ID in 0x00..0xBF");
    }
    RETURN_IF_ERROR(parser.RequireArgs({"rect", "set"}));
    RETURN_IF_ERROR(ParseRectArg(*parser.GetString("rect")).status());
  }
  return absl::OkStatus();
}

absl::Status OverworldScratchImportCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  ASSIGN_OR_RETURN(const auto dst_path,
                   ResolveScratchFilePath(parser, project_));

  zelda3::ScratchWorkspace ws;
  RETURN_IF_ERROR(ws.Load(dst_path));

  if (const auto from_json = parser.GetString("from-json");
      from_json.has_value()) {
    bool merge_mode = true;
    if (const auto merge_arg = parser.GetString("merge");
        merge_arg.has_value() && !merge_arg->empty()) {
      const std::string lower = absl::AsciiStrToLower(*merge_arg);
      if (lower == "false" || lower == "0" || lower == "off" || lower == "no") {
        merge_mode = false;
      } else if (lower != "true" && lower != "1" && lower != "on" &&
                 lower != "yes") {
        return absl::InvalidArgumentError("--merge must be true or false");
      }
    }
    const bool had_pristine_default =
        ws.state().pages.size() == 1 && !ws.current().in_use &&
        ws.current().name == "Scratch Space" && ws.current().patterns.empty() &&
        ws.current().notes.empty() && ws.current().category.empty() &&
        ws.current().source_map < 0;
    const uint64_t pristine_default_id =
        had_pristine_default ? ws.current().id : 0;

    if (!merge_mode) {
      zelda3::ScratchWorkspace replacement;
      RETURN_IF_ERROR(
          replacement.ImportPatternBook(std::filesystem::path(*from_json)));
      if (replacement.state().pages.size() > 1 &&
          !replacement.state().pages.front().in_use &&
          replacement.state().pages.front().name == "Scratch Space" &&
          replacement.state().pages.front().patterns.empty() &&
          replacement.state().pages.front().notes.empty() &&
          replacement.state().pages.front().category.empty() &&
          replacement.state().pages.front().source_map < 0) {
        replacement.Select(replacement.state().pages.front().id);
        (void)replacement.DeletePage();
      }
      ws.Restore(replacement.state());
    } else {
      RETURN_IF_ERROR(ws.ImportPatternBook(std::filesystem::path(*from_json)));
      if (had_pristine_default && ws.state().pages.size() > 1) {
        if (ws.Select(pristine_default_id) && !ws.current().in_use &&
            ws.current().patterns.empty() && ws.current().notes.empty() &&
            ws.current().category.empty() && ws.current().source_map < 0) {
          (void)ws.DeletePage();
        }
      }
    }
    if (const auto target_set = parser.GetString("set");
        target_set.has_value() && !target_set->empty()) {
      if (auto* page = ws.FindPageByName(*target_set); page != nullptr) {
        ws.Select(page->id);
        if (const auto cat = parser.GetString("category");
            cat.has_value() && !cat->empty()) {
          RETURN_IF_ERROR(ws.SetPageCategory(*cat));
        }
      }
    }
    RETURN_IF_ERROR(ws.Save(dst_path));
    formatter.AddField("file", dst_path.string());
    formatter.AddField("source", *from_json);
    formatter.AddField("mode",
                       merge_mode ? "from-json-merge" : "from-json-replace");
    formatter.AddField("set_count", static_cast<int>(ws.state().pages.size()));
    formatter.AddField("tile_label_count",
                       static_cast<int>(ws.state().tile_labels.size()));
    return absl::OkStatus();
  }

  // --from-map extraction path (requires ROM).
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (parser.HasLyraWriteAdmission()) {
    rom->EnableExperimentalPageTile16();
  }
  int map_id = 0;
  util::ParseHexString(*parser.GetString("from-map"), &map_id);
  const int map_cap = MapCountForRom(rom);
  if (map_id >= map_cap) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--from-map 0x%02X is outside this ROM's %d-map overworld", map_id,
        map_cap));
  }
  ASSIGN_OR_RETURN(const RectSpec rect,
                   ParseRectArg(*parser.GetString("rect")));

  ScopedProjectRomAddresses scoped_overrides(project_);
  auto game_data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(
      app::service::LoadProjectRenderGameData(*rom, project_, *game_data));
  zelda3::Overworld ow(rom, game_data.get());
  RETURN_IF_ERROR(ow.Load(rom));

  const int world = (map_id < 0x40) ? 0 : (map_id < 0x80 ? 1 : 2);
  const int local_id = map_id - (world == 0 ? 0 : (world == 1 ? 0x40 : 0x80));
  const int map_col = local_id % 8;
  const int map_row = local_id / 8;
  ow.set_current_world(world);

  zelda3::TileBrush brush;
  brush.width = rect.w;
  brush.height = rect.h;
  brush.tile_ids.reserve(static_cast<size_t>(rect.w) * rect.h);
  for (int dy = 0; dy < rect.h; ++dy) {
    for (int dx = 0; dx < rect.w; ++dx) {
      const int gx = map_col * 32 + rect.x + dx;
      const int gy = map_row * 32 + rect.y + dy;
      brush.tile_ids.push_back(ow.GetTile(gx, gy));
    }
  }

  const std::string set_name = *parser.GetString("set");
  if (auto* existing = ws.FindPageByName(set_name); existing != nullptr) {
    ws.Select(existing->id);
  } else {
    // Reuse pristine default page if untouched; otherwise create a new page.
    if (ws.state().pages.size() == 1 && !ws.current().in_use &&
        ws.current().name == "Scratch Space") {
      RETURN_IF_ERROR(ws.Rename(set_name));
    } else {
      RETURN_IF_ERROR(ws.AddPage());
      RETURN_IF_ERROR(ws.Rename(set_name));
    }
    RETURN_IF_ERROR(ws.SetPagePreviewContext(map_id, /*lock_preview_map=*/true,
                                             std::nullopt, {}));
  }
  if (const auto cat = parser.GetString("category");
      cat.has_value() && !cat->empty()) {
    RETURN_IF_ERROR(ws.SetPageCategory(*cat));
  }
  if (ws.current().source_map < 0) {
    RETURN_IF_ERROR(ws.SetPagePreviewContext(map_id, /*lock_preview_map=*/true,
                                             ws.current().palette_override,
                                             ws.current().gfx_slot_overrides));
  }
  const std::string pat_name = parser.GetString("name").value_or(
      absl::StrFormat("map_%02X_%d_%d", map_id, rect.x, rect.y));
  const std::string pat_role = parser.GetString("role").value_or("landmark");
  ASSIGN_OR_RETURN(const auto placed,
                   ws.CaptureIntoCurrentPage(brush, pat_name, pat_role));
  RETURN_IF_ERROR(ws.Save(dst_path));

  formatter.AddField("file", dst_path.string());
  formatter.AddField("mode", "from-map");
  formatter.AddField("set", set_name);
  formatter.AddField("pattern", pat_name);
  formatter.AddField("preview_map", absl::StrFormat("0x%02X", map_id));
  formatter.AddField("placed_x", placed.first);
  formatter.AddField("placed_y", placed.second);
  formatter.AddField("width", rect.w);
  formatter.AddField("height", rect.h);
  return absl::OkStatus();
}

// ============================================================================
// overworld-scratch-validate
// ============================================================================

resources::CommandHandler::Descriptor
OverworldScratchValidateCommandHandler::Describe() const {
  Descriptor d;
  d.display_name = "Overworld Scratch Validate";
  d.summary = GetDescription();
  d.entries = {
      {"--file", "Path to scratch_sets.json or ScratchPad.dat", ""},
      {"--set", "Optional single set name to validate", ""},
      {"--strict", "Return non-zero status if any validation error is found",
       "false"},
  };
  return d;
}

absl::Status OverworldScratchValidateCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ResolveScratchFilePath(parser, project_).status();
}

absl::Status OverworldScratchValidateCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (parser.HasLyraWriteAdmission()) {
    rom->EnableExperimentalPageTile16();
  }
  ASSIGN_OR_RETURN(const auto path, ResolveScratchFilePath(parser, project_));

  zelda3::ScratchWorkspace ws;
  RETURN_IF_ERROR(ws.Load(path));

  ScopedProjectRomAddresses scoped_overrides(project_);
  auto game_data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(
      app::service::LoadProjectRenderGameData(*rom, project_, *game_data));
  zelda3::Overworld ow(rom, game_data.get());
  RETURN_IF_ERROR(ow.Load(rom));

  const int map_cap = MapCountForRom(rom);
  const int tile16_cap = static_cast<int>(ow.tiles16().size());
  const std::string set_filter = parser.GetString("set").value_or("");

  nlohmann::json issues = nlohmann::json::array();
  int error_count = 0;
  int warning_count = 0;
  int checked_sets = 0;
  int checked_patterns = 0;

  for (const auto& page : ws.state().pages) {
    if (!set_filter.empty() && page.name != set_filter) {
      continue;
    }
    ++checked_sets;
    if (page.source_map >= map_cap) {
      ++error_count;
      issues.push_back(
          {{"severity", "error"},
           {"set", page.name},
           {"detail", absl::StrFormat("preview_map 0x%02X exceeds ROM map "
                                      "count (%d)",
                                      page.source_map, map_cap)}});
    }
    if (page.lock_preview_map && page.source_map < 0) {
      ++warning_count;
      issues.push_back(
          {{"severity", "warning"},
           {"set", page.name},
           {"detail", "lock_preview_map is true but preview_map is unset"}});
    }
    for (const auto& [slot, sheet] : page.gfx_slot_overrides) {
      if (slot < 0 || slot > 7 || sheet < 0 || sheet > 0xFF) {
        ++error_count;
        issues.push_back(
            {{"severity", "error"},
             {"set", page.name},
             {"detail",
              absl::StrFormat("Invalid gfx_slot_override slot=%d sheet=0x%02X",
                              slot, sheet)}});
      }
    }
    if (page.in_use) {
      for (int y = 0; y < page.height; ++y) {
        for (int x = 0; x < page.width; ++x) {
          const int tid = page.tile_data[x][y];
          if (zelda3::TileBrush::IsTransparent(tid)) {
            continue;
          }
          if (tid < 0 || tid >= tile16_cap) {
            ++error_count;
            issues.push_back(
                {{"severity", "error"},
                 {"set", page.name},
                 {"detail",
                  absl::StrFormat(
                      "Cell (%d,%d) Tile16 0x%03X exceeds ROM tiles16 (%d)", x,
                      y, tid, tile16_cap)}});
          }
        }
      }
    }
    for (const auto& pat : page.patterns) {
      ++checked_patterns;
      if (pat.x + pat.width > page.width || pat.y + pat.height > page.height) {
        ++error_count;
        issues.push_back(
            {{"severity", "error"},
             {"set", page.name},
             {"pattern", pat.name},
             {"detail",
              absl::StrFormat("Pattern rect (%d,%d %dx%d) exceeds set %dx%d",
                              pat.x, pat.y, pat.width, pat.height, page.width,
                              page.height)}});
      }
    }
  }

  if (!set_filter.empty() && checked_sets == 0) {
    return absl::NotFoundError(
        absl::StrCat("Scratch set not found: ", set_filter));
  }

  formatter.AddField("file", path.string());
  formatter.AddField("valid", error_count == 0);
  formatter.AddField("set_count", checked_sets);
  formatter.AddField("pattern_count", checked_patterns);
  formatter.AddField("tile16_capacity", tile16_cap);
  formatter.AddField("error_count", error_count);
  formatter.AddField("warning_count", warning_count);
  formatter.AddRawJsonField("issues", issues.dump());

  if (parser.HasFlag("strict") && error_count > 0) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Scratch validation failed with %d error(s)", error_count));
  }
  return absl::OkStatus();
}

// ============================================================================
// overworld-scratch-render
// ============================================================================

resources::CommandHandler::Descriptor
OverworldScratchRenderCommandHandler::Describe() const {
  Descriptor d;
  d.display_name = "Overworld Scratch Render";
  d.summary = GetDescription();
  d.entries = {
      {"--file", "Path to scratch_sets.json or ScratchPad.dat", ""},
      {"--set", "Target scratch set name to render", ""},
      {"--pattern", "Optional named pattern inside --set to crop & render", ""},
      {"--map", "Optional hex map ID override (defaults to set's preview_map)",
       ""},
      {"--graphics-preview",
       "DMA graphics preview transfers: on, off, or manifest JSON path", ""},
      {"--scale", "Integer nearest-neighbor zoom factor (1..4, default: 3)",
       "3"},
      {"--out", "Output PNG file path", ""},
  };
  return d;
}

absl::Status OverworldScratchRenderCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ResolveScratchFilePath(parser, project_).status());
  RETURN_IF_ERROR(parser.RequireArgs({"set"}));
  if (!OutputPathArg(parser).has_value()) {
    return absl::InvalidArgumentError("Provide --out=<png_path>");
  }
  if (const auto map_str = parser.GetString("map");
      map_str.has_value() && !map_str->empty()) {
    int map_id = -1;
    if (!util::ParseHexString(*map_str, &map_id) || map_id < 0 ||
        map_id >= zelda3::kExpandedMapCount) {
      return absl::InvalidArgumentError(
          "--map must be a hex map ID in 0x00..0xBF");
    }
  }
  if (const auto sc = parser.GetString("scale");
      sc.has_value() && !sc->empty()) {
    int s = 0;
    if (!absl::SimpleAtoi(*sc, &s) || s < 1 || s > 4) {
      return absl::InvalidArgumentError("--scale must be an integer in 1..4");
    }
  }
  return absl::OkStatus();
}

absl::Status OverworldScratchRenderCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext ctx;
  if (rom != nullptr && !rom->filename().empty()) {
    ctx.source_rom_path = std::filesystem::path(rom->filename());
    ctx.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, ctx);
}

absl::Status OverworldScratchRenderCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (parser.HasLyraWriteAdmission()) {
    rom->EnableExperimentalPageTile16();
  }
  ASSIGN_OR_RETURN(const auto src_path,
                   ResolveScratchFilePath(parser, project_));
  ASSIGN_OR_RETURN(const auto out_path, resources::ResolveStableArtifactPath(
                                            *OutputPathArg(parser)));
  RETURN_IF_ERROR(resources::RejectArtifactRomAliases("--out", out_path,
                                                      invocation_context));

  zelda3::ScratchWorkspace ws;
  RETURN_IF_ERROR(ws.Load(src_path));

  const std::string set_name = *parser.GetString("set");
  const zelda3::ScratchPage* page = ws.FindPageByName(set_name);
  if (page == nullptr) {
    return absl::NotFoundError(
        absl::StrCat("Scratch set not found: ", set_name));
  }

  int x0 = 0;
  int y0 = 0;
  int w_tiles = page->width;
  int h_tiles = page->height;
  std::string pat_name;
  if (const auto pat_arg = parser.GetString("pattern");
      pat_arg.has_value() && !pat_arg->empty()) {
    const zelda3::ScratchPatternAnnotation* found = nullptr;
    for (const auto& p : page->patterns) {
      if (p.name == *pat_arg) {
        found = &p;
        break;
      }
    }
    if (found == nullptr) {
      return absl::NotFoundError(absl::StrFormat(
          "Pattern '%s' not found in scratch set '%s'", *pat_arg, set_name));
    }
    pat_name = found->name;
    x0 = found->x;
    y0 = found->y;
    w_tiles = found->width;
    h_tiles = found->height;
  }

  int scale = 3;
  if (const auto sc = parser.GetString("scale");
      sc.has_value() && !sc->empty()) {
    absl::SimpleAtoi(*sc, &scale);
  }

  int render_map_id = page->source_map >= 0 ? page->source_map : 0;
  if (const auto map_str = parser.GetString("map");
      map_str.has_value() && !map_str->empty()) {
    util::ParseHexString(*map_str, &render_map_id);
  }
  const int map_cap = MapCountForRom(rom);
  if (render_map_id < 0 || render_map_id >= map_cap) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "preview_map 0x%02X is outside this ROM's %d-map overworld",
        render_map_id, map_cap));
  }

  ScopedProjectRomAddresses scoped_overrides(project_);
  ASSIGN_OR_RETURN(auto graphics_preview,
                   ResolveOverworldRenderGraphicsPreview(
                       project_, parser.GetString("graphics-preview")));
  auto game_data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(
      app::service::LoadProjectRenderGameData(*rom, project_, *game_data));
  zelda3::Overworld ow(rom, game_data.get());
  RETURN_IF_ERROR(ow.Load(rom));
  if (!graphics_preview.preview.empty()) {
    ow.SetGraphicsPreview(graphics_preview.preview);
  }
  if (!graphics_preview.display_overrides.empty()) {
    RETURN_IF_ERROR(
        ow.SetGraphicsDisplayOverrides(graphics_preview.display_overrides));
  }
  if (render_map_id >= ow.materialized_map_count()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Map 0x%02X was not materialized by the overworld loader",
        render_map_id));
  }
  const int parent_map = ow.overworld_map(render_map_id)->parent();
  RETURN_IF_ERROR(ow.EnsureMapBuilt(parent_map));
  if (render_map_id != parent_map) {
    RETURN_IF_ERROR(ow.EnsureMapBuilt(render_map_id));
  }

  const zelda3::OverworldMap* base_map = ow.overworld_map(render_map_id);
  if (base_map == nullptr) {
    return absl::InternalError(
        absl::StrFormat("Failed to resolve map 0x%02X", render_map_id));
  }

  auto map_tile16_defs = ow.Tiles16ForMap(render_map_id);
  std::optional<zelda3::OverworldMap> override_map;
  const zelda3::OverworldMap* render_map = base_map;
  if (page->HasPreviewOverrides()) {
    override_map = *base_map;
    const auto props = override_map->area_render_properties();
    override_map->set_main_palette(props.main_palette);
    override_map->set_animated_gfx(props.animated_gfx);
    override_map->set_subscreen_overlay(props.subscreen_overlay);
    override_map->set_area_specific_bg_color(props.area_specific_bg_color);
    override_map->set_native_appearance_flags(props.appearance_flags);
    override_map->set_native_appearance_bg_palette(props.appearance_bg_palette);
    for (int s = 0; s < 8; ++s) {
      override_map->set_custom_tileset(s, props.custom_gfx_ids[s]);
    }
    override_map->ClearInheritedAreaProperties();
    if (page->palette_override.has_value()) {
      override_map->set_area_palette(
          static_cast<uint8_t>(*page->palette_override));
    }
    for (const auto& [slot, sheet] : page->gfx_slot_overrides) {
      if (slot >= 0 && slot < 8) {
        override_map->set_custom_tileset(slot, static_cast<uint8_t>(sheet));
      }
    }
    override_map->LoadAreaGraphics();
    for (const auto& [slot, sheet] : page->gfx_slot_overrides) {
      if (slot >= 0 && slot < 8) {
        *override_map->mutable_static_graphics(slot) =
            static_cast<uint8_t>(sheet);
      }
    }
    RETURN_IF_ERROR(override_map->LoadPalette());
    RETURN_IF_ERROR(override_map->BuildTileset());
    RETURN_IF_ERROR(override_map->BuildTiles16Gfx(
        map_tile16_defs, static_cast<int>(map_tile16_defs.size())));
    render_map = &(*override_map);
  }

  const auto& blockset = render_map->current_tile16_blockset();
  const auto& palette = render_map->current_palette();
  const int tile16_cap = static_cast<int>(map_tile16_defs.size());
  const int out_w = w_tiles * 16 * scale;
  const int out_h = h_tiles * 16 * scale;
  std::vector<uint8_t> rgba(static_cast<size_t>(out_w) * out_h * 4u, 0);

  for (int ty = 0; ty < h_tiles; ++ty) {
    for (int tx = 0; tx < w_tiles; ++tx) {
      const int tid = page->tile_data[x0 + tx][y0 + ty];
      const bool transparent =
          zelda3::TileBrush::IsTransparent(tid) || tid < 0 || tid >= tile16_cap;
      for (int py = 0; py < 16; ++py) {
        for (int px = 0; px < 16; ++px) {
          uint8_t r = 0, g = 0, b = 0, a = 255;
          if (transparent) {
            const bool light = (((px / 4) + (py / 4)) & 1) == 0;
            r = g = b = light ? 42 : 30;
          } else {
            const size_t offset = static_cast<size_t>(tid / 8) * 0x800 +
                                  static_cast<size_t>(tid % 8) * 0x10 +
                                  static_cast<size_t>(py) * 0x80 + px;
            if (offset < blockset.size()) {
              const uint8_t idx = blockset[offset];
              if (idx < palette.size()) {
                const auto rgb = palette[idx].rgb();
                r = static_cast<uint8_t>(rgb.x);
                g = static_cast<uint8_t>(rgb.y);
                b = static_cast<uint8_t>(rgb.z);
              }
            }
          }
          for (int ky = 0; ky < scale; ++ky) {
            const int dy = (ty * 16 + py) * scale + ky;
            for (int kx = 0; kx < scale; ++kx) {
              const int dx = (tx * 16 + px) * scale + kx;
              uint8_t* dst = &rgba[(static_cast<size_t>(dy) * out_w + dx) * 4u];
              dst[0] = r;
              dst[1] = g;
              dst[2] = b;
              dst[3] = a;
            }
          }
        }
      }
    }
  }

  ASSIGN_OR_RETURN(const auto png_bytes,
                   ::yaze::util::EncodeRgbaPng(out_w, out_h, rgba));
  if (!out_path.parent_path().empty()) {
    std::error_code ec;
    std::filesystem::create_directories(out_path.parent_path(), ec);
  }
  RETURN_IF_ERROR(::yaze::util::WriteBinaryFile(out_path.string(), png_bytes));

  formatter.AddField("file", src_path.string());
  formatter.AddField("set", set_name);
  if (!pat_name.empty()) {
    formatter.AddField("pattern", pat_name);
  }
  formatter.AddField("preview_map", absl::StrFormat("0x%02X", render_map_id));
  formatter.AddField("width_tiles", w_tiles);
  formatter.AddField("height_tiles", h_tiles);
  formatter.AddField("scale", scale);
  formatter.AddField("png_path", out_path.string());
  formatter.AddField("png_width", out_w);
  formatter.AddField("png_height", out_h);
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
