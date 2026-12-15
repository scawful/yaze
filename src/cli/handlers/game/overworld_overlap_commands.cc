#include "cli/handlers/game/overworld_overlap_commands.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>

#include "absl/strings/numbers.h"
#include "app/service/render_service.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/service/resources/review_png.h"
#include "util/hex.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld_overlap.h"

namespace yaze::cli::handlers {
namespace {
namespace probe = zelda3::overlap;

struct Options {
  int map, x, y, scale;
  probe::Form form;
  int anchor_x = -1;
  int anchor_y = -1;
  std::optional<std::filesystem::path> output;
};

absl::StatusOr<Options> ParseOptions(const resources::ArgumentParser& parser) {
  Options opt{};
  if (!util::ParseHexString(parser.GetString("map").value_or(""), &opt.map) ||
      opt.map < 0 || opt.map >= zelda3::kExpandedMapCount)
    return absl::InvalidArgumentError("Expected --map=<hex screen>");
  if (!absl::SimpleAtoi(parser.GetString("x").value_or(""), &opt.x) ||
      !absl::SimpleAtoi(parser.GetString("y").value_or(""), &opt.y) ||
      opt.x < 0 || opt.x >= 1024 || opt.y < 0 || opt.y >= 1024)
    return absl::InvalidArgumentError(
        "Expected --x and --y in area-local pixels (0..1023)");
  if (!absl::SimpleAtoi(parser.GetString("scale").value_or("3"), &opt.scale) ||
      opt.scale < 1 || opt.scale > 4)
    return absl::InvalidArgumentError("Expected integer --scale=1..4");
  auto form = parser.GetString("form").value_or("link");
  if (form != "link" && form != "minish")
    return absl::InvalidArgumentError("Expected --form=link or --form=minish");
  opt.form = form == "minish" ? probe::Form::kMinish : probe::Form::kLink;
  const auto ax = parser.GetString("anchor-x"),
             ay = parser.GetString("anchor-y");
  if ((ax || ay) &&
      (!ax || !ay || !absl::SimpleAtoi(*ax, &opt.anchor_x) ||
       !absl::SimpleAtoi(*ay, &opt.anchor_y) || opt.anchor_x < 0 ||
       opt.anchor_y < 0 || opt.anchor_x >= 64 || opt.anchor_y >= 64))
    return absl::InvalidArgumentError(
        "Supply --anchor-x and --anchor-y in Tile16 units");
  if (auto path = parser.GetString("out")) {
    const std::filesystem::path raw(*path);
    if (raw.extension() != ".png")
      return absl::InvalidArgumentError("Expected --out=<path.png>");
    // Resolve parents only. Never follow a destination symlink, even a
    // dangling link whose target could otherwise be created.
    ASSIGN_OR_RETURN(auto stable, resources::ResolveStableArtifactPath(
                                      raw.parent_path() / "."));
    opt.output = stable / raw.filename();
    std::error_code ec;
    if (!std::filesystem::is_directory(stable, ec))
      return absl::FailedPreconditionError("--out directory must exist");
    const auto status = std::filesystem::symlink_status(*opt.output, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
      return absl::FailedPreconditionError("Cannot inspect --out destination");
    if (status.type() != std::filesystem::file_type::not_found)
      return absl::AlreadyExistsError("--out requires a new PNG path");
  }
  if (parser.HasFlag("write"))
    return absl::InvalidArgumentError("Overlap inspection is read-only");
  return opt;
}

// The left panel leaves foreground pixels untouched. The right reveals
// exactly which silhouette pixels they cover, plus the three foot samples.
absl::Status WriteComparison(app::service::RenderService& renderer,
                             const app::service::OverworldRenderRequest& req,
                             const Options& opt, const probe::Report& report,
                             const std::filesystem::path& path) {
  ASSIGN_OR_RETURN(auto render, renderer.RenderOverworldArea(req));
  ASSIGN_OR_RETURN(auto image, util::DecodePng(render.png_data));
  constexpr int w = 128, h = 112, gutter = 4;
  if (image.indexed || image.width < w || image.height < h ||
      opt.x >= image.width || opt.y >= image.height)
    return absl::InternalError("Unexpected area render dimensions");
  const int ox = std::clamp(opt.x - w / 2, 0, image.width - w);
  const int oy = std::clamp(opt.y - h / 2 - 8, 0, image.height - h);
  const int width = (2 * w + gutter) * opt.scale, height = h * opt.scale;
  std::vector<uint8_t> output(width * height * 4, 255);
  auto paint = [&](int x, int y, const uint8_t* rgb) {
    for (int j = 0; j < opt.scale; ++j)
      for (int i = 0; i < opt.scale; ++i)
        std::copy_n(rgb, 3,
                    output.begin() +
                        4 * ((y * opt.scale + j) * width + x * opt.scale + i));
  };
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const auto* color = &image.rgba[4 * ((oy + y) * image.width + ox + x)];
      paint(x, y, color);
      paint(w + gutter + x, y, color);
    }
  if (opt.anchor_x >= 0) {
    for (int y = 0; y < 16; ++y)
      for (int x = 0; x < 16; ++x) {
        const int u = opt.anchor_x * 16 + x - ox,
                  v = opt.anchor_y * 16 + y - oy;
        if ((x == 0 || y == 0 || x == 15 || y == 15) && u >= 0 && u < w &&
            v >= 0 && v < h)
          paint(w + gutter + u, v, probe::kAnchorColor.data());
      }
  }
  for (const auto& p : report.pixels) {
    if (p.x < ox || p.x >= ox + w || p.y < oy || p.y >= oy + h)
      return absl::FailedPreconditionError("Probe and render bounds disagree");
    const auto rgb = probe::Color(p.ink);
    if (p.ink == probe::Ink::kBody)
      paint(p.x - ox, p.y - oy, rgb.data());
    paint(w + gutter + p.x - ox, p.y - oy, rgb.data());
  }
  ASSIGN_OR_RETURN(auto png, util::EncodeRgbaPng(width, height, output));
  return resources::WriteNewReviewPng(path, png);
}
}  // namespace

resources::CommandHandler::Descriptor OverworldOverlapCommandHandler::Describe()
    const {
  Descriptor d;
  d.display_name = "Overworld overlap";
  d.summary =
      "Preview a player silhouette against opaque priority pixels and sample "
      "ground at the feet. Read only.";
  d.entries = {
      {"--map", "Hex screen within the area", ""},
      {"--x", "Foot center X in parent-area pixels", ""},
      {"--y", "Foot center Y in parent-area pixels", ""},
      {"--form", "link (default) or minish", ""},
      {"--anchor-x", "Manual interaction point X in area Tile16 units", ""},
      {"--anchor-y", "Manual interaction point Y in area Tile16 units", ""},
      {"--out", "New PNG path for occlusion and contact panels", ""},
      {"--scale", "Integer PNG zoom from 1 through 4 (default 3)", ""},
      {"--graphics-preview", "Project graphics preview, off, or manifest path",
       ""}};
  return d;
}
absl::Status OverworldOverlapCommandHandler::ValidateArgs(
    const resources::ArgumentParser& p) {
  return ParseOptions(p).status();
}

absl::Status OverworldOverlapCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& p,
    resources::OutputFormatter& f) {
  resources::CommandInvocationContext ctx;
  if (rom && !rom->filename().empty()) {
    ctx.source_rom_path = std::filesystem::path(rom->filename());
    ctx.active_rom_path = ctx.source_rom_path;
  }
  return ExecuteWithContext(rom, p, f, ctx);
}

absl::Status OverworldOverlapCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& p, resources::OutputFormatter& f,
    const resources::CommandInvocationContext& ctx) {
  ASSIGN_OR_RETURN(auto opt, ParseOptions(p));
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError("ROM not loaded");
  ASSIGN_OR_RETURN(auto preview,
                   ResolveOverworldRenderGraphicsPreview(
                       project_, p.GetString("graphics-preview")));
  auto data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(LoadNativeSourceGameData(*rom, project_, *data));
  zelda3::Overworld ow(rom, data.get());
  RETURN_IF_ERROR(ow.Load(rom));
  if (!preview.preview.empty())
    ow.SetGraphicsPreview(preview.preview);
  if (!preview.display_overrides.empty())
    RETURN_IF_ERROR(ow.SetGraphicsDisplayOverrides(preview.display_overrides));
  ASSIGN_OR_RETURN(auto result,
                   probe::Inspect(ow, opt.map, opt.x, opt.y, opt.form));
  if (opt.anchor_x >= 0) {
    ASSIGN_OR_RETURN(
        auto anchor,
        probe::MeasureAnchor(result, opt.x, opt.y, opt.anchor_x, opt.anchor_y));
    f.BeginObject("manual_anchor");
    f.AddField("tile_x", anchor.tile_x);
    f.AddField("tile_y", anchor.tile_y);
    f.AddField("tiles_from_feet_x", anchor.dx);
    f.AddField("tiles_from_feet_y", anchor.dy);
    f.AddField("distance_to_center_px_rounded", anchor.pixels);
    f.EndObject();
  }
  if (opt.output) {
    const auto& path = *opt.output;
    RETURN_IF_ERROR(resources::RejectArtifactRomAliases("--out", path, ctx));
    app::service::OverworldRenderRequest req;
    req.screen_id = opt.map;
    req.area_overlay = false;
    req.graphics_preview = std::move(preview.preview);
    req.graphics_display_overrides = std::move(preview.display_overrides);
    app::service::RenderService renderer(rom, data.get());
    RETURN_IF_ERROR(WriteComparison(renderer, req, opt, result, path));
    f.AddField("png", path.string());
    f.AddField("panels",
               "Left: cyan visible body. Right: orange covered pixels, green "
               "open feet, red blocked, white unknown, yellow manual anchor if "
               "in frame.");
  }
  f.AddField("scope",
             "Static terrain only. No actors, event layers, harvest triggers "
             "or movement simulation.");
  f.AddField("graphics_preview", preview.mode);
  f.AddHexField("parent", result.parent, 2);
  f.AddHexField("screen", result.screen, 2);
  auto coverage = [&](const probe::Coverage& c, int backdrop) {
    if (backdrop >= 0)
      f.AddHexField("backdrop_bgr555", backdrop, 4);
    f.AddField("body_open_pixels", c.body_open);
    f.AddField("body_blocked_pixels", c.body_blocked);
    f.AddField("body_unknown_pixels", c.body_unknown);
    f.AddField("covered_open_pixels", c.covered_open);
    f.AddField("covered_blocked_pixels", c.covered_blocked);
    f.AddField("covered_unknown_pixels", c.covered_unknown);
    f.AddField("covered_backdrop_matches", c.backdrop_matches);
    f.AddField("covered_open_backdrop_matches", c.open_backdrop_matches);
    f.AddField("covered_unresolved_colors", c.unresolved_colors);
  };
  coverage(result.coverage, result.backdrop);
  f.AddField("form",
             std::string(opt.form == probe::Form::kLink ? "link" : "minish"));
  f.AddField("feet_x", opt.x);
  f.AddField("feet_y", opt.y);
  f.AddField("visible_pixels", result.visible);
  f.AddField("covered_pixels", result.covered);
  f.AddField("clipped_pixels", result.clipped);
  f.AddField("blocked_foot_probes", result.blocked);
  f.AddField("unknown_foot_probes", result.unknown);
  f.BeginArray("sources");
  for (const auto& s : result.sources) {
    f.BeginObject();
    f.AddHexField("screen", s.screen, 2);
    f.AddField("x", s.x);
    f.AddField("y", s.y);
    f.AddHexField("tile16", s.tile16, 3);
    f.AddField("tile16_page_uses", s.page_uses);
    f.AddField("page_override", s.page_override);
    f.AddHexField("tile8", s.tile8, 3);
    f.AddField("graphics_source", s.graphics_source);
    f.AddField("sheet_override", s.sheet_override);
    if (s.sheet >= 0)
      f.AddHexField("sheet", s.sheet, 2);
    f.AddField("display_override", s.display_override);
    f.AddField("mirrored_donor", s.mirrored_donor);
    f.AddField("palette", s.palette);
    f.AddField("priority", s.priority);
    f.AddField("covered_pixels", s.covered);
    coverage(s.coverage, s.backdrop);
    f.AddField("transparent_priority_pixels", s.transparent);
    f.AddHexField("ground_tile8", s.ground_tile8, 3);
    if (s.terrain >= 0)
      f.AddHexField("tile_type", s.terrain, 2);
    f.AddField("foot_probes", s.probes);
    f.EndObject();
  }
  f.EndArray();
  return absl::OkStatus();
}
}  // namespace yaze::cli::handlers
