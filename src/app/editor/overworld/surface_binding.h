#ifndef YAZE_APP_EDITOR_OVERWORLD_SURFACE_BINDING_H_
#define YAZE_APP_EDITOR_OVERWORLD_SURFACE_BINDING_H_

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "app/editor/overworld/minish_terrain.h"
#include "app/editor/overworld/plan_art_store.h"
#include "app/editor/overworld/ui/navigation/oosv_draft.h"
#include "rom/snes.h"
#include "zelda3/overworld/fly_locations.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor::plan_art {

// Navigation may follow a pixel-only edit. Saved drawings and pending
// commands still require their original full Surface identity.
struct SubscreenPick {
  Surface target;
  int cell;
  int quadrant;
  std::string assignment;

  // Navigation may follow pixel edits, but never a different cursor.
  bool SameSelection(const SubscreenPick& other) const {
    return cell == other.cell && quadrant == other.quadrant &&
           target.Key() == other.target.Key() && !assignment.empty() &&
           assignment == other.assignment;
  }

  bool Refresh(const SurfacePlane& fresh, const std::string& current) {
    if (!fresh.Ready() || !target.Valid() || target.kind == Surface::Kind::kMinish ||
        cell < 0 || cell >= 1024 || quadrant < 0 || quadrant >= 4 ||
        current.empty() || current != assignment ||
        fresh.target.Key() != target.Key())
      return false;
    target = fresh.target;
    return true;
  }
};

// Captured at the gesture boundary, never from the ordinary overworld grid.
// View transforms do not change the document. Pixels and cell ownership do.
inline std::string PixelDigest(const std::vector<uint8_t>& bytes) {
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

inline absl::Status BindRenderedSource(
    SurfacePlane& out, const zelda3::OverworldMap& map,
    std::span<const gfx::Tile16> definitions, nlohmann::json identity,
    std::string* assignment = nullptr) {
  if (map.current_graphics().size() < 8 * 4096 ||
      map.current_palette().size() < 128)
    return absl::FailedPreconditionError("Graphics or palette unresolved");
  std::vector<int> slots, colors;
  for (int i = 0; i < 8; ++i) {
    const int id = map.GraphicsSlotHasSource(i) ? map.static_graphics(i) : -1;
    slots.push_back(id);
    if (id >= 0)
      out.sheets.push_back(id);
  }
  if (map.animated_sheet())
    out.sheets.push_back(map.animated_sheet());
  for (size_t i = 0; i < 128; ++i)
    colors.push_back(map.current_palette()[i].snes());
  std::string words;
  words.reserve(out.tiles.size() * 8);
  for (const auto id : out.tiles) {
    if (id < 0 || static_cast<size_t>(id) >= definitions.size())
      return absl::DataLossError("Drawing references an unavailable Tile16");
    for (const auto& tile : definitions[id].tiles_info) {
      const auto word = gfx::TileInfoToWord(tile);
      words.push_back(static_cast<char>(word & 255));
      words.push_back(static_cast<char>(word >> 8));
    }
  }
  out.palette = map.render_main_palette();
  identity["page"] = out.target.page;
  identity["source"] = out.target.source;
  identity["background"] = out.target.background;
  identity["weather"] = out.target.weather;
  identity["phase"] = map.game_state();
  identity["palette"] = out.palette;
  identity["slots"] = slots;
  identity["animation"] = map.animated_sheet();
  identity["colors"] = colors;
  identity["cells"] = out.tiles;
  identity["words"] = core::ComputeSourceArtifactSha256(words);
  if (assignment) {
    // The image itself changes on Apply. Keep bank, colors, placement,
    // phase, aliases, words and original backing in the history check.
    auto binding = identity;
    binding.erase("host_pixels");
    *assignment = core::ComputeSourceArtifactSha256(binding.dump());
  }
  identity["graphics"] = core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(map.current_graphics().data()), 8 * 4096));
  out.target.source_sha256 = core::ComputeSourceArtifactSha256(identity.dump());
  if (!out.Ready())
    return absl::InvalidArgumentError("Unknown drawing source");
  return absl::OkStatus();
}

// A picked Tile16 may be a brush that has not yet been painted on this
// page. The page digest intentionally covers only its placed definitions.
inline std::array<uint16_t, 4> PickedTileWords(const gfx::Tile16& tile) {
  std::array<uint16_t, 4> words{};
  for (size_t i = 0; i < words.size(); ++i)
    words[i] = gfx::TileInfoToWord(tile.tiles_info[i]);
  return words;
}

inline absl::StatusOr<SurfacePlane> BindMinishPage(
    const MinishTerrain& document, const zelda3::OverworldMap& resolved,
    std::span<const gfx::Tile16> definitions, std::string* assignment = nullptr) {
  const auto* page = document.page();
  if (!page)
    return absl::FailedPreconditionError("Choose a Minish project page");
  const int id = document.map_id();
  SurfacePlane out{{Surface::Kind::kMinish, id, id, false, false, {}},
                      std::vector<int>(page->tiles.begin(), page->tiles.end()), -1, {}};
  const auto& look = page->look;
  nlohmann::json identity{{"kind", "minish-project-v1"},
                          {"dark", look.dark}, {"look", look.sheets},
                          {"main", look.main_palette}, {"set", look.palette_set},
                          {"animated", look.animated}};
  auto status = BindRenderedSource(out, resolved, definitions, std::move(identity), assignment);
  if (!status.ok())
    return status;
  return out;
}

// Resolve only the supported ambient snow selector. A symbol address alone
// cannot establish that the loaded project still implements this variant.
struct SnowSource {
  uint16_t id;
  uint8_t tier;
  bool operator==(const SnowSource&) const = default;
};

inline std::optional<SnowSource> ResolveSnowSource(
    const zelda3::FlySymbolLookup& symbols, std::span<const uint8_t> bytes,
    int host) {
  if (!symbols || host < 0)
    return std::nullopt;
  const auto table = symbols("Oracle_Weather_BiomeClass");
  const auto end = symbols("Oracle_Weather_BiomeClassEnd");
  const auto snow = symbols("Oracle_Weather_IsAmbientSnowHere");
  const auto no = symbols("Oracle_Weather_IsAmbientSnowHere_no");
  const auto ambient = symbols("Oracle_Weather_CarryClearIfRain_check_ambient");
  const auto clear = symbols("Oracle_Weather_CarryClearIfRain_not_rain");
  const auto eligible = symbols("Oracle_Weather_AmbientEligible");
  const auto rejected = symbols("Oracle_Weather_AmbientEligible_no");
  if (!eligible || !rejected)
    return std::nullopt;
  if (!table || !end || !snow || !no || !ambient || !clear)
    return std::nullopt;
  const auto range = [&](uint32_t start, uint32_t finish) {
    return start < finish && finish <= 0xffffff && (start & 0x8000) &&
           start >> 16 == finish >> 16 && (start >> 16 & 0x7f) < 0x7e &&
           SnesToPc(start) + (finish - start) <= bytes.size();
  };
  if (!range(*table, *end) || *end - *table > 256 ||
      static_cast<uint32_t>(host) >= *end - *table ||
      !range(*eligible, *rejected) || *rejected - *eligible != 26 ||
      (*eligible >> 16) != (*snow >> 16) ||
      !range(*snow, *no) || *no - *snow != 35 ||
      !range(*ambient, *clear) || *clear - *ambient != 20 ||
      (*snow >> 16) != (*ambient >> 16))
    return std::nullopt;
  const auto rule = bytes.subspan(SnesToPc(*snow), 35);
  const auto choice = bytes.subspan(SnesToPc(*ambient), 20);
  const auto word = [](auto v, size_t at) {
    return static_cast<uint16_t>(v[at] | (v[at + 1] << 8));
  };
  // The area limit used by the runtime must match the symbol extent.
  const auto gate = bytes.subspan(SnesToPc(*eligible), 26);
  if (gate[4] != 0xa5 || gate[5] != 0x8a || gate[6] != 0xc9 ||
      gate[7] != *end - *table || gate[8] != 0xb0 || gate[9] != 16 ||
      rule[12] != 0x20 || word(rule, 13) != (*eligible & 0xffff))
    return std::nullopt;
  // CMP tier / BCC no / LDX area / LDA biome,X / CMP class / BEQ yes.
  if (rule[21] != 0xc9 || rule[22] > 3 || rule[23] != 0x90 ||
      rule[24] != 10 || rule[25] != 0xa6 || rule[26] != 0x8a ||
      rule[27] != 0xbf || (word(rule, 28) | (uint32_t(rule[30]) << 16)) != *table ||
      rule[31] != 0xc9 || rule[33] != 0xf0 || rule[34] != 2 ||
      bytes[SnesToPc(*table) + host] != rule[32])
    return std::nullopt;
  // JSR snow / BCC clear / REP / PLY / PLX / LDX overlay / PLP / SEC / RTL.
  if (choice[5] != 0x20 || word(choice, 6) != (*snow & 0xffff) ||
      choice[8] != 0x90 || choice[9] != 10 || choice[10] != 0xc2 ||
      choice[11] != 0x10 || choice[12] != 0x7a || choice[13] != 0xfa ||
      choice[14] != 0xa2 || choice[17] != 0x28 || choice[18] != 0x38 ||
      choice[19] != 0x6b || word(choice, 15) == 0xff)
    return std::nullopt;
  return SnowSource{word(choice, 15), rule[22]};
}

// Legacy BG1 reads a region of the shared world grid, in host graphics.
// A failed relocated decode never grants permission to use this path.
inline absl::StatusOr<std::vector<int>> LegacyCells(
    int host, int screen, int count, const zelda3::OverworldBlockset& grid) {
  if (host < 0 || host >= count || screen < 0 || screen >= count ||
      screen == host || screen != zelda3::SubscreenOverlayScreen(screen))
    return absl::FailedPreconditionError("No legacy subscreen on this host");
  const size_t left = (screen & 7) * 32;
  const size_t top = ((screen & 0x3f) / 8) * 32;
  if (grid.size() < left + 32)
    return absl::DataLossError("Missing legacy screen columns");
  std::vector<int> cells(1024);
  for (size_t x = 0; x < 32; ++x) {
    const auto& column = grid[left + x];
    if (column.size() < top + 32)
      return absl::DataLossError("Missing legacy screen rows");
    for (size_t y = 0; y < 32; ++y)
      cells[y * 32 + x] = column[top + y];
  }
  return cells;
}

inline absl::StatusOr<SurfacePlane> BindLegacyPage(
    const zelda3::OverworldMap& host, int count,
    const zelda3::OverworldBlockset& grid,
    std::span<const gfx::Tile16> definitions, std::string* assignment = nullptr) {
  if (!host.is_built() || host.bitmap_data().size() != 512 * 512)
    return absl::FailedPreconditionError("Host graphics unavailable");
  const auto id = host.render_subscreen_overlay();
  const int screen = zelda3::SubscreenOverlayScreen(id);
  auto cells = LegacyCells(host.index(), screen, count, grid);
  if (!cells.ok())
    return cells.status();
  SurfacePlane out{{Surface::Kind::kLegacy, host.index(), screen,
                     host.effective_subscreen_is_background(), false, {}},
                   std::move(*cells), -1, {}};
  nlohmann::json identity{{"kind", "legacy-v1"}, {"parent", host.parent()},
                          {"assignment", id},
                          {"host_pixels", PixelDigest(host.bitmap_data())}};
  auto status = BindRenderedSource(out, host, definitions, std::move(identity), assignment);
  if (!status.ok())
    return status;
  return out;
}

inline absl::StatusOr<SurfacePlane> BindRelocatedPage(
    const zelda3::OverworldMap& host, const OosvDraft& draft,
    const OosvSource& fresh, bool weather, bool preview,
    std::span<const gfx::Tile32> blocks,
    std::span<const gfx::Tile16> definitions, std::string* assignment = nullptr) {
  if (fresh != draft.source || draft.painting() || !host.is_built() ||
      host.bitmap_data().size() != 512 * 512 ||
      (!weather && !preview && host.render_subscreen_overlay() != fresh.id))
    return absl::FailedPreconditionError("Subscreen changed. Keep the draft.");
  const auto placement = (weather || preview)
      ? zelda3::SubscreenLayerPlacement::kAuto
      : host.subscreen_layer_placement();
  const bool background = placement == zelda3::SubscreenLayerPlacement::kAuto
      ? (fresh.profile[7] & zelda3::kOosvProfileFlagBackdropOnly) != 0
      : placement == zelda3::SubscreenLayerPlacement::kBackground;
  SurfacePlane out{{Surface::Kind::kRelocated, host.index(), fresh.id,
                       background, weather, {}}, std::vector<int>(1024), -1, {}};
  for (size_t i = 0; i < draft.cells.size(); ++i) {
    const auto id = draft.cells[i];
    if (id >= blocks.size())
      return absl::DataLossError("Missing subscreen Map32 definition");
    const auto& block = blocks[id];
    const size_t at = i / 16 * 64 + i % 16 * 2;
    out.tiles[at] = block.tile0_;
    out.tiles[at + 1] = block.tile1_;
    out.tiles[at + 32] = block.tile2_;
    out.tiles[at + 33] = block.tile3_;
  }
  nlohmann::json identity{{"kind", "relocated-v1"}, {"parent", host.parent()},
      {"high", fresh.high}, {"low", fresh.low}, {"profile", fresh.profile},
      {"high_users", fresh.high_users}, {"low_users", fresh.low_users},
      {"original", fresh.cells}, {"draft", draft.cells},
      {"host_pixels", PixelDigest(host.bitmap_data())}};
  auto status = BindRenderedSource(out, host, definitions, std::move(identity), assignment);
  if (!status.ok())
    return status;
  return out;
}
}  // namespace yaze::editor::plan_art
#endif
