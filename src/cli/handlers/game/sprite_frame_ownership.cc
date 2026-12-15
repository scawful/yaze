#include "cli/handlers/game/sprite_frame_ownership.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>

#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_tile.h"
#include "app/service/headless_overlay_renderer.h"
#include "cli/service/resources/review_png.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/sprite/sprite_frame_ownership.h"

namespace yaze::cli::handlers {
namespace {
using absl::StrFormat;
using Json = nlohmann::json;

struct ComparisonRow {
  std::vector<int> tiles;
  std::vector<int> sheets;  // Loaded first, followed by allowed alternatives.
};

// Catalog tiles are sheet coordinates, not OAM positions. Only combine a
// complete contiguous block whose four cells have identical sheet bindings.
absl::StatusOr<std::vector<ComparisonRow>> ComparisonRows(const Json& data) {
  if (data.contains("frame") || data.at("load_status") == "dynamic" ||
      data.at("load_status") == "override")
    return absl::FailedPreconditionError("PNG requires static OBJ bindings");
  std::map<int, std::vector<int>> cells;
  for (const auto& piece : data.at("pieces")) {
    for (const auto& cell : piece.at("cells")) {
      const int tile = cell.at("tile");
      auto sheets = cell.at("expected").get<std::vector<int>>();
      if (sheets.empty() || sheets.size() > 4)
        return absl::FailedPreconditionError(StrFormat(
            "OBJ $%03X needs 1 to 4 expected sheets. Specify --expected",
            tile));
      sheets.insert(sheets.begin(), cell.at("sheet").get<int>());
      cells.emplace(tile, std::move(sheets));
    }
  }
  if (cells.empty())
    return absl::FailedPreconditionError("No static OBJ cells to compare");
  std::vector<ComparisonRow> rows;
  while (!cells.empty()) {
    if (rows.size() == 16)
      return absl::ResourceExhaustedError("Select a smaller pose with --tile");
    const auto& [tile, sheets] = *cells.begin();
    ComparisonRow row{{tile}, sheets};
    auto same = [&](int t) {
      const auto it = cells.find(t);
      return it != cells.end() && it->second == sheets;
    };
    if ((tile & 15) < 15 && (tile & 63) < 48 && same(tile + 1) &&
        same(tile + 16) && same(tile + 17))
      row.tiles = {tile, tile + 1, tile + 16, tile + 17};
    for (int t : row.tiles)
      cells.erase(t);
    rows.push_back(std::move(row));
  }
  return rows;
}
}  // namespace

absl::Status ExportSpriteFrameComparison(const Rom& rom,
                                         const std::string& path,
                                         zelda3::FrameOwnershipReport& report) {
  using namespace zelda3;
  if (path.find('\0') != std::string::npos ||
      std::filesystem::path(path).extension() != ".png")
    return absl::InvalidArgumentError("Choose a new .png path");
  if (!rom.is_loaded() || UsesJapaneseGfxSheetTables(rom))
    return absl::FailedPreconditionError("PNG requires a US-table ROM");
  ASSIGN_OR_RETURN(const auto rows, ComparisonRows(report.data));
  ASSIGN_OR_RETURN(const auto window, ResolveGfxSheetWindowLayout(rom));
  std::map<int, std::vector<uint8_t>> pixels;
  int columns = 0;
  for (const auto& row : rows) {
    columns = std::max(columns, static_cast<int>(row.sheets.size()));
    for (int sheet : row.sheets) {
      if (pixels.contains(sheet))
        continue;
      if (sheet <= 0 || sheet >= 0xFF ||
          GetGfxSheetStorageKind(sheet) == GfxSheetStorageKind::kCompressed2bpp)
        return absl::FailedPreconditionError(
            StrFormat("Sheet $%02X unavailable or not 3bpp", sheet));
      ASSIGN_OR_RETURN(
          auto planar,
          window ? ReadGfxSheetDataForWorld(rom, sheet, *window,
                                            GfxSheetWindowWorld::kDungeon)
                 : ReadGfxSheetData(rom, sheet,
                                    ResolveActiveGfxSheetTables(rom, sheet)));
      if (planar.size() != kGfxSheet3bppBytes)
        return absl::FailedPreconditionError(
            StrFormat("Sheet $%02X needs 1536 bytes of 3bpp data", sheet));
      pixels.emplace(sheet, gfx::SnesTo8bppSheet(planar, 3));
    }
  }

  constexpr int kScale = 12, kColumn = 216, kRow = 244;
  const int width = columns * kColumn;
  const int height = 32 + static_cast<int>(rows.size()) * kRow;
  std::vector<uint8_t> rgba(width * height * 4, 255);
  app::service::HeadlessOverlayRenderer draw(rgba, width, height);
  draw.DrawFilledRect(0, 0, width, height, 27, 32, 39, 255);
  draw.DrawLabel(12, 10,
                 StrFormat("ROOM %03X  ID %02X  STATIC ROM  GRAY 0 TO 7  12X",
                           report.data.at("room").get<int>(),
                           report.data.at("id").get<int>()),
                 235, 240, 248);
  Json groups = Json::array();
  int top = 32;
  for (const auto& row : rows) {
    groups.push_back({{"tiles", row.tiles},
                      {"loaded", row.sheets.front()},
                      {"expected", std::vector<int>(row.sheets.begin() + 1,
                                                    row.sheets.end())}});
    const int side = row.tiles.size() == 4 ? 16 : 8;
    const int inset = (16 - side) * kScale / 2;
    draw.DrawLabel(12, top,
                   StrFormat("OBJ %03X  %dX%d", row.tiles.front(), side, side),
                   218, 225, 235);
    int left = 12;
    for (int sheet : row.sheets) {
      const bool loaded = left == 12;
      draw.DrawLabel(
          left, top + 18,
          StrFormat("%s %02X", loaded ? "LOADED" : "EXPECTED", sheet),
          loaded ? 255 : 147, loaded ? 208 : 231, loaded ? 128 : 255);
      const auto& page = pixels.at(sheet);
      const int base = row.tiles.front() % 64;
      for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
          const int index = page[(base / 16 * 8 + y) * 128 + base % 16 * 8 + x];
          const uint8_t gray = index * 255 / 7;
          draw.DrawFilledRect(left + inset + x * kScale,
                              top + 38 + inset + y * kScale, kScale, kScale,
                              gray, gray, gray, 255);
        }
      }
      left += kColumn;
    }
    top += kRow;
  }
  ASSIGN_OR_RETURN(const auto png, util::EncodeRgbaPng(width, height, rgba));
  RETURN_IF_ERROR(resources::WriteNewReviewPng(path, png));
  const std::string note =
      "Static ROM sheets only, grayscale indices 0 to 7, 12x. "
      "No project art overlays or observed VRAM.";
  report.data["comparison_png"] = {
      {"path", path}, {"groups", groups}, {"scale", kScale}, {"note", note}};
  report.text += "PNG " + path + " | " + note + "\n";
  return absl::OkStatus();
}

absl::Status SpriteFrameOwnershipCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (parser.HasFlag("write") || parser.HasExplicitValue("write"))
    return absl::InvalidArgumentError("Sprite frame ownership is read-only");
  if (!parser.GetString("id") || !parser.GetString("room"))
    return absl::InvalidArgumentError("Provide --room and --id");
  if (parser.GetString("frame") && parser.GetString("tile"))
    return absl::InvalidArgumentError("Choose --frame or --tile");
  if (parser.HasFlag("large") && !parser.GetString("tile"))
    return absl::InvalidArgumentError("--large requires --tile");
  if (parser.GetString("frame") && parser.GetString("png"))
    return absl::InvalidArgumentError("Static PNG excludes --frame");
  for (const auto* key : {"frame", "requirements", "png"}) {
    if (parser.GetString(key).value_or("-").empty())
      return absl::InvalidArgumentError("Expected a nonempty file path");
  }
  return absl::OkStatus();
}

absl::Status SpriteFrameOwnershipCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (!rom)
    return absl::FailedPreconditionError("ROM required");
  zelda3::FrameOwnershipRequest request;
  ASSIGN_OR_RETURN(request.room, parser.GetHex("room"));
  ASSIGN_OR_RETURN(request.id, parser.GetHex("id"));
  request.requirements_path =
      parser.GetString("requirements")
          .value_or(project_ ? project_->SpriteRequirementsPath() : "");
  request.evidence_path = parser.GetString("frame").value_or("");
  if (parser.GetString("tile")) {
    ASSIGN_OR_RETURN(const int tile, parser.GetHex("tile"));
    request.pose.push_back({.tile = tile, .large = parser.HasFlag("large")});
    request.pose_source = "supplied_tile";
  }
  if (parser.GetString("expected")) {
    ASSIGN_OR_RETURN(request.expected_sheet, parser.GetHex("expected"));
  }
  ASSIGN_OR_RETURN(auto report, zelda3::InspectSpriteFrame(*rom, request));
  if (const auto path = parser.GetString("png")) {
    RETURN_IF_ERROR(ExportSpriteFrameComparison(*rom, *path, report));
  }
  if (formatter.IsJson()) {
    for (const auto& [key, value] : report.data.items())
      formatter.AddRawJsonField(key, value.dump());
  } else {
    formatter.AddField("Ownership", report.text);
  }
  return absl::OkStatus();
}
}  // namespace yaze::cli::handlers
