#include "cli/handlers/game/overworld_board_commands.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/service/headless_overlay_renderer.h"
#include "app/service/render_service.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace {

constexpr int kScreenPx = 512;  // one screen at render scale 1
constexpr int kTilePx = 16;     // one tile16
constexpr int kTilesPerScreen = kScreenPx / kTilePx;
constexpr int kMargin = 10;
constexpr int kTopMargin = 30;
constexpr int kGap = 10;
constexpr std::array<uint8_t, 3> kBoardBackground = {24, 24, 28};
constexpr std::array<uint8_t, 3> kTileChangeColor = {255, 48, 48};
constexpr std::array<uint8_t, 3> kPixelChangeColor = {255, 160, 0};
constexpr std::array<uint8_t, 3> kSeamColor = {255, 230, 0};

absl::StatusOr<std::vector<int>> ParseMapList(const std::string& text,
                                              const char* option) {
  std::vector<int> maps;
  for (absl::string_view part : absl::StrSplit(text, ',', absl::SkipEmpty())) {
    int value = 0;
    if (!util::ParseHexString(std::string(absl::StripAsciiWhitespace(part)),
                              &value)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s entry '%s' is not hex", option, part));
    }
    maps.push_back(value);
  }
  if (maps.empty())
    return absl::InvalidArgumentError(
        absl::StrFormat("%s needs at least one map", option));
  return maps;
}

struct CropBox {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

absl::StatusOr<CropBox> ParseCrop(const std::string& text) {
  std::vector<std::string> parts = absl::StrSplit(text, ',');
  CropBox box;
  if (parts.size() != 4 || !absl::SimpleAtoi(parts[0], &box.x) ||
      !absl::SimpleAtoi(parts[1], &box.y) ||
      !absl::SimpleAtoi(parts[2], &box.w) ||
      !absl::SimpleAtoi(parts[3], &box.h)) {
    return absl::InvalidArgumentError(
        "--crop must be x,y,w,h in canvas pixels");
  }
  if (box.x < 0 || box.y < 0 || box.w < 1 || box.h < 1)
    return absl::InvalidArgumentError("--crop needs x,y >= 0 and w,h >= 1");
  return box;
}

// One area placed on a canvas, in canvas pixels.
struct PlacedArea {
  int parent = 0;
  int cols = 1;
  int rows = 1;
  int px = 0;
  int py = 0;
};

// The tile16 drawn at one canvas tile, or parent -1 when no area covers it.
struct CanvasTile {
  int parent = -1;
  int area_x = 0;
  int area_y = 0;
  uint16_t tile16 = 0;
};

// A ROM opened once, shared by both sides when they read the same ROM.
struct BoardSource {
  Rom* rom = nullptr;
  const project::YazeProject* project = nullptr;
  std::unique_ptr<zelda3::Overworld> overworld;
  std::unique_ptr<zelda3::GameData> game_data;
  OverworldRenderGraphicsPreview graphics_preview;
  bool graphics_preview_applied = false;
  std::string gfx_source;  // project or rom
};

struct BoardSide {
  std::vector<PlacedArea> areas;
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
  std::vector<CanvasTile> tiles;  // row-major, width/16 per row
};

absl::StatusOr<const project::YazeProject*> ResolveBoardProject(
    const project::YazeProject* project,
    const std::optional<std::string>& source_root,
    std::optional<project::YazeProject>* owned_project) {
  if (!source_root.has_value() || source_root->empty()) {
    return project;
  }
  if (project == nullptr) {
    return absl::FailedPreconditionError(
        "--source-root requires --project-context");
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(*source_root, ec) || ec) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--source-root is not an existing directory: %s", *source_root));
  }
  const auto canonical = std::filesystem::canonical(*source_root, ec);
  if (ec) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot canonicalize --source-root '%s': %s",
                        *source_root, ec.message()));
  }
  owned_project->emplace(*project);
  (*owned_project)->code_folder = canonical.string();
  if (!(*owned_project)->graphics_sheets.source_spec.empty()) {
    const auto spec_path =
        canonical / (*owned_project)->graphics_sheets.source_spec;
    if (std::filesystem::is_regular_file(spec_path, ec) && !ec) {
      std::ifstream spec_file(spec_path, std::ios::binary);
      if (!spec_file) {
        return absl::PermissionDeniedError(absl::StrFormat(
            "Cannot read graphics source spec at --source-root: %s",
            spec_path.string()));
      }
      const std::string bytes{std::istreambuf_iterator<char>(spec_file), {}};
      (*owned_project)->graphics_sheets.source_spec_sha1 =
          core::GfxSheetSource::SpecSha1(bytes);
    }
  }
  return &(**owned_project);
}

absl::Status OpenSource(BoardSource& source, bool allow_project_fallback) {
  source.overworld = std::make_unique<zelda3::Overworld>(source.rom);
  RETURN_IF_ERROR(source.overworld->Load(source.rom));
  source.game_data = std::make_unique<zelda3::GameData>();
  if (source.project != nullptr) {
    auto status = LoadNativeSourceGameData(*source.rom, source.project,
                                           *source.game_data);
    if (status.ok()) {
      source.gfx_source = "project";
      return absl::OkStatus();
    }
    if (!allow_project_fallback) {
      return status;
    }
    source.game_data = std::make_unique<zelda3::GameData>();
    source.project = nullptr;
  }
  source.gfx_source = "rom";
  return LoadNativeSourceGameData(*source.rom, nullptr, *source.game_data);
}

// Dedupes the maps to their area parents and places them on a canvas that is
// the bounding box of the areas in world screen units.
absl::StatusOr<BoardSide> LayoutSide(const zelda3::Overworld& overworld,
                                     const std::vector<int>& maps,
                                     const char* option) {
  BoardSide side;
  std::set<int> parents;
  int world = -1;
  for (int map_id : maps) {
    if (map_id < 0 || map_id >= overworld.materialized_map_count()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s map 0x%02X is outside the loaded maps", option, map_id));
    }
    const auto* map = overworld.overworld_map(map_id);
    if (map == nullptr)
      return absl::InternalError("Overworld map missing after load");
    const int parent = map->parent();
    if (world >= 0 && parent / 64 != world) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s maps must all be in one world", option));
    }
    world = parent / 64;
    parents.insert(parent);
  }
  int min_c = 8, min_r = 8, max_c = 0, max_r = 0;
  for (int parent : parents) {
    const auto* parent_map = overworld.overworld_map(parent);
    if (parent_map == nullptr)
      return absl::InternalError("Overworld parent map missing after load");
    PlacedArea area;
    area.parent = parent;
    std::tie(area.cols, area.rows) = overworld::AreaScreenSpan(*parent_map);
    const int col = parent % 8;
    const int row = (parent % 64) / 8;
    min_c = std::min(min_c, col);
    min_r = std::min(min_r, row);
    max_c = std::max(max_c, col + area.cols);
    max_r = std::max(max_r, row + area.rows);
    area.px = col;  // screen units until the origin is known
    area.py = row;
    side.areas.push_back(area);
  }
  for (auto& area : side.areas) {
    area.px = (area.px - min_c) * kScreenPx;
    area.py = (area.py - min_r) * kScreenPx;
  }
  side.width = (max_c - min_c) * kScreenPx;
  side.height = (max_r - min_r) * kScreenPx;
  return side;
}

// Renders every area of a side onto its canvas and records the tile16 drawn
// at each canvas tile.
absl::Status DrawSide(BoardSource& source, BoardSide& side) {
  side.rgba.assign(static_cast<size_t>(side.width) * side.height * 4, 0);
  for (size_t i = 3; i < side.rgba.size(); i += 4)
    side.rgba[i] = 255;
  const int tiles_w = side.width / kTilePx;
  side.tiles.assign(static_cast<size_t>(tiles_w) * (side.height / kTilePx),
                    CanvasTile{});
  app::service::RenderService render_service(source.rom,
                                             source.game_data.get());
  for (const auto& area : side.areas) {
    app::service::OverworldRenderRequest req;
    req.screen_id = area.parent;
    req.graphics_preview = source.graphics_preview.preview;
    req.graphics_display_overrides = source.graphics_preview.display_overrides;
    ASSIGN_OR_RETURN(const auto render,
                     render_service.RenderOverworldArea(req));
    source.graphics_preview_applied =
        source.graphics_preview_applied || render.graphics_preview;
    ASSIGN_OR_RETURN(const auto image, util::DecodePng(render.png_data));
    if (image.indexed || image.width != area.cols * kScreenPx ||
        image.height != area.rows * kScreenPx) {
      return absl::InternalError(absl::StrFormat(
          "Render of area 0x%02X has an unexpected size/format", area.parent));
    }
    for (int y = 0; y < image.height; ++y) {
      std::memcpy(
          &side.rgba[(static_cast<size_t>(area.py + y) * side.width + area.px) *
                     4],
          &image.rgba[static_cast<size_t>(y) * image.width * 4],
          static_cast<size_t>(image.width) * 4);
    }
    for (int ay = 0; ay < area.rows * kTilesPerScreen; ++ay) {
      for (int ax = 0; ax < area.cols * kTilesPerScreen; ++ax) {
        ASSIGN_OR_RETURN(const auto loc,
                         overworld::ResolveAreaTileForMap(*source.overworld,
                                                          area.parent, ax, ay));
        ASSIGN_OR_RETURN(const uint16_t tile16,
                         overworld::ReadAreaTile(*source.overworld, loc));
        auto& cell =
            side.tiles[static_cast<size_t>(area.py / kTilePx + ay) * tiles_w +
                       area.px / kTilePx + ax];
        cell = CanvasTile{area.parent, ax, ay, tile16};
      }
    }
  }
  return absl::OkStatus();
}

bool TilePixelsDiffer(const BoardSide& a, const BoardSide& b, int tx, int ty) {
  for (int y = ty * kTilePx; y < (ty + 1) * kTilePx; ++y) {
    const size_t row = (static_cast<size_t>(y) * a.width + tx * kTilePx) * 4;
    if (std::memcmp(&a.rgba[row], &b.rgba[row], kTilePx * 4) != 0)
      return true;
  }
  return false;
}

void Fill(std::vector<uint8_t>& rgba, int width, int x0, int y0, int w, int h,
          const std::array<uint8_t, 3>& c) {
  for (int y = y0; y < y0 + h; ++y) {
    for (int x = x0; x < x0 + w; ++x) {
      uint8_t* p = &rgba[(static_cast<size_t>(y) * width + x) * 4];
      p[0] = c[0];
      p[1] = c[1];
      p[2] = c[2];
      p[3] = 255;
    }
  }
}

// Copies the crop of a side into the board at (bx, by) with crisp integer
// nearest-neighbor scaling.
void BlitCropScaled(const BoardSide& side, const CropBox& crop, int scale,
                    std::vector<uint8_t>& board, int board_w, int bx, int by) {
  if (scale <= 1) {
    for (int y = 0; y < crop.h; ++y) {
      std::memcpy(
          &board[(static_cast<size_t>(by + y) * board_w + bx) * 4],
          &side.rgba[(static_cast<size_t>(crop.y + y) * side.width + crop.x) *
                     4],
          static_cast<size_t>(crop.w) * 4);
    }
    return;
  }
  for (int y = 0; y < crop.h; ++y) {
    const uint8_t* src_row =
        &side.rgba[(static_cast<size_t>(crop.y + y) * side.width + crop.x) * 4];
    for (int sy = 0; sy < scale; ++sy) {
      uint8_t* dst_row =
          &board[(static_cast<size_t>(by + y * scale + sy) * board_w + bx) * 4];
      for (int x = 0; x < crop.w; ++x) {
        const uint8_t* sp = &src_row[static_cast<size_t>(x) * 4];
        for (int sx = 0; sx < scale; ++sx) {
          uint8_t* dp = &dst_row[static_cast<size_t>(x * scale + sx) * 4];
          dp[0] = sp[0];
          dp[1] = sp[1];
          dp[2] = sp[2];
          dp[3] = sp[3];
        }
      }
    }
  }
}

struct TileDiff {
  int tx = 0;
  int ty = 0;
  bool tile_changed = false;  // false: same tile16 id, pixels differ
};

}  // namespace

resources::CommandHandler::Descriptor OverworldBoardCommandHandler::Describe()
    const {
  Descriptor descriptor;
  descriptor.display_name = "Overworld Board";
  descriptor.summary =
      "Render overworld areas from two sources side by side in one PNG with "
      "a crop box and changed-tile outlines. The loaded ROM is the after "
      "panel. Read only; the change list feeds overworld-set-tiles.";
  descriptor.todo_reference = "todo#oracle-z3ed-behavior";
  descriptor.entries = {
      {"--maps", "Comma list of screens (hex) for the after panel", ""},
      {"--before", "Before ROM path; uses --maps unless --before-maps is set",
       ""},
      {"--before-maps",
       "Comma list of screens for the before panel; same canvas size as "
       "--maps",
       ""},
      {"--out", "Board PNG path", ""},
      {"--crop", "x,y,w,h in 1x canvas pixels (default: whole canvas)", ""},
      {"--scale", "Integer nearest-neighbor panel zoom (1..4, default 1)", "1"},
      {"--layout", "horizontal (default) or vertical", "horizontal"},
      {"--labels", "Panel labels, comma separated (default BEFORE,AFTER)", ""},
      {"--highlight", "outline (default), fill or none", "outline"},
      {"--seams",
       "Draw internal area seam lines: auto (off when highlight=none), on, "
       "or off",
       "auto"},
      {"--source-root", "Optional project source root override", ""},
      {"--graphics-preview",
       "After-side runtime graphics preview: on, off, or manifest JSON path",
       ""},
      {"--before-graphics-preview",
       "Optional before-side graphics preview override (defaults to "
       "--graphics-preview)",
       ""},
      {"--max-changes", "Tile16 changes listed in JSON (default 256)", "256"},
  };
  return descriptor;
}

absl::Status OverworldBoardCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto maps = parser.GetString("maps");
  if (!maps.has_value())
    return absl::InvalidArgumentError("--maps is required (e.g. 58,5A)");
  RETURN_IF_ERROR(ParseMapList(*maps, "--maps").status());
  const auto before = parser.GetString("before");
  const auto before_maps = parser.GetString("before-maps");
  if (!before.has_value() && !before_maps.has_value()) {
    return absl::InvalidArgumentError(
        "Pass --before=<rom>, --before-maps=<hex,...>, or both");
  }
  if (before.has_value() && before->empty())
    return absl::InvalidArgumentError("--before needs a ROM path");
  if (before_maps.has_value())
    RETURN_IF_ERROR(ParseMapList(*before_maps, "--before-maps").status());
  const auto out = parser.GetString("out");
  if (!out.has_value() || out->empty())
    return absl::InvalidArgumentError("--out=<board.png> is required");
  if (const auto crop = parser.GetString("crop"); crop.has_value())
    RETURN_IF_ERROR(ParseCrop(*crop).status());
  if (const auto sc = parser.GetString("scale"); sc.has_value()) {
    int scale = 0;
    if (!absl::SimpleAtoi(*sc, &scale) || scale < 1 || scale > 4)
      return absl::InvalidArgumentError("--scale must be an integer in 1..4");
  }
  if (const auto lay = parser.GetString("layout"); lay.has_value()) {
    const std::string lower = absl::AsciiStrToLower(*lay);
    if (lower != "horizontal" && lower != "vertical")
      return absl::InvalidArgumentError(
          "--layout must be horizontal or vertical");
  }
  if (const auto hl = parser.GetString("highlight");
      hl.has_value() && *hl != "outline" && *hl != "fill" && *hl != "none") {
    return absl::InvalidArgumentError(
        "--highlight must be outline, fill or none");
  }
  if (const auto seams = parser.GetString("seams"); seams.has_value()) {
    const std::string lower = absl::AsciiStrToLower(*seams);
    if (lower != "auto" && lower != "on" && lower != "off")
      return absl::InvalidArgumentError("--seams must be auto, on, or off");
  }
  if (const auto gp = parser.GetString("graphics-preview");
      gp.has_value() && gp->empty()) {
    return absl::InvalidArgumentError(
        "--graphics-preview must be on, off, or a manifest path");
  }
  if (const auto bgp = parser.GetString("before-graphics-preview");
      bgp.has_value() && bgp->empty()) {
    return absl::InvalidArgumentError(
        "--before-graphics-preview must be on, off, or a manifest path");
  }
  if (const auto mc = parser.GetString("max-changes"); mc.has_value()) {
    int value = 0;
    if (!absl::SimpleAtoi(*mc, &value) || value < 0)
      return absl::InvalidArgumentError("--max-changes must be an int >= 0");
  }
  return absl::OkStatus();
}

absl::Status OverworldBoardCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldBoardCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded())
    return absl::FailedPreconditionError("ROM not loaded");

  ASSIGN_OR_RETURN(const auto after_maps,
                   ParseMapList(*parser.GetString("maps"), "--maps"));
  std::vector<int> before_maps = after_maps;
  if (const auto bm = parser.GetString("before-maps"); bm.has_value()) {
    ASSIGN_OR_RETURN(before_maps, ParseMapList(*bm, "--before-maps"));
  }
  std::optional<CropBox> crop;
  if (const auto c = parser.GetString("crop"); c.has_value()) {
    ASSIGN_OR_RETURN(crop, ParseCrop(*c));
  }
  const std::string highlight =
      parser.GetString("highlight").value_or("outline");
  const std::string layout =
      absl::AsciiStrToLower(parser.GetString("layout").value_or("horizontal"));
  const std::string seams_mode =
      absl::AsciiStrToLower(parser.GetString("seams").value_or("auto"));
  const bool draw_seams =
      (seams_mode == "on") || (seams_mode == "auto" && highlight != "none");
  int scale = 1;
  if (const auto sc = parser.GetString("scale"); sc.has_value())
    absl::SimpleAtoi(*sc, &scale);
  int max_changes = 256;
  if (const auto mc = parser.GetString("max-changes"); mc.has_value())
    absl::SimpleAtoi(*mc, &max_changes);
  std::array<std::string, 2> labels = {"BEFORE", "AFTER"};
  if (const auto l = parser.GetString("labels"); l.has_value()) {
    std::vector<std::string> parts = absl::StrSplit(*l, ',');
    if (parts.size() != 2)
      return absl::InvalidArgumentError("--labels needs two names: A,B");
    labels = {absl::AsciiStrToUpper(parts[0]), absl::AsciiStrToUpper(parts[1])};
  }

  ASSIGN_OR_RETURN(const auto out_path, resources::ResolveStableArtifactPath(
                                            *parser.GetString("out")));
  RETURN_IF_ERROR(resources::RejectArtifactRomAliases("--out", out_path,
                                                      invocation_context));

  std::optional<project::YazeProject> owned_project;
  ASSIGN_OR_RETURN(
      const project::YazeProject* effective_project,
      ResolveBoardProject(project_, parser.GetString("source-root"),
                          &owned_project));

  const auto gp_flag = parser.GetString("graphics-preview");
  const auto before_gp_flag = parser.GetString("before-graphics-preview");
  ASSIGN_OR_RETURN(auto after_preview, ResolveOverworldRenderGraphicsPreview(
                                           effective_project, gp_flag));

  // Sources: the loaded ROM is always the after side. When a separate
  // --before ROM is passed alongside --project-context, bind the project's
  // graphics source when compatible and fall back cleanly to ROM graphics for
  // foreign baseline ROMs.
  BoardSource after_source;
  after_source.rom = rom;
  after_source.project = effective_project;
  after_source.graphics_preview = std::move(after_preview);
  RETURN_IF_ERROR(OpenSource(after_source, /*allow_project_fallback=*/false));
  Rom before_rom;
  BoardSource separate_before;
  BoardSource* before_source = &after_source;
  std::string before_label = "loaded rom";
  if (const auto before = parser.GetString("before"); before.has_value()) {
    ASSIGN_OR_RETURN(const bool out_aliases_before,
                     resources::PathsAlias(out_path, *before));
    if (out_aliases_before)
      return absl::InvalidArgumentError("--out must not overwrite --before");
    RETURN_IF_ERROR(before_rom.LoadFromFile(*before));
    if (rom->experimental_page_tile16())
      before_rom.EnableExperimentalPageTile16();
    separate_before.rom = &before_rom;
    separate_before.project = effective_project;
    const auto effective_before_gp =
        before_gp_flag.has_value() ? before_gp_flag : gp_flag;
    ASSIGN_OR_RETURN(separate_before.graphics_preview,
                     ResolveOverworldRenderGraphicsPreview(
                         effective_project, effective_before_gp));
    RETURN_IF_ERROR(
        OpenSource(separate_before, /*allow_project_fallback=*/true));
    before_source = &separate_before;
    before_label = *before;
  } else if (before_gp_flag.has_value()) {
    // Same ROM with different --before-graphics-preview override.
    separate_before.rom = rom;
    separate_before.project = effective_project;
    ASSIGN_OR_RETURN(separate_before.graphics_preview,
                     ResolveOverworldRenderGraphicsPreview(effective_project,
                                                           before_gp_flag));
    RETURN_IF_ERROR(
        OpenSource(separate_before, /*allow_project_fallback=*/false));
    before_source = &separate_before;
  }

  ASSIGN_OR_RETURN(BoardSide after,
                   LayoutSide(*after_source.overworld, after_maps, "--maps"));
  ASSIGN_OR_RETURN(
      BoardSide before_side,
      LayoutSide(*before_source->overworld, before_maps, "--before-maps"));
  if (after.width != before_side.width || after.height != before_side.height) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Before canvas %dx%d and after canvas %dx%d differ; pick maps that "
        "cover the same screen shape",
        before_side.width, before_side.height, after.width, after.height));
  }
  const CropBox box = crop.value_or(CropBox{0, 0, after.width, after.height});
  if (box.x + box.w > after.width || box.y + box.h > after.height) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--crop %d,%d,%d,%d falls outside the %dx%d canvas",
                        box.x, box.y, box.w, box.h, after.width, after.height));
  }
  RETURN_IF_ERROR(DrawSide(*before_source, before_side));
  RETURN_IF_ERROR(DrawSide(after_source, after));

  // Diff every tile16 that overlaps the crop.
  const int tiles_w = after.width / kTilePx;
  std::vector<TileDiff> diffs;
  int tile_changes = 0;
  int pixel_only = 0;
  for (int ty = box.y / kTilePx; ty <= (box.y + box.h - 1) / kTilePx; ++ty) {
    for (int tx = box.x / kTilePx; tx <= (box.x + box.w - 1) / kTilePx; ++tx) {
      const auto& a = after.tiles[static_cast<size_t>(ty) * tiles_w + tx];
      const auto& b = before_side.tiles[static_cast<size_t>(ty) * tiles_w + tx];
      const bool ids_differ =
          a.parent >= 0 && b.parent >= 0 && a.tile16 != b.tile16;
      if (ids_differ) {
        diffs.push_back({tx, ty, true});
        ++tile_changes;
      } else if (TilePixelsDiffer(after, before_side, tx, ty)) {
        diffs.push_back({tx, ty, false});
        ++pixel_only;
      }
    }
  }

  // Compose: background, two scaled cropped panels, optional seams/highlights,
  // and dark header labels strictly ABOVE the pixel art.
  const int panel_w = box.w * scale;
  const int panel_h = box.h * scale;
  const bool vertical = (layout == "vertical");
  const int board_w =
      vertical ? (kMargin * 2 + panel_w) : (kMargin * 2 + kGap + panel_w * 2);
  const int board_h = vertical ? (kTopMargin * 2 + panel_h * 2 + kMargin)
                               : (kTopMargin + panel_h + kMargin);
  std::vector<uint8_t> board(static_cast<size_t>(board_w) * board_h * 4);
  Fill(board, board_w, 0, 0, board_w, board_h, kBoardBackground);

  const std::array<int, 2> panel_x =
      vertical ? std::array<int, 2>{kMargin, kMargin}
               : std::array<int, 2>{kMargin, kMargin + panel_w + kGap};
  const std::array<int, 2> panel_y =
      vertical
          ? std::array<int, 2>{kTopMargin, kTopMargin + panel_h + kTopMargin}
          : std::array<int, 2>{kTopMargin, kTopMargin};
  const std::array<int, 2> label_y =
      vertical ? std::array<int, 2>{8, kTopMargin + panel_h + 8}
               : std::array<int, 2>{8, 8};

  BlitCropScaled(before_side, box, scale, board, board_w, panel_x[0],
                 panel_y[0]);
  BlitCropScaled(after, box, scale, board, board_w, panel_x[1], panel_y[1]);

  app::service::HeadlessOverlayRenderer draw(board, board_w, board_h);
  for (int p = 0; p < 2; ++p) {
    const BoardSide& side = p == 0 ? before_side : after;
    const float sx = static_cast<float>(scale);
    auto map_x = [&](int canvas_x) {
      return static_cast<float>(panel_x[p]) + (canvas_x - box.x) * sx;
    };
    auto map_y = [&](int canvas_y) {
      return static_cast<float>(panel_y[p]) + (canvas_y - box.y) * sx;
    };
    if (draw_seams) {
      for (const auto& area : side.areas) {
        const int edges_x[2] = {area.px, area.px + area.cols * kScreenPx};
        const int edges_y[2] = {area.py, area.py + area.rows * kScreenPx};
        const int y0 = std::max(box.y, area.py);
        const int y1 = std::min(box.y + box.h, edges_y[1]) - 1;
        const int x0 = std::max(box.x, area.px);
        const int x1 = std::min(box.x + box.w, edges_x[1]) - 1;
        for (int ex : edges_x) {
          if (ex > box.x && ex < box.x + box.w && y0 <= y1) {
            draw.DrawLine(map_x(ex), map_y(y0), map_x(ex), map_y(y1),
                          kSeamColor[0], kSeamColor[1], kSeamColor[2], 255);
          }
        }
        for (int ey : edges_y) {
          if (ey > box.y && ey < box.y + box.h && x0 <= x1) {
            draw.DrawLine(map_x(x0), map_y(ey), map_x(x1), map_y(ey),
                          kSeamColor[0], kSeamColor[1], kSeamColor[2], 255);
          }
        }
      }
    }
    if (highlight == "none")
      continue;
    for (const auto& d : diffs) {
      const auto& c = d.tile_changed ? kTileChangeColor : kPixelChangeColor;
      const int x0 = std::max(box.x, d.tx * kTilePx);
      const int y0 = std::max(box.y, d.ty * kTilePx);
      const int x1 = std::min(box.x + box.w, (d.tx + 1) * kTilePx);
      const int y1 = std::min(box.y + box.h, (d.ty + 1) * kTilePx);
      if (highlight == "fill") {
        draw.DrawFilledRect(map_x(x0), map_y(y0), (x1 - x0) * sx,
                            (y1 - y0) * sx, c[0], c[1], c[2], 96);
      } else {
        draw.DrawRect(map_x(x0), map_y(y0), (x1 - x0) * sx, (y1 - y0) * sx,
                      c[0], c[1], c[2], 255);
      }
    }
  }
  draw.DrawLabel(static_cast<float>(panel_x[0]), static_cast<float>(label_y[0]),
                 labels[0], 255, 255, 255);
  draw.DrawLabel(static_cast<float>(panel_x[1]), static_cast<float>(label_y[1]),
                 labels[1], 255, 255, 255);

  ASSIGN_OR_RETURN(const auto png,
                   util::EncodeRgbaPng(board_w, board_h, board));
  RETURN_IF_ERROR(util::WriteBinaryFile(out_path.string(), png));

  auto write_maps = [&](const char* key, const BoardSide& side) {
    formatter.BeginArray(key);
    for (const auto& area : side.areas)
      formatter.AddArrayItem(absl::StrFormat("0x%02X", area.parent));
    formatter.EndArray();
  };
  write_maps("after_parents", after);
  write_maps("before_parents", before_side);
  formatter.AddField("before_source", before_label);
  formatter.AddField("before_gfx", before_source->gfx_source);
  formatter.AddField("after_gfx", after_source.gfx_source);
  formatter.AddField("before_graphics_preview",
                     before_source->graphics_preview.mode);
  formatter.AddField("before_graphics_preview_applied",
                     before_source->graphics_preview_applied);
  formatter.AddField("after_graphics_preview",
                     after_source.graphics_preview.mode);
  formatter.AddField("after_graphics_preview_applied",
                     after_source.graphics_preview_applied);
  formatter.AddField("canvas_width", after.width);
  formatter.AddField("canvas_height", after.height);
  formatter.AddField("scale", scale);
  formatter.AddField("layout", layout);
  formatter.AddField("seams_drawn", draw_seams);
  formatter.BeginObject("crop");
  formatter.AddField("x", box.x);
  formatter.AddField("y", box.y);
  formatter.AddField("w", box.w);
  formatter.AddField("h", box.h);
  formatter.EndObject();
  formatter.AddField("board_width", board_w);
  formatter.AddField("board_height", board_h);
  formatter.AddField("highlight", highlight);
  formatter.AddField("changed_tile_count", tile_changes);
  formatter.AddField("pixel_only_tile_count", pixel_only);
  formatter.AddField("changes_truncated", tile_changes > max_changes);
  // Same shape as overworld-set-tiles --changes, addressed to the before
  // maps: applying it to the before source turns those tiles into the after
  // tiles (with --before-maps, that copies the after tiles into those maps).
  formatter.BeginArray("changes");
  int listed = 0;
  for (const auto& d : diffs) {
    if (!d.tile_changed || listed >= max_changes)
      continue;
    const auto& a = after.tiles[static_cast<size_t>(d.ty) * tiles_w + d.tx];
    const auto& b =
        before_side.tiles[static_cast<size_t>(d.ty) * tiles_w + d.tx];
    formatter.BeginObject();
    formatter.AddField("map", absl::StrFormat("0x%02X", b.parent));
    formatter.AddField("x", b.area_x);
    formatter.AddField("y", b.area_y);
    formatter.AddField("before", absl::StrFormat("0x%04X", b.tile16));
    formatter.AddField("after", absl::StrFormat("0x%04X", a.tile16));
    formatter.EndObject();
    ++listed;
  }
  formatter.EndArray();
  formatter.AddField("png", "written");
  formatter.AddField("png_path", out_path.string());
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
