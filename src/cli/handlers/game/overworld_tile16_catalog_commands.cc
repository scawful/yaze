#include "cli/handlers/game/overworld_tile16_catalog_commands.h"
#include "cli/service/resources/render_artifact.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "app/service/headless_overlay_renderer.h"
#include "app/service/project_render_data.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/util/hex_util.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/graphics/resolved_graphics_context.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::cli::handlers {
namespace {

constexpr std::array<const char*, 4> kCornerNames = {"TL", "TR", "BL", "BR"};
constexpr std::array<uint8_t, 3> kSheetBg = {20, 22, 28};
constexpr std::array<uint8_t, 3> kCardBg = {32, 35, 44};
constexpr std::array<uint8_t, 3> kCardBorder = {54, 60, 74};
constexpr std::array<uint8_t, 3> kCardHeaderBg = {24, 26, 34};

std::array<uint8_t, 3> TerrainBarColor(TileTerrainClass cls) {
  switch (cls) {
    case TileTerrainClass::kWalkable:
      return {72, 199, 116};
    case TileTerrainClass::kShallowWater:
      return {56, 208, 232};
    case TileTerrainClass::kDeepWater:
      return {52, 116, 235};
    case TileTerrainClass::kLedge:
      return {245, 206, 66};
    case TileTerrainClass::kPit:
      return {176, 72, 224};
    case TileTerrainClass::kInteractive:
      return {180, 214, 72};
    case TileTerrainClass::kSolid:
      return {228, 92, 54};
  }
  return {140, 140, 140};
}

void FillRectRgba(std::vector<uint8_t>& rgba, int width, int height, int x0,
                  int y0, int w, int h, const std::array<uint8_t, 3>& color) {
  const int rx0 = std::max(0, x0);
  const int ry0 = std::max(0, y0);
  const int rx1 = std::min(width, x0 + w);
  const int ry1 = std::min(height, y0 + h);
  for (int y = ry0; y < ry1; ++y) {
    for (int x = rx0; x < rx1; ++x) {
      uint8_t* p = &rgba[(static_cast<size_t>(y) * width + x) * 4];
      p[0] = color[0];
      p[1] = color[1];
      p[2] = color[2];
      p[3] = 255;
    }
  }
}

void BlitScaledTile16(const std::vector<uint8_t>& tile_rgba, int scale,
                      std::vector<uint8_t>& dst, int dst_w, int dst_h, int dx0,
                      int dy0) {
  if (tile_rgba.size() < 16u * 16u * 4u) {
    return;
  }
  for (int sy = 0; sy < 16; ++sy) {
    for (int sx = 0; sx < 16; ++sx) {
      const uint8_t* sp = &tile_rgba[(static_cast<size_t>(sy) * 16 + sx) * 4];
      for (int ky = 0; ky < scale; ++ky) {
        const int dy = dy0 + sy * scale + ky;
        if (dy < 0 || dy >= dst_h)
          continue;
        for (int kx = 0; kx < scale; ++kx) {
          const int dx = dx0 + sx * scale + kx;
          if (dx < 0 || dx >= dst_w)
            continue;
          uint8_t* dp = &dst[(static_cast<size_t>(dy) * dst_w + dx) * 4];
          dp[0] = sp[0];
          dp[1] = sp[1];
          dp[2] = sp[2];
          dp[3] = 255;
        }
      }
    }
  }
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

absl::StatusOr<std::vector<uint16_t>> ParseTileList(const std::string& raw) {
  std::vector<uint16_t> out;
  for (absl::string_view part : absl::StrSplit(raw, ',', absl::SkipEmpty())) {
    const std::string trimmed(absl::StripAsciiWhitespace(part));
    int val = -1;
    if (!util::ParseHexString(trimmed, &val) || val < 0 || val > 0x0FFF) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--tiles entry '%s' must be hex in 0x000..0xFFF", trimmed));
    }
    out.push_back(static_cast<uint16_t>(val));
  }
  if (out.empty()) {
    return absl::InvalidArgumentError("--tiles needs at least one hex Tile16");
  }
  return out;
}

absl::StatusOr<bool> ParseOnOff(const std::string& raw, const char* flag) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower == "on" || lower == "true" || lower == "1") {
    return true;
  }
  if (lower == "off" || lower == "false" || lower == "0") {
    return false;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("%s must be on or off (got '%s')", flag, raw));
}

absl::StatusOr<const project::YazeProject*> ResolveProjectForSourceRoot(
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

class ScopedAddressOverrides {
 public:
  explicit ScopedAddressOverrides(const project::YazeProject* project)
      : saved_(core::RomSettings::Get().address_overrides()) {
    if (project != nullptr) {
      core::RomSettings::Get().SetAddressOverrides(
          project->rom_address_overrides);
    }
  }
  ~ScopedAddressOverrides() {
    core::RomSettings::Get().SetAddressOverrides(saved_);
  }

 private:
  core::RomAddressOverrides saved_;
};

nlohmann::json EntryToJson(const Tile16CatalogEntry& e, bool has_png) {
  nlohmann::json quads = nlohmann::json::array();
  for (const auto& q : e.quadrants) {
    nlohmann::json qj = {
        {"quadrant", q.quadrant},
        {"corner", q.corner},
        {"tile8", absl::StrFormat("0x%03X", q.tile8_id)},
        {"slot", q.slot},
        {"source", q.source_kind},
        {"palette", q.palette},
        {"flip_x", q.flip_x},
        {"flip_y", q.flip_y},
        {"priority", q.priority},
        {"tile_type", absl::StrFormat("0x%02X", q.tile_type)},
        {"terrain_class", TileTerrainClassName(q.terrain_class)},
        {"graphics_valid", q.graphics_valid},
    };
    if (q.sheet_id >= 0) {
      qj["sheet"] = absl::StrFormat("0x%02X", q.sheet_id);
    } else {
      qj["sheet"] = nullptr;
    }
    quads.push_back(std::move(qj));
  }

  nlohmann::json j = {
      {"tile16", absl::StrFormat("0x%03X", e.tile_id)},
      {"page_override", e.page_override},
      {"display_override", e.display_override},
      {"usage_map", e.usage_map},
      {"usage_area", e.usage_area},
      {"usage_world", e.usage_world},
      {"usage_global", e.usage_global},
      {"primary_terrain", e.primary_terrain},
      {"uniform_terrain", e.uniform_terrain},
      {"terrain_tags", e.terrain_tags},
      {"slots", e.slots},
      {"palettes", e.palettes},
      {"graphics_safe", e.graphics_safe},
      {"palette_safe", e.palette_safe},
      {"tile_type_anomaly", e.tile_type_anomaly},
      {"hazard_portal_64", e.hazard_portal_64},
      {"hazard_minish_65", e.hazard_minish_65},
      {"quadrants", std::move(quads)},
  };
  if (e.tile_type_anomaly && !e.anomaly_detail.empty()) {
    j["anomaly_detail"] = e.anomaly_detail;
  }
  if (has_png && e.cell_col >= 0) {
    j["cell"] = {
        {"col", e.cell_col},
        {"row", e.cell_row},
        {"x", e.cell_x},
        {"y", e.cell_y},
    };
  }
  return j;
}

}  // namespace

std::string ComputePrimaryTerrain(
    const std::array<TileTerrainClass, 4>& classes, bool* uniform_out,
    std::vector<std::string>* tags_out) {
  std::array<int, 7> counts{};
  std::vector<std::string> tags;
  for (TileTerrainClass cls : classes) {
    const int idx = static_cast<int>(cls);
    if (counts[idx] == 0) {
      tags.push_back(TileTerrainClassName(cls));
    }
    ++counts[idx];
  }
  const bool uniform = tags.size() == 1;
  if (uniform_out != nullptr) {
    *uniform_out = uniform;
  }
  if (tags_out != nullptr) {
    *tags_out = std::move(tags);
  }
  if (uniform) {
    return TileTerrainClassName(classes[0]);
  }
  return "mixed";
}

absl::StatusOr<Tile16ContactSheetResult> RenderTile16ContactSheet(
    std::vector<Tile16CatalogEntry>* entries,
    const Tile16ContactSheetOptions& options) {
  if (entries == nullptr) {
    return absl::InvalidArgumentError("entries cannot be null");
  }
  const int scale = std::clamp(options.scale, 1, 4);
  const int tile_px = 16 * scale;
  const int cols = std::max(
      1, std::min(options.columns,
                  static_cast<int>(std::max<size_t>(entries->size(), 1))));
  const int count = static_cast<int>(entries->size());
  const int rows = std::max(1, (count + cols - 1) / cols);

  constexpr int kOuterPad = 10;
  constexpr int kTitleBarH = 26;
  constexpr int kCellPadX = 4;
  constexpr int kCellPadBot = 4;
  constexpr int kCellGap = 6;
  const int header_h = options.collision_bar ? 22 : 17;
  const int cell_w = std::max(tile_px + kCellPadX * 2, 36);
  const int cell_h = header_h + tile_px + kCellPadBot;

  // HeadlessOverlayRenderer draws 8px per glyph and 2px of padding.
  // Keep single-card exports readable at the smallest scale, too.
  const int grid_w =
      kOuterPad * 2 + cols * cell_w + std::max(0, cols - 1) * kCellGap;
  const int title_w = static_cast<int>(options.title.size()) * 8 + 2;
  const int sheet_w = std::max(grid_w, title_w + kOuterPad * 2);
  const int sheet_h = kTitleBarH + kOuterPad + rows * cell_h +
                      std::max(0, rows - 1) * kCellGap + kOuterPad;

  std::vector<uint8_t> rgba(static_cast<size_t>(sheet_w) * sheet_h * 4, 255);
  FillRectRgba(rgba, sheet_w, sheet_h, 0, 0, sheet_w, sheet_h, kSheetBg);

  app::service::HeadlessOverlayRenderer draw(rgba, sheet_w, sheet_h, 1.0f);
  if (!options.title.empty()) {
    draw.DrawLabel(static_cast<float>(kOuterPad), 6.0f, options.title, 235, 240,
                   248);
  }

  for (int i = 0; i < count; ++i) {
    auto& entry = (*entries)[static_cast<size_t>(i)];
    const int col = i % cols;
    const int row = i / cols;
    const int cx =
        (sheet_w - grid_w) / 2 + kOuterPad + col * (cell_w + kCellGap);
    const int cy = kTitleBarH + kOuterPad + row * (cell_h + kCellGap);

    // Card frame and dark header strip strictly above tile pixels.
    FillRectRgba(rgba, sheet_w, sheet_h, cx, cy, cell_w, cell_h, kCardBg);
    FillRectRgba(rgba, sheet_w, sheet_h, cx + 1, cy + 1, cell_w - 2,
                 header_h - 1, kCardHeaderBg);
    draw.DrawRect(static_cast<float>(cx), static_cast<float>(cy),
                  static_cast<float>(cell_w), static_cast<float>(cell_h),
                  kCardBorder[0], kCardBorder[1], kCardBorder[2], 255);

    const std::string label = absl::StrFormat("%03X", entry.tile_id);
    uint8_t lr = 235, lg = 240, lb = 248;
    if (!entry.graphics_safe || !entry.palette_safe) {
      lr = 248;
      lg = 112;
      lb = 112;
    } else if (entry.tile_type_anomaly) {
      lr = 248;
      lg = 204;
      lb = 96;
    } else if (entry.page_override) {
      lr = 132;
      lg = 224;
      lb = 255;
    }
    const int label_w = static_cast<int>(label.size()) * 8 + 2;
    const int lx = cx + std::max(1, (cell_w - label_w) / 2);
    draw.DrawLabel(static_cast<float>(lx), static_cast<float>(cy + 1), label,
                   lr, lg, lb);

    if (options.collision_bar) {
      // 4-quadrant 3px color bar inside the header strip strictly ABOVE art.
      const int bar_x = cx + (cell_w - tile_px) / 2;
      const int bar_y = cy + header_h - 4;
      const int seg_w = std::max(1, tile_px / 4);
      for (int q = 0; q < 4; ++q) {
        const auto c = TerrainBarColor(entry.quadrants[q].terrain_class);
        const int sx = bar_x + q * seg_w;
        const int sw = (q == 3) ? (bar_x + tile_px - sx) : seg_w;
        FillRectRgba(rgba, sheet_w, sheet_h, sx, bar_y, sw, 3, c);
      }
    }

    const int tx = cx + (cell_w - tile_px) / 2;
    const int ty = cy + header_h;
    if (entry.rgba_16x16.empty() && !entry.graphics_safe) {
      const std::string marker = tile_px >= 50 ? "NO ROW" : "X";
      const int label_width = static_cast<int>(marker.size()) * 8 + 2;
      draw.DrawLabel(static_cast<float>(tx + (tile_px - label_width) / 2),
                     static_cast<float>(ty + (tile_px - 14) / 2), marker, lr,
                     lg, lb);
    } else {
      BlitScaledTile16(entry.rgba_16x16, scale, rgba, sheet_w, sheet_h, tx, ty);
    }

    entry.cell_col = col;
    entry.cell_row = row;
    entry.cell_x = tx;
    entry.cell_y = ty;
  }

  ASSIGN_OR_RETURN(auto png,
                   ::yaze::util::EncodeRgbaPng(sheet_w, sheet_h, rgba));
  Tile16ContactSheetResult out;
  out.width = sheet_w;
  out.height = sheet_h;
  out.png_bytes = std::move(png);
  return out;
}

resources::CommandHandler::Descriptor
OverworldTile16CatalogCommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = "Overworld Tile16 Visual Catalog";
  descriptor.summary = GetDescription();
  descriptor.entries = {
      {"--map", "Target hex screen id (0x00..0xBF) providing tileset/palette",
       ""},
      {"--project-context", "Authoring project descriptor", ""},
      {"--compiled-build-receipt",
       "Verify the selected Build output and use its graphics and the "
       "project's palette layout, read-only, without source or preview "
       "overlays",
       ""},
      {"--scope", "area (default), map, world, all, or unused", "area"},
      {"--tiles", "Optional comma-separated hex Tile16 list (overrides scope)",
       ""},
      {"--terrain",
       "Filter by semantic terrain class (walkable, solid, deep_water, "
       "shallow_water, ledge, pit, interactive, mixed)",
       ""},
      {"--palette-safe", "Filter palette/graphics safety: any, on, or off",
       "any"},
      {"--anomalies-only", "Return only Tile16s with Tile8 tile-type anomalies",
       "false"},
      {"--min-usage", "Minimum usage count within scope", "0"},
      {"--sort", "usage (default) or id", "usage"},
      {"--limit", "Maximum entries returned (0 = all)", "256"},
      {"--source-root", "Optional project source root override", ""},
      {"--graphics-preview", "on, off, or manifest JSON path", ""},
      {"--out-png", "Optional labeled contact-sheet PNG path", ""},
      {"--out-json", "Optional catalog JSON output file path", ""},
      {"--scale", "Integer tile pixel zoom for contact sheet (1..4)", "2"},
      {"--columns", "Columns per row in contact sheet (1..32)", "16"},
      {"--collision-bar",
       "Draw 4-quadrant terrain indicator strip in cell header (on|off)",
       "off"},
  };
  return descriptor;
}

absl::Status OverworldTile16CatalogCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidateOverworldBuildOptions(parser));
  RETURN_IF_ERROR(parser.RequireArgs({"map"}));
  int map_id = -1;
  if (!util::ParseHexString(*parser.GetString("map"), &map_id) || map_id < 0 ||
      map_id >= zelda3::kExpandedMapCount) {
    return absl::InvalidArgumentError(
        "--map must be a hex map id in 0x00..0xBF");
  }
  const std::string scope =
      absl::AsciiStrToLower(parser.GetString("scope").value_or("area"));
  if (scope != "area" && scope != "map" && scope != "world" && scope != "all" &&
      scope != "unused") {
    return absl::InvalidArgumentError(
        "--scope must be area, map, world, all, or unused");
  }
  if (const auto tiles = parser.GetString("tiles"); tiles.has_value()) {
    RETURN_IF_ERROR(ParseTileList(*tiles).status());
  }
  if (const auto terrain = parser.GetString("terrain");
      terrain.has_value() && !terrain->empty()) {
    const std::string t = absl::AsciiStrToLower(*terrain);
    if (t != "walkable" && t != "solid" && t != "deep_water" &&
        t != "shallow_water" && t != "ledge" && t != "pit" &&
        t != "interactive" && t != "mixed") {
      return absl::InvalidArgumentError(
          "--terrain must be walkable, solid, deep_water, shallow_water, "
          "ledge, pit, interactive, or mixed");
    }
  }
  if (const auto ps = parser.GetString("palette-safe");
      ps.has_value() && !ps->empty()) {
    const std::string p = absl::AsciiStrToLower(*ps);
    if (p != "any" && p != "on" && p != "off" && p != "true" && p != "false") {
      return absl::InvalidArgumentError(
          "--palette-safe must be any, on, or off");
    }
  }
  if (const auto sort = parser.GetString("sort");
      sort.has_value() && !sort->empty()) {
    const std::string s = absl::AsciiStrToLower(*sort);
    if (s != "usage" && s != "id") {
      return absl::InvalidArgumentError("--sort must be usage or id");
    }
  }
  if (const auto lim = parser.GetString("limit");
      lim.has_value() && !lim->empty()) {
    int n = -1;
    if (!absl::SimpleAtoi(*lim, &n) || n < 0) {
      return absl::InvalidArgumentError("--limit must be >= 0");
    }
  }
  if (const auto mu = parser.GetString("min-usage");
      mu.has_value() && !mu->empty()) {
    int n = -1;
    if (!absl::SimpleAtoi(*mu, &n) || n < 0) {
      return absl::InvalidArgumentError("--min-usage must be >= 0");
    }
  }
  if (const auto sc = parser.GetString("scale");
      sc.has_value() && !sc->empty()) {
    int n = 0;
    if (!absl::SimpleAtoi(*sc, &n) || n < 1 || n > 4) {
      return absl::InvalidArgumentError("--scale must be an integer in 1..4");
    }
  }
  if (const auto cols = parser.GetString("columns");
      cols.has_value() && !cols->empty()) {
    int n = 0;
    if (!absl::SimpleAtoi(*cols, &n) || n < 1 || n > 32) {
      return absl::InvalidArgumentError(
          "--columns must be an integer in 1..32");
    }
  }
  if (const auto cb = parser.GetString("collision-bar");
      cb.has_value() && !cb->empty()) {
    RETURN_IF_ERROR(ParseOnOff(*cb, "--collision-bar").status());
  }
  if (const auto gp = parser.GetString("graphics-preview");
      gp.has_value() && gp->empty()) {
    return absl::InvalidArgumentError(
        "--graphics-preview must be on, off, or a manifest path");
  }
  return absl::OkStatus();
}

absl::Status OverworldTile16CatalogCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldTile16CatalogCommandHandler::ExecuteWithContext(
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

  int requested_map = 0;
  util::ParseHexString(*parser.GetString("map"), &requested_map);
  const int map_cap = MapCountForRom(rom);
  if (requested_map >= map_cap) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--map 0x%02X is outside this ROM's %d-map overworld",
                        requested_map, map_cap));
  }

  const std::string scope =
      absl::AsciiStrToLower(parser.GetString("scope").value_or("area"));
  std::optional<std::vector<uint16_t>> explicit_tiles;
  if (const auto raw = parser.GetString("tiles"); raw.has_value()) {
    ASSIGN_OR_RETURN(explicit_tiles, ParseTileList(*raw));
  }
  const std::string terrain_filter =
      absl::AsciiStrToLower(parser.GetString("terrain").value_or(""));
  const std::string palette_safe_filter =
      absl::AsciiStrToLower(parser.GetString("palette-safe").value_or("any"));
  const bool anomalies_only = parser.HasFlag("anomalies-only");
  const std::string sort_mode =
      absl::AsciiStrToLower(parser.GetString("sort").value_or("usage"));
  int limit = 256;
  if (const auto lim = parser.GetString("limit");
      lim.has_value() && !lim->empty()) {
    absl::SimpleAtoi(*lim, &limit);
  }
  int min_usage = 0;
  if (const auto mu = parser.GetString("min-usage");
      mu.has_value() && !mu->empty()) {
    absl::SimpleAtoi(*mu, &min_usage);
  }
  int scale = 2;
  if (const auto sc = parser.GetString("scale");
      sc.has_value() && !sc->empty()) {
    absl::SimpleAtoi(*sc, &scale);
  }
  int columns = 16;
  if (const auto cols = parser.GetString("columns");
      cols.has_value() && !cols->empty()) {
    absl::SimpleAtoi(*cols, &columns);
  }
  bool collision_bar = false;
  if (const auto cb = parser.GetString("collision-bar");
      cb.has_value() && !cb->empty()) {
    ASSIGN_OR_RETURN(collision_bar, ParseOnOff(*cb, "--collision-bar"));
  }

  std::optional<std::filesystem::path> out_png_path;
  if (const auto p = parser.GetString("out-png");
      p.has_value() && !p->empty()) {
    ASSIGN_OR_RETURN(out_png_path, resources::ResolveStableArtifactPath(*p));
    RETURN_IF_ERROR(resources::CheckRenderArtifact(
        "--out-png", *out_png_path, invocation_context, project_));
  }
  std::optional<std::filesystem::path> out_json_path;
  if (const auto p = parser.GetString("out-json");
      p.has_value() && !p->empty()) {
    ASSIGN_OR_RETURN(out_json_path, resources::ResolveStableArtifactPath(*p));
    RETURN_IF_ERROR(resources::CheckRenderArtifact(
        "--out-json", *out_json_path, invocation_context, project_));
  }
  if (out_png_path && out_json_path) {
    ASSIGN_OR_RETURN(const bool same,
                     resources::PathsAlias(*out_png_path, *out_json_path));
    if (same) {
      return absl::InvalidArgumentError(
          "--out-png and --out-json must be different files");
    }
  }

  std::optional<project::YazeProject> owned_project;
  ASSIGN_OR_RETURN(
      const project::YazeProject* effective_project,
      ResolveProjectForSourceRoot(project_, parser.GetString("source-root"),
                                  &owned_project));
  ScopedAddressOverrides scoped_overrides(effective_project);

  const auto* compiled = invocation_context.compiled_build;
  ASSIGN_OR_RETURN(
      auto graphics_preview,
      ResolveOverworldExportGraphics(*rom, requested_map, effective_project,
                                     parser, compiled));

  auto game_data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(app::service::LoadProjectRenderGameData(
      *rom, effective_project, *game_data, compiled));

  zelda3::Overworld ow(rom, game_data.get());
  RETURN_IF_ERROR(ow.Load(rom));
  if (!graphics_preview.preview.empty()) {
    ow.SetGraphicsPreview(graphics_preview.preview);
  }
  if (!graphics_preview.display_overrides.empty()) {
    RETURN_IF_ERROR(
        ow.SetGraphicsDisplayOverrides(graphics_preview.display_overrides));
  }

  if (requested_map >= ow.materialized_map_count()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Map 0x%02X was not materialized by the overworld loader",
        requested_map));
  }
  const int parent_map = ow.overworld_map(requested_map)->parent();
  RETURN_IF_ERROR(ow.EnsureMapBuilt(parent_map));
  if (requested_map != parent_map) {
    RETURN_IF_ERROR(ow.EnsureMapBuilt(requested_map));
  }
  const auto* parent = ow.overworld_map(parent_map);
  const auto* map = ow.overworld_map(requested_map);
  if (parent == nullptr || map == nullptr) {
    return absl::InternalError("Overworld map missing after build");
  }

  const auto [area_cols, area_rows] = overworld::AreaScreenSpan(*parent);
  const int target_world = OverworldWorld(parent_map);
  const int materialized = ow.materialized_map_count();

  // Compute usage counts across requested physical screen, parent area, world,
  // and entire ROM.
  const auto& base_tiles16 = ow.tiles16_for_map_base(parent_map);
  const size_t tile_count = base_tiles16.size();
  std::vector<int> usage_map(tile_count, 0);
  std::vector<int> usage_area(tile_count, 0);
  std::vector<int> usage_world(tile_count, 0);
  std::vector<int> usage_global(tile_count, 0);

  std::set<int> area_screens;
  for (int dy = 0; dy < area_rows; ++dy) {
    for (int dx = 0; dx < area_cols; ++dx) {
      area_screens.insert(parent_map + dx + dy * 8);
    }
  }

  for (int m = 0; m < materialized; ++m) {
    const int w = OverworldWorld(m);
    const auto& grid = ow.GetMapTiles(w);
    const int ox = (m % 8) * 32;
    const int oy = ((m % 64) / 8) * 32;
    const bool is_req_map = (m == requested_map);
    const bool is_area = area_screens.contains(m);
    const bool is_world = (w == target_world);
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 32; ++x) {
        if (ox + x >= static_cast<int>(grid.size()) ||
            oy + y >= static_cast<int>(grid[ox + x].size())) {
          continue;
        }
        const uint16_t tid = grid[ox + x][oy + y];
        if (tid >= tile_count) {
          continue;
        }
        ++usage_global[tid];
        if (is_world) {
          ++usage_world[tid];
        }
        if (is_area) {
          ++usage_area[tid];
        }
        if (is_req_map) {
          ++usage_map[tid];
        }
      }
    }
  }

  // Per-map Tile8 collision table (falls back cleanly to all_tiles_types()).
  std::array<uint8_t, zelda3::kNumTileTypes> tile_types = ow.all_tiles_types();
  if (auto per_map = ow.GetTile8CollisionTypes(requested_map); per_map.ok()) {
    tile_types = *per_map;
  }

  // Build candidate ID list.
  std::vector<uint16_t> candidate_ids;
  if (explicit_tiles.has_value()) {
    std::set<uint16_t> seen;
    for (uint16_t tid : *explicit_tiles) {
      if (tid < tile_count && seen.insert(tid).second) {
        candidate_ids.push_back(tid);
      }
    }
  } else {
    candidate_ids.reserve(tile_count);
    for (size_t id = 0; id < tile_count; ++id) {
      bool include = false;
      if (scope == "map") {
        include = usage_map[id] > 0;
      } else if (scope == "area") {
        include = usage_area[id] > 0;
      } else if (scope == "world") {
        include = usage_world[id] > 0;
      } else if (scope == "unused") {
        include = usage_global[id] == 0;
      } else {
        include = true;  // scope == "all"
      }
      if (include) {
        candidate_ids.push_back(static_cast<uint16_t>(id));
      }
    }
  }

  const auto& display_words = map->graphics_display_override().display_words;
  const auto& blockset = map->current_tile16_blockset();
  const auto& palette = map->current_palette();

  auto scope_usage = [&](uint16_t id) {
    if (scope == "map")
      return usage_map[id];
    if (scope == "area")
      return usage_area[id];
    if (scope == "world")
      return usage_world[id];
    return usage_global[id];
  };

  std::vector<Tile16CatalogEntry> entries;
  entries.reserve(candidate_ids.size());

  for (uint16_t tid : candidate_ids) {
    if (!explicit_tiles.has_value() && scope != "unused" &&
        scope_usage(tid) < min_usage) {
      continue;
    }

    const auto page_override = ow.FindPageTile16Definition(requested_map, tid);
    const gfx::Tile16 def =
        page_override.has_value() ? *page_override : base_tiles16[tid];
    // A missing resident row falls back to a native operand. The pixels in
    // that slot can belong to an unrelated transfer, including a background.
    // Retain usage and collision, but never offer those pixels as a donor.
    const bool unmapped =
        graphics_preview.resident_terrain_rows &&
        !graphics_preview.resident_terrain_rows->contains(tid);
    const bool has_display_ov = !unmapped && display_words.contains(tid);

    Tile16CatalogEntry entry;
    entry.tile_id = tid;
    entry.page_override = page_override.has_value();
    entry.display_override = has_display_ov;
    entry.usage_map = usage_map[tid];
    entry.usage_area = usage_area[tid];
    entry.usage_world = usage_world[tid];
    entry.usage_global = usage_global[tid];

    const std::array<gfx::TileInfo, 4> infos = {def.tile0_, def.tile1_,
                                                def.tile2_, def.tile3_};
    std::array<TileTerrainClass, 4> q_classes{};
    std::array<uint8_t, 4> q_types{};
    std::array<uint16_t, 4> q_t8{};
    std::set<int> slot_set;
    std::set<int> pal_set;
    bool all_gfx_valid = true;
    bool all_pal_valid = true;

    for (int q = 0; q < 4; ++q) {
      const gfx::TileInfo& info = infos[static_cast<size_t>(q)];
      const uint16_t t8_id = static_cast<uint16_t>(info.id_ & 0x3FF);
      const uint8_t tt = tile_types[static_cast<size_t>(t8_id & 0x1FF)];
      const TileTerrainClass cls = ClassifyOverworldTileType(tt);
      const auto src = map->GraphicsSourceForCharacter(t8_id);
      const bool gfx_ok =
          !unmapped &&
          (has_display_ov ||
           src.kind !=
               zelda3::OverworldMap::GraphicsCharacterSource::Kind::kNone);

      q_classes[static_cast<size_t>(q)] = cls;
      q_types[static_cast<size_t>(q)] = tt;
      q_t8[static_cast<size_t>(q)] = t8_id;

      if (tt == 0x64) {
        entry.hazard_portal_64 = true;
      }
      if (tt == 0x65) {
        entry.hazard_minish_65 = true;
      }

      slot_set.insert(src.slot);
      pal_set.insert(static_cast<int>(info.palette_));
      all_gfx_valid = all_gfx_valid && gfx_ok;
      const size_t pal_base = static_cast<size_t>(info.palette_) * 16u;
      if (info.palette_ >= 8 || pal_base + 15u >= palette.size()) {
        all_pal_valid = false;
      }

      Tile16CatalogQuadrant qrec;
      qrec.quadrant = q;
      qrec.corner = kCornerNames[static_cast<size_t>(q)];
      qrec.tile8_id = t8_id;
      qrec.slot = src.slot;
      qrec.sheet_id = unmapped ? -1 : src.sheet;
      qrec.source_kind = unmapped ? "unmapped_resident"
                                  : overworld::GraphicsSourceKindName(src.kind);
      qrec.palette = static_cast<int>(info.palette_);
      qrec.flip_x = info.horizontal_mirror_;
      qrec.flip_y = info.vertical_mirror_;
      qrec.priority = info.over_;
      qrec.tile_type = tt;
      qrec.terrain_class = cls;
      qrec.graphics_valid = gfx_ok;
      entry.quadrants[static_cast<size_t>(q)] = std::move(qrec);
    }

    entry.slots.assign(slot_set.begin(), slot_set.end());
    entry.palettes.assign(pal_set.begin(), pal_set.end());
    entry.graphics_safe = all_gfx_valid;
    entry.palette_safe = all_gfx_valid && all_pal_valid;
    entry.primary_terrain = ComputePrimaryTerrain(
        q_classes, &entry.uniform_terrain, &entry.terrain_tags);

    if (auto anomaly = DescribeTile16TypeAnomaly(q_classes, q_types, &q_t8);
        anomaly.has_value()) {
      entry.tile_type_anomaly = true;
      entry.anomaly_detail = *anomaly;
    }

    // Apply semantic filters.
    if (!terrain_filter.empty()) {
      bool match = (entry.primary_terrain == terrain_filter);
      if (!match && terrain_filter != "mixed") {
        match = std::find(entry.terrain_tags.begin(), entry.terrain_tags.end(),
                          terrain_filter) != entry.terrain_tags.end();
      }
      if (!match) {
        continue;
      }
    }
    if (palette_safe_filter == "on" || palette_safe_filter == "true") {
      if (!entry.palette_safe)
        continue;
    } else if (palette_safe_filter == "off" || palette_safe_filter == "false") {
      if (entry.palette_safe)
        continue;
    }
    if (anomalies_only && !entry.tile_type_anomaly) {
      continue;
    }

    // Decode 16x16 RGBA pixels from the map's resolved blockset + palette.
    if (out_png_path.has_value() && !unmapped) {
      entry.rgba_16x16.assign(16u * 16u * 4u, 255);
      for (int py = 0; py < 16; ++py) {
        for (int px = 0; px < 16; ++px) {
          const size_t offset = static_cast<size_t>(tid / 8) * 0x800 +
                                static_cast<size_t>(tid % 8) * 0x10 +
                                static_cast<size_t>(py) * 0x80 + px;
          uint8_t r = 0, g = 0, b = 0;
          if (offset < blockset.size()) {
            const uint8_t idx = blockset[offset];
            if (idx < palette.size()) {
              const auto rgb = palette[idx].rgb();
              r = static_cast<uint8_t>(rgb.x);
              g = static_cast<uint8_t>(rgb.y);
              b = static_cast<uint8_t>(rgb.z);
            }
          }
          uint8_t* dst =
              &entry.rgba_16x16[(static_cast<size_t>(py) * 16 + px) * 4];
          dst[0] = r;
          dst[1] = g;
          dst[2] = b;
          dst[3] = 255;
        }
      }
    }

    entries.push_back(std::move(entry));
  }

  if (!explicit_tiles.has_value()) {
    std::stable_sort(
        entries.begin(), entries.end(),
        [&](const Tile16CatalogEntry& a, const Tile16CatalogEntry& b) {
          if (sort_mode == "id") {
            return a.tile_id < b.tile_id;
          }
          const int ua = scope_usage(a.tile_id);
          const int ub = scope_usage(b.tile_id);
          if (ua != ub) {
            return ua > ub;
          }
          return a.tile_id < b.tile_id;
        });
  }

  const int matched_count = static_cast<int>(entries.size());
  if (limit > 0 && static_cast<int>(entries.size()) > limit) {
    entries.resize(static_cast<size_t>(limit));
  }

  int png_width = 0;
  int png_height = 0;
  if (out_png_path.has_value()) {
    Tile16ContactSheetOptions sheet_opts;
    sheet_opts.scale = scale;
    sheet_opts.columns = columns;
    sheet_opts.collision_bar = collision_bar;
    const auto count = static_cast<int>(entries.size());
    sheet_opts.title =
        explicit_tiles
            ? absl::StrFormat("MAP %02X  %d %s", requested_map, count,
                              count == 1 ? "TILE" : "TILES")
            : absl::StrFormat("MAP %02X TILE16 CATALOG %s %d %s", requested_map,
                              absl::AsciiStrToUpper(scope), count,
                              count == 1 ? "TILE" : "TILES");
    ASSIGN_OR_RETURN(const auto rendered,
                     RenderTile16ContactSheet(&entries, sheet_opts));
    RETURN_IF_ERROR(resources::CheckRenderArtifact(
        "--out-png", *out_png_path, invocation_context, project_));
    RETURN_IF_ERROR(::yaze::util::WriteBinaryFile(out_png_path->string(),
                                                  rendered.png_bytes));
    png_width = rendered.width;
    png_height = rendered.height;
  }

  int anomaly_count = 0;
  int unsafe_count = 0;
  nlohmann::json tiles_json = nlohmann::json::array();
  for (const auto& e : entries) {
    if (e.tile_type_anomaly)
      ++anomaly_count;
    if (!e.palette_safe)
      ++unsafe_count;
    auto item = EntryToJson(e, out_png_path.has_value());
    if (graphics_preview.resident_terrain_rows)
      item["physical_page"] = requested_map;
    if (auto it = display_words.find(e.tile_id);
        e.display_override && it != display_words.end()) {
      item["display_words"] = it->second;
      if (compiled) {
        // Collision still follows the original Tile8. Describe the
        // cartridge's compacted display character independently.
        for (size_t q = 0; q < it->second.size(); ++q) {
          const auto word = it->second[q];
          auto& part = item["quadrants"][q];
          part["source"] = "compiled_resident";
          part["sheet"] = nullptr;
          part["display_tile8"] = absl::StrFormat("0x%03X", word & 0x3FF);
          part["display_slot"] = (word & 0x3FF) / 64;
          part["display_palette"] = (word >> 10) & 7;
          part["display_priority"] = (word & 0x2000) != 0;
          part["display_flip_x"] = (word & 0x4000) != 0;
          part["display_flip_y"] = (word & 0x8000) != 0;
        }
      }
      const auto& pages = map->graphics_display_override().physical_pages;
      if (auto page = pages.find(requested_map);
          page != pages.end() && page->second.contains(e.tile_id)) {
        const auto& rule = page->second.at(e.tile_id);
        item["physical_page"] = requested_map;
        item["source_words"] = rule.source_words;
        item["donor_tile16"] = rule.donor_tile16;
      }
    }
    tiles_json.push_back(std::move(item));
  }

  nlohmann::json sheets_json = nlohmann::json::array();
  for (int s = 0; s < 8; ++s) {
    sheets_json.push_back(absl::StrFormat("0x%02X", map->static_graphics(s)));
  }

  nlohmann::json full_doc = {
      {"map", absl::StrFormat("0x%02X", requested_map)},
      {"parent_area", absl::StrFormat("0x%02X", parent_map)},
      {"world", overworld::WorldName(target_world)},
      {"scope", explicit_tiles.has_value() ? "explicit" : scope},
      {"area_graphics", absl::StrFormat("0x%02X", map->area_graphics())},
      {"area_palette", absl::StrFormat("0x%02X", map->area_palette())},
      {"main_palette", absl::StrFormat("0x%02X", map->main_palette())},
      {"static_sheets", sheets_json},
      {"graphics_preview", graphics_preview.mode},
      {"graphics_preview_applied",
       !compiled &&
           (map->HasGraphicsPreview() || map->HasGraphicsDisplayOverride())},
      {"matched_count", matched_count},
      {"returned_count", static_cast<int>(entries.size())},
      {"anomaly_count", anomaly_count},
      {"palette_unsafe_count", unsafe_count},
      {"tiles", tiles_json},
  };
  if (compiled) {
    full_doc["compiled_build"] = graphics_preview.compiled_build;
    formatter.AddRawJsonField("compiled_build",
                              full_doc["compiled_build"].dump());
  }
  if (out_png_path.has_value()) {
    full_doc["png_path"] = out_png_path->string();
    full_doc["png_width"] = png_width;
    full_doc["png_height"] = png_height;
    full_doc["scale"] = scale;
    full_doc["columns"] = columns;
  }

  if (out_json_path.has_value()) {
    RETURN_IF_ERROR(resources::CheckRenderArtifact(
        "--out-json", *out_json_path, invocation_context, project_));
    std::ofstream jf(*out_json_path, std::ios::binary);
    if (!jf) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Cannot write --out-json file: %s", out_json_path->string()));
    }
    jf << full_doc.dump(2) << "\n";
    jf.close();
    if (!jf) {
      return absl::DataLossError(absl::StrFormat(
          "Write failed for --out-json: %s", out_json_path->string()));
    }
  }

  formatter.AddField("map", absl::StrFormat("0x%02X", requested_map));
  formatter.AddField("parent_area", absl::StrFormat("0x%02X", parent_map));
  formatter.AddField("world", overworld::WorldName(target_world));
  formatter.AddField("scope", explicit_tiles.has_value() ? "explicit" : scope);
  formatter.AddField("area_graphics",
                     absl::StrFormat("0x%02X", map->area_graphics()));
  formatter.AddField("area_palette",
                     absl::StrFormat("0x%02X", map->area_palette()));
  formatter.AddField("main_palette",
                     absl::StrFormat("0x%02X", map->main_palette()));
  // Display words and model coordinates are distinct. A project preview
  // can replace CGRAM without giving it a writable model address.
  nlohmann::json rows = nlohmann::json::array();
  const auto& addresses = map->palette_addresses();
  const bool display_override =
      (map->area_render_properties().appearance_flags & 3) == 3 ||
      map->graphics_display_override().bg_palette_words.has_value();
  if (palette.size() >= addresses.size()) {
    for (int row = 0; row < 8; ++row) {
      nlohmann::json words = nlohmann::json::array();
      nlohmann::json refs = nlohmann::json::array();
      for (int ink = 0; ink < 16; ++ink) {
        const int slot = row * 16 + ink;
        words.push_back(palette[slot].snes());
        const auto& ref = addresses[slot];
        if (ink && ref && !display_override) {
          auto original = zelda3::ReadPaletteColor(*game_data, *ref);
          if (original.ok() && original->snes() == palette[slot].snes()) {
            refs.push_back(absl::StrFormat(
                "%s/%d/%d", zelda3::PaletteAddressGroupName(ref->group),
                ref->palette_index, ref->color_index));
            continue;
          }
        }
        refs.push_back("");
      }
      rows.push_back({{"id", row}, {"colors", words}, {"addresses", refs}});
    }
  }
  formatter.AddRawJsonField("palette_rows", rows.dump());
  formatter.AddRawJsonField("static_sheets", sheets_json.dump());
  formatter.AddField("graphics_preview", graphics_preview.mode);
  if (!graphics_preview.manifest.empty()) {
    formatter.AddField("graphics_preview_manifest", graphics_preview.manifest);
  }
  formatter.AddField("graphics_preview_applied",
                     !compiled && (map->HasGraphicsPreview() ||
                                   map->HasGraphicsDisplayOverride()));
  formatter.AddField("matched_count", matched_count);
  formatter.AddField("returned_count", static_cast<int>(entries.size()));
  formatter.AddField("anomaly_count", anomaly_count);
  formatter.AddField("palette_unsafe_count", unsafe_count);
  if (out_png_path.has_value()) {
    formatter.AddField("png_path", out_png_path->string());
    formatter.AddField("png_width", png_width);
    formatter.AddField("png_height", png_height);
  }
  if (out_json_path.has_value()) {
    formatter.AddField("json_path", out_json_path->string());
  }
  formatter.AddRawJsonField("tiles", tiles_json.dump());
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
