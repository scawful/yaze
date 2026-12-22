#include "cli/handlers/rom/private_rom_preview.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/service/headless_overlay_renderer.h"
#include "app/service/project_render_data.h"
#include "app/service/render_service.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "core/features.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "core/source_artifact_publisher.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"

namespace yaze::cli::handlers {
namespace {

namespace layers = app::service::OverworldOverlay;

// The overworld loaders read process-wide settings. Borrow the project's and
// put the caller's back, so an open editor session is unaffected.
class ScopedProjectSettings {
 public:
  ScopedProjectSettings(const core::RomAddressOverrides& addresses,
                        const core::FeatureFlags::Flags& flags)
      : addresses_(core::RomSettings::Get().address_overrides()),
        flags_(core::FeatureFlags::get()) {
    core::RomSettings::Get().SetAddressOverrides(addresses);
    core::FeatureFlags::get() = flags;
  }
  ~ScopedProjectSettings() {
    core::RomSettings::Get().SetAddressOverrides(addresses_);
    core::FeatureFlags::get() = flags_;
  }
  ScopedProjectSettings(const ScopedProjectSettings&) = delete;
  ScopedProjectSettings& operator=(const ScopedProjectSettings&) = delete;

 private:
  core::RomAddressOverrides addresses_;
  core::FeatureFlags::Flags flags_;
};

// Markers hide artwork, so draw only the kinds that changed.
uint32_t ChangedLayers(const PrivateRomChangedArea& area) {
  uint32_t flags = layers::kNone;
  for (const auto& map : area.maps) {
    if (map.diff.HasSpriteChanges())
      flags |= layers::kSprites;
    if (map.diff.entrances.HasChanges())
      flags |= layers::kEntrances | layers::kHoles;
    if (map.diff.exits.HasChanges())
      flags |= layers::kExits;
    if (map.diff.items.HasChanges())
      flags |= layers::kItems;
  }
  return flags;
}

std::string FileProblem(const char* role, const std::string& path,
                        const std::string& recorded, bool& missing) {
  std::error_code ec;
  if (path.empty() || !std::filesystem::is_regular_file(path, ec)) {
    missing = true;
    return absl::StrFormat("%s ROM is missing: %s", role,
                           path.empty() ? "(no path recorded)" : path);
  }
  const auto actual = core::ComputeSourceArtifactFileSha256(path);
  if (!actual.ok())
    return absl::StrFormat("%s ROM cannot be read: %s", role, path);
  if (*actual != recorded) {
    return absl::StrFormat(
        "%s ROM changed since it was offered: %s (recorded SHA-256 %s, now %s)",
        role, path, recorded, *actual);
  }
  return {};
}
}  // namespace

std::vector<std::string> PrivateRomChangedMap::Categories() const {
  auto categories = diff.ChangedCategories();
  if (redrawn_cells)
    categories.push_back("tile16_art");
  return categories;
}

std::vector<std::string> PrivateRomChangedMap::Sentences() const {
  auto sentences = MapDiffSentences(diff);
  if (redrawn_cells) {
    sentences.push_back(absl::StrFormat(
        "Tile16 artwork differs in %d cell%s that keep%s the same Tile16 ID",
        redrawn_cells, redrawn_cells == 1 ? "" : "s",
        redrawn_cells == 1 ? "s" : ""));
  }
  return sentences;
}

std::string PrivateRomChangedMap::Summary() const {
  // Screens that were added, removed or moved to another area say so in words.
  MapDiffResult placement;
  placement.map_id = diff.map_id;
  placement.before_present = diff.before_present;
  placement.after_present = diff.after_present;
  placement.parent_before = diff.parent_before;
  placement.parent_after = diff.parent_after;
  auto parts = MapDiffSentences(placement);
  if (diff.before_present != diff.after_present)
    return absl::StrJoin(parts, ", ");

  const auto count = [&parts](size_t n, const char* one, const char* many) {
    if (n)
      parts.push_back(absl::StrFormat("%d %s", n, n == 1 ? one : many));
  };
  const auto entities = [](const MapDiffEntityResult& result) {
    return result.added.size() + result.removed.size() + result.moved.size() +
           result.changed.size();
  };
  size_t sprites = 0;
  for (const auto& state : diff.sprites)
    sprites += entities(state);
  count(diff.tiles.size(), "Tile16 cell", "Tile16 cells");
  count(redrawn_cells, "cell with redrawn Tile16 artwork",
        "cells with redrawn Tile16 artwork");
  count(sprites, "sprite change", "sprite changes");
  count(entities(diff.entrances), "entrance change", "entrance changes");
  count(entities(diff.exits), "exit change", "exit changes");
  count(entities(diff.items), "item change", "item changes");
  return absl::StrJoin(parts, ", ");
}

std::string PrivateRomChangedArea::Label() const {
  return absl::StrCat(
      maps.size() == 1 ? "Map " : "Maps ",
      absl::StrJoin(maps, ", ",
                    [](std::string* out, const PrivateRomChangedMap& map) {
                      absl::StrAppendFormat(out, "%02X", map.diff.map_id);
                    }));
}

struct PrivateRomPreview::State {
  Rom before, after;
  zelda3::GameData before_data, after_data;
  core::RomAddressOverrides addresses;
  core::FeatureFlags::Flags flags;
  zelda3::OverworldGraphicsPreview graphics_preview;
  zelda3::OverworldGraphicsDisplayOverrides display_overrides;
  bool bytes_differ = false;
  int compared_maps = 0;
  std::vector<PrivateRomChangedArea> areas;
  std::vector<std::string> not_compared;
};

PrivateRomPreview::PrivateRomPreview(std::unique_ptr<State> state)
    : state_(std::move(state)) {}
PrivateRomPreview::~PrivateRomPreview() = default;

const std::vector<PrivateRomChangedArea>& PrivateRomPreview::areas() const {
  return state_->areas;
}
bool PrivateRomPreview::bytes_differ() const {
  return state_->bytes_differ;
}
int PrivateRomPreview::compared_maps() const {
  return state_->compared_maps;
}
const std::vector<std::string>& PrivateRomPreview::not_compared() const {
  return state_->not_compared;
}

std::string PrivateRomPreview::EmptyReason() const {
  if (!state_->areas.empty())
    return {};
  if (!state_->bytes_differ)
    return "The private ROM matches the baseline.";
  return "The ROMs differ, but no overworld map does. The change is outside "
         "what this comparison reads: rooms, code, text, palettes and "
         "graphics sheets are not checked.";
}

absl::StatusOr<std::unique_ptr<PrivateRomPreview>> PrivateRomPreview::Create(
    const std::vector<uint8_t>& baseline, const std::vector<uint8_t>& candidate,
    const project::YazeProject* project) {
  auto state = std::make_unique<State>();
  state->addresses = project ? project->rom_address_overrides
                             : core::RomSettings::Get().address_overrides();
  state->flags = project ? project->feature_flags : core::FeatureFlags::get();
  state->bytes_differ = baseline != candidate;
  RETURN_IF_ERROR(state->before.LoadFromData(baseline));
  RETURN_IF_ERROR(state->after.LoadFromData(candidate));

  const ScopedProjectSettings settings(state->addresses, state->flags);
  for (Rom* rom : {&state->before, &state->after}) {
    // These are copies in memory, never saved. The saved project's opt-in covers
    // them, as it does for live proposals: a private ROM has its own path and
    // hash, so the check that ties the opt-in to the project's own ROM file
    // would refuse every one.
    if ((project && project->experimental_page_tile16) ||
        rom::EnvRequestsExperimentalPageTile16()) {
      rom->EnableExperimentalPageTile16();
    }
  }

  ASSIGN_OR_RETURN(auto comparison,
                   CompareOverworlds(&state->before, &state->after));
  state->compared_maps = static_cast<int>(comparison.maps.size());
  std::map<int, PrivateRomChangedArea> areas;
  for (auto& diff : comparison.maps) {
    if (!diff.tile_note.empty()) {
      state->not_compared.push_back(
          absl::StrFormat("Map %02X: %s", diff.map_id, diff.tile_note));
    }
    const auto redrawn = comparison.redrawn_cells.find(diff.map_id);
    const int cells =
        redrawn == comparison.redrawn_cells.end() ? 0 : redrawn->second;
    if (!diff.HasChanges() && !cells)
      continue;
    const int parent =
        diff.after_present ? diff.parent_after : diff.parent_before;
    auto& area = areas[parent];
    area.parent = parent;
    area.maps.push_back({std::move(diff), cells});
  }
  for (auto& [parent, area] : areas)
    state->areas.push_back(std::move(area));

  if (!state->areas.empty()) {
    // The expected hash names the project's own ROM, so no private copy can
    // match it. The caller has already checked both files against the SHA-256
    // recorded with the offer. The ROM role and graphics layout checks stay.
    std::optional<project::YazeProject> render_project;
    if (project) {
      render_project = *project;
      render_project->rom_metadata.expected_hash.clear();
    }
    const auto* sources = render_project ? &*render_project : nullptr;
    RETURN_IF_ERROR(app::service::LoadProjectRenderGameData(
        state->before, sources, state->before_data));
    RETURN_IF_ERROR(app::service::LoadProjectRenderGameData(
        state->after, sources, state->after_data));
    if (project && (core::GfxSheetSource::Selected(*project) ||
                    !project->overworld_graphics_preview.empty())) {
      state->not_compared.push_back(
          "Both pictures use the project's source graphics. A private ROM's "
          "own changes to those graphics are not shown.");
    }
    ASSIGN_OR_RETURN(auto graphics, ResolveOverworldRenderGraphicsPreview(
                                        project, std::nullopt));
    state->graphics_preview = std::move(graphics.preview);
    state->display_overrides = std::move(graphics.display_overrides);
  }
  return std::unique_ptr<PrivateRomPreview>(
      new PrivateRomPreview(std::move(state)));
}

absl::StatusOr<PrivateRomAreaPicture> PrivateRomPreview::Render(
    const PrivateRomChangedArea& area) {
  if (area.maps.empty())
    return absl::InvalidArgumentError("This area has no changed map");
  const ScopedProjectSettings settings(state_->addresses, state_->flags);
  app::service::OverworldRenderRequest request;
  request.overlay_flags = ChangedLayers(area);
  request.graphics_preview = state_->graphics_preview;
  request.graphics_display_overrides = state_->display_overrides;

  PrivateRomAreaPicture picture;
  const auto render = [&](const char* side, bool present, Rom& rom,
                          zelda3::GameData& data, std::vector<uint8_t>& png,
                          std::string& note) -> absl::Status {
    if (!present) {
      note = absl::StrFormat("This screen is not in the %s ROM", side);
      return absl::OkStatus();
    }
    // A screen can move to another area. Draw the area it had in this ROM.
    ASSIGN_OR_RETURN(
        auto result,
        app::service::RenderService(&rom, &data).RenderOverworldArea(request));
    png = std::move(result.png_data);
    for (const auto& warning : result.warnings)
      picture.warnings.push_back(absl::StrCat(side, ": ", warning));
    return absl::OkStatus();
  };
  const auto& first = area.maps.front().diff;
  request.screen_id = first.before_present ? first.map_id : area.parent;
  RETURN_IF_ERROR(render("baseline", first.before_present, state_->before,
                         state_->before_data, picture.before_png,
                         picture.before_note));
  request.screen_id = first.after_present ? first.map_id : area.parent;
  RETURN_IF_ERROR(render("private", first.after_present, state_->after,
                         state_->after_data, picture.after_png,
                         picture.after_note));
  return picture;
}

absl::StatusOr<std::vector<uint8_t>> ComposeBeforeAfterPng(
    const PrivateRomChangedArea& area, const PrivateRomAreaPicture& picture) {
  util::PngImage sides[2];
  const std::vector<uint8_t>* bytes[2] = {&picture.before_png,
                                          &picture.after_png};
  for (int i = 0; i < 2; ++i) {
    if (bytes[i]->empty())
      continue;
    ASSIGN_OR_RETURN(sides[i], util::DecodePng(*bytes[i]));
    if (sides[i].indexed)
      return absl::InternalError("Expected a full-color overworld render");
  }
  constexpr int kGap = 8;
  constexpr int kHeader = 24;
  constexpr int kEmptySide = 512;
  int panel_width = std::max(sides[0].width, sides[1].width);
  int panel_height = std::max(sides[0].height, sides[1].height);
  if (!panel_width)
    panel_width = panel_height = kEmptySide;
  const int width = panel_width * 2 + kGap;
  const int height = panel_height + kHeader;
  std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4, 0);
  for (size_t i = 0; i < rgba.size(); i += 4) {
    rgba[i] = rgba[i + 1] = rgba[i + 2] = 24;
    rgba[i + 3] = 255;
  }
  for (int i = 0; i < 2; ++i) {
    const int left = i * (panel_width + kGap);
    for (int y = 0; y < sides[i].height; ++y) {
      std::memcpy(
          rgba.data() + (static_cast<size_t>(y + kHeader) * width + left) * 4,
          sides[i].rgba.data() + static_cast<size_t>(y) * sides[i].width * 4,
          static_cast<size_t>(sides[i].width) * 4);
    }
  }
  app::service::HeadlessOverlayRenderer draw(rgba, width, height);
  const std::string label = area.Label();
  draw.DrawLabel(6, 7, absl::StrCat("BEFORE  ", label), 255, 255, 255);
  draw.DrawLabel(static_cast<float>(panel_width + kGap + 6), 7,
                 absl::StrCat("AFTER  ", label), 255, 255, 255);
  if (!picture.before_note.empty())
    draw.DrawLabel(6, kHeader + 12, picture.before_note, 255, 220, 220);
  if (!picture.after_note.empty()) {
    draw.DrawLabel(static_cast<float>(panel_width + kGap + 6), kHeader + 12,
                   picture.after_note, 255, 220, 220);
  }
  return util::EncodeRgbaPng(width, height, rgba);
}

absl::Status CheckPrivateRomFiles(const core::ProposalQueueEntry& entry) {
  bool missing = false;
  std::vector<std::string> problems;
  for (auto problem : {FileProblem("Baseline", entry.baseline_rom_path,
                                   entry.baseline_sha256, missing),
                       FileProblem("Private", entry.candidate_rom_path,
                                   entry.candidate_sha256, missing)}) {
    if (!problem.empty())
      problems.push_back(std::move(problem));
  }
  if (problems.empty())
    return absl::OkStatus();
  const auto message = absl::StrJoin(problems, "; ");
  return missing ? absl::NotFoundError(message)
                 : absl::FailedPreconditionError(message);
}

}  // namespace yaze::cli::handlers
