#include "cli/handlers/game/sprite_frame_ownership.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/compression.h"
#include "app/service/headless_overlay_renderer.h"
#include "cli/service/resources/review_png.h"
#include "core/project.h"
#include "hacks/oracle/fortress_sprite_graphics.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/sprite/sprite_frame_ownership.h"

namespace yaze::cli::handlers {
namespace {
using absl::StrFormat;
using Json = nlohmann::json;

absl::StatusOr<std::optional<uint8_t>> ReadSavedWorld(
    const resources::ArgumentParser& parser) {
  if (!parser.HasFlag("saved-world") && !parser.HasExplicitValue("saved-world"))
    return std::nullopt;
  const auto world = parser.GetHex("saved-world");
  if (!world.ok() || (*world != 0 && *world != 0x40))
    return absl::InvalidArgumentError("Expected --saved-world=0x00 or 0x40");
  return static_cast<uint8_t>(*world);
}

constexpr auto kPair = zelda3::fortress::kPair.address;
constexpr auto kGhost = zelda3::fortress::kGhost.address;
constexpr auto kKnight = zelda3::fortress::kKnightDonor.address;

// A packed sheet is selected by its checked source address. Its per-cell
// donor ID is informational and must never select the pixels being displayed.
struct ComparisonImage {
  int sheet;
  uint32_t address = 0;
  int tile_delta = 0;
  bool operator==(const ComparisonImage&) const = default;
  auto key() const { return std::pair{address, address ? 0 : sheet}; }
};

struct ComparisonRow {
  std::vector<int> tiles;
  std::vector<ComparisonImage> images;  // Loaded first, followed by references.
};

absl::StatusOr<std::vector<ComparisonImage>> ImagesForCell(const Json& cell,
                                                           int tile,
                                                           bool packed_actor) {
  if (!cell.contains("sheet") || !cell["sheet"].is_number_integer() ||
      cell["sheet"] < 0 || cell["sheet"] >= 0xFF)
    return absl::InvalidArgumentError("Invalid OBJ sheet");
  const int sheet = cell["sheet"];
  if (!cell.contains("expected") || !cell["expected"].is_array() ||
      cell["expected"].size() > 4)
    return absl::InvalidArgumentError("Invalid OBJ reference list");
  const auto& expected = cell["expected"];
  for (const auto& ref : expected) {
    if (!ref.is_number_integer() || ref <= 0 || ref >= 0xFF)
      return absl::InvalidArgumentError("Invalid OBJ reference sheet");
  }
  std::vector<ComparisonImage> images;
  const bool donor = cell.contains("donor_tile");
  const bool address = cell.contains("donor_address");
  if (!cell.contains("packed_source")) {
    if (donor || address)
      return absl::InvalidArgumentError("Missing packed OBJ source");
    // An old tile can land on an ordinary switch sheet. The stock table
    // cannot supply a reference for the actor's direct upload.
    if (packed_actor)
      return std::vector<ComparisonImage>{{sheet}};
    if (expected.empty())
      return absl::FailedPreconditionError(StrFormat(
          "OBJ $%03X needs 1 to 4 expected sheets. Specify --expected", tile));
    images.push_back({sheet});
    for (const auto& ref : expected)
      images.push_back({ref.get<int>()});
    return images;
  }

  const auto& source = cell.at("packed_source");
  if (source == "FortressEnemy_Pair" &&
      (sheet == 0x8E || sheet == 0xAB || sheet == 0)) {
    images.push_back({sheet, kPair});
  } else if (source == "AbyssGbcEnm_Sheet_B0" && sheet == 0xB0) {
    images.push_back({sheet, kGhost});
  } else {
    for (const auto& resident : zelda3::fortress::kResidents)
      if (source == resident.name && sheet == resident.sheet)
        images.push_back({sheet, resident.payload.address});
    if (images.empty())
      return absl::FailedPreconditionError(
          "Unknown packed OBJ source or sheet");
  }
  // The original catalog tile is not necessarily where the donor was
  // packed. Never fall back to that tile when the origin is unknown.
  if (!donor && !address)
    return images;
  const bool knight = sheet == 0x8E && address &&
                      cell["donor_address"].is_number_integer() &&
                      cell["donor_address"] == kKnight;
  const bool goriya = sheet == 0xAB && !address;
  if (!donor || !cell["donor_tile"].is_number_integer() ||
      cell["donor_tile"] < 0 || cell["donor_tile"] >= 64 ||
      (!knight && !goriya))
    return absl::InvalidArgumentError("Invalid packed OBJ donor");
  if (std::find(expected.begin(), expected.end(), sheet) != expected.end())
    images.push_back({sheet, address ? kKnight : 0,
                      cell["donor_tile"].get<int>() - tile % 64});
  return images;
}

absl::StatusOr<std::vector<uint8_t>> ReadPackedSheet(const Rom& rom,
                                                     uint32_t address,
                                                     uint32_t& resolved) {
  const auto payload = zelda3::fortress::VerifiedPayload(rom, address);
  if (!payload)
    return absl::FailedPreconditionError(
        StrFormat("Unverified sprite graphics at $%06X", address));
  ASSIGN_OR_RETURN(
      auto decoded,
      gfx::lc_lz2::DecompressExact(rom.data() + SnesToPc(payload->address),
                                   payload->size, 0, zelda3::kGfxSheet3bppBytes,
                                   /*big_endian_copy=*/false));
  if (decoded.compressed_size != payload->size ||
      decoded.data.size() != zelda3::kGfxSheet3bppBytes)
    return absl::DataLossError("Invalid packed 3bpp sheet length");
  resolved = payload->address;
  return std::move(decoded.data);
}

// Catalog tiles are sheet coordinates, not OAM positions. Only combine a
// complete contiguous block whose four cells have identical sheet bindings.
absl::StatusOr<std::vector<ComparisonRow>> ComparisonRows(const Json& data) {
  if (data.contains("frame") || data.at("load_status") == "dynamic" ||
      data.at("load_status") == "override")
    return absl::FailedPreconditionError("PNG requires static OBJ bindings");
  const auto actor = data.find("compiled_source");
  const bool packed_actor =
      actor != data.end() &&
      (*actor == "FortressEnemy_Pair" || *actor == "AbyssGbcEnm_Sheet_B0");
  std::map<int, std::vector<ComparisonImage>> cells;
  for (const auto& piece : data.at("pieces")) {
    for (const auto& cell : piece.at("cells")) {
      if (!cell.contains("tile") || !cell["tile"].is_number_integer() ||
          cell["tile"] < 0 || cell["tile"] > 0x1FF)
        return absl::InvalidArgumentError("Invalid OBJ tile");
      const int tile = cell.at("tile");
      ASSIGN_OR_RETURN(auto images, ImagesForCell(cell, tile, packed_actor));
      const auto [it, added] = cells.try_emplace(tile, std::move(images));
      if (!added && it->second != images)
        return absl::InvalidArgumentError("Conflicting duplicate OBJ cells");
    }
  }
  if (cells.empty())
    return absl::FailedPreconditionError("No static OBJ cells to compare");
  std::vector<ComparisonRow> rows;
  while (!cells.empty()) {
    if (rows.size() == 16)
      return absl::ResourceExhaustedError("Select a smaller pose with --tile");
    const auto& [tile, images] = *cells.begin();
    ComparisonRow row{{tile}, images};
    auto same = [&](int t) {
      const auto it = cells.find(t);
      return it != cells.end() && it->second == images;
    };
    const bool contiguous = std::ranges::all_of(images, [tile](auto source) {
      const int base = tile % 64 + source.tile_delta;
      return (base & 15) < 15 && base < 48;
    });
    if (contiguous && same(tile + 1) && same(tile + 16) && same(tile + 17))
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
  std::map<std::pair<uint32_t, int>, std::vector<uint8_t>> pixels;
  std::map<uint32_t, uint32_t> resolved_addresses;
  int columns = 0;
  for (const auto& row : rows) {
    columns = std::max(columns, static_cast<int>(row.images.size()));
    for (const auto& image : row.images) {
      if (pixels.contains(image.key()))
        continue;
      if (image.address) {
        ASSIGN_OR_RETURN(auto planar,
                         ReadPackedSheet(rom, image.address,
                                         resolved_addresses[image.address]));
        pixels.emplace(image.key(), gfx::SnesTo8bppSheet(planar, 3));
        continue;
      }
      const int sheet = image.sheet;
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
      pixels.emplace(image.key(), gfx::SnesTo8bppSheet(planar, 3));
    }
  }

  constexpr int kScale = 12, kColumn = 216, kRow = 244;
  const int width = columns * kColumn;
  const int height = 32 + static_cast<int>(rows.size()) * kRow;
  std::vector<uint8_t> rgba(width * height * 4, 255);
  app::service::HeadlessOverlayRenderer draw(rgba, width, height);
  draw.DrawFilledRect(0, 0, width, height, 27, 32, 39, 255);
  const std::string title =
      StrFormat("ROOM %03X  ID %02X  ", report.data.at("room").get<int>(),
                report.data.at("id").get<int>());
  draw.DrawLabel(
      12, 10,
      title + (columns == 1 ? "GRAY 12X" : "STATIC ROM  GRAY 0 TO 7  12X"), 235,
      240, 248);
  Json groups = Json::array();
  int top = 32;
  for (const auto& row : rows) {
    const auto& first = row.images.front();
    Json group = {{"tiles", row.tiles},
                  {"loaded", first.sheet},
                  {"expected", Json::array()}};
    if (first.address) {
      if (first.address == kPair)
        group["packed_source"] = "FortressEnemy_Pair";
      else if (first.address == kGhost)
        group["packed_source"] = "AbyssGbcEnm_Sheet_B0";
      else
        for (const auto& resident : fortress::kResidents)
          if (first.address == resident.payload.address)
            group["packed_source"] = resident.name;
      group["packed_address"] = resolved_addresses.at(first.address);
    }
    const int side = row.tiles.size() == 4 ? 16 : 8;
    const int inset = (16 - side) * kScale / 2;
    draw.DrawLabel(12, top,
                   StrFormat("OBJ %03X  %dX%d", row.tiles.front(), side, side),
                   218, 225, 235);
    int left = 12;
    for (const auto& image : row.images) {
      const bool loaded = left == 12;
      const auto& page = pixels.at(image.key());
      const int base = row.tiles.front() % 64 + image.tile_delta;
      std::string label =
          StrFormat("%s %02X", loaded ? "LOADED" : "EXPECTED", image.sheet);
      if (!loaded)
        group["expected"].push_back(image.sheet);
      if (first.address && loaded) {
        label = first.address == kPair ? "PAIR"
                                       : StrFormat("%02X PACK", first.sheet);
      } else if (first.address) {
        group["donor_tile"] = base;
        if (image.address)
          group["donor_address"] = resolved_addresses.at(image.address);
        label = StrFormat("DONOR %02X  TILE %02X", image.sheet, base);
      }
      draw.DrawLabel(left, top + 18, label, loaded ? 255 : 147,
                     loaded ? 208 : 231, loaded ? 128 : 255);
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
    groups.push_back(std::move(group));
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
  RETURN_IF_ERROR(ReadSavedWorld(parser).status());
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
  ASSIGN_OR_RETURN(request.saved_world, ReadSavedWorld(parser));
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
