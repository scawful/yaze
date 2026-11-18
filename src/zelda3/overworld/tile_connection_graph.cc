#include "zelda3/overworld/tile_connection_graph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "util/macro.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::zelda3 {

namespace {

constexpr int kTile8Count = 0x400;
constexpr int kScreenGridDim = 32;
constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

void FnvMix16(uint64_t* h, uint16_t v) {
  *h ^= static_cast<uint8_t>(v & 0xFF);
  *h *= kFnvPrime;
  *h ^= static_cast<uint8_t>((v >> 8) & 0xFF);
  *h *= kFnvPrime;
}

std::pair<int, int> EdgeQuadrantPair(CardinalDir dir) {
  switch (dir) {
    case CardinalDir::kNorth:
      return {0, 1};
    case CardinalDir::kEast:
      return {1, 3};
    case CardinalDir::kSouth:
      return {2, 3};
    case CardinalDir::kWest:
      return {0, 2};
  }
  return {0, 1};
}

int WorldIndexForMap(int map_id) {
  if (map_id >= kSpecialWorldMapIdStart)
    return 2;
  if (map_id >= kDarkWorldMapIdStart)
    return 1;
  return 0;
}

struct QuadWithBorder {
  ResolvedQuadChr chr;
  std::array<std::array<uint16_t, 8>, 4> edges{};  // [N, E, S, W] 8px colors
  bool has_pixels = false;
};

struct ResolvedTileProfile {
  uint16_t tile_id = 0;
  bool is_page_override = false;
  bool all_valid = false;
  bool all_zero_blank = false;
  gfx::Tile16 definition;
  std::array<QuadWithBorder, 4> quads;
};

struct ResolvedMapContext {
  int map_id = 0;
  int source_map_id = 0;
  int map_count = 0;
  const OverworldMap* resolved_map = nullptr;
  std::vector<gfx::Tile16> effective_defs;
  std::vector<bool> page_overridden;
  std::array<uint8_t, kNumTileTypes> tile_types{};
};

absl::StatusOr<ResolvedMapContext> PrepareMapContext(Overworld& overworld,
                                                     int map_id) {
  if (!overworld.is_loaded()) {
    return absl::FailedPreconditionError("Overworld is not loaded");
  }
  const int map_count =
      std::min(static_cast<int>(overworld.overworld_maps().size()),
               overworld.materialized_map_count());
  if (map_id < 0 || map_id >= map_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Map ID 0x%02X out of range (0..0x%02X)", map_id,
                        std::max(0, map_count - 1)));
  }
  const auto* map = overworld.overworld_map(map_id);
  if (!map) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Overworld map 0x%02X unavailable", map_id));
  }
  const int source_map =
      map->uses_native_screen_appearance() ? map_id : map->parent();
  if (overworld.rom() != nullptr) {
    // Only fail if ROM graphics build actually errors when game_data exists;
    // headless synthetic Overworlds without full ROM assets keep built state.
    if (map->game_data() != nullptr) {
      RETURN_IF_ERROR(overworld.EnsureMapBuilt(source_map));
    } else {
      (void)overworld.EnsureMapBuilt(source_map);
    }
  }
  const auto* resolved = overworld.overworld_map(source_map);
  if (!resolved) {
    resolved = map;
  }

  ResolvedMapContext ctx;
  ctx.map_id = map_id;
  ctx.source_map_id = source_map;
  ctx.map_count = map_count;
  ctx.resolved_map = resolved;
  ctx.effective_defs = overworld.Tiles16ForMap(map_id);
  ctx.page_overridden.assign(ctx.effective_defs.size(), false);
  for (const auto& row : overworld.page_tile16()) {
    if (row.map_id == map_id && row.tile_id < ctx.page_overridden.size()) {
      ctx.page_overridden[row.tile_id] = true;
    }
  }
  ctx.tile_types = overworld.all_tiles_types();
  return ctx;
}

QuadWithBorder ResolveSingleQuad(
    const OverworldMap& resolved_map,
    const std::array<uint8_t, kNumTileTypes>& types,
    const gfx::TileInfo& info) {
  QuadWithBorder out;
  auto& chr = out.chr;
  chr.tile8_id = info.id_;
  chr.slot = info.id_ / 64;
  chr.local_chr = info.id_ % 64;
  chr.palette = info.palette_;
  chr.flip_x = info.horizontal_mirror_;
  chr.flip_y = info.vertical_mirror_;
  if (info.id_ < types.size()) {
    chr.tile_type = types[info.id_];
  }

  if (resolved_map.game_data() != nullptr) {
    const auto src = resolved_map.GraphicsSourceForCharacter(info.id_);
    chr.source_kind = src.kind;
    chr.sheet_id = src.sheet;
    chr.high_palette_half = src.high_palette_half;
    chr.sheet_override = src.sheet_override;
    chr.valid =
        (src.kind != OverworldMap::GraphicsCharacterSource::Kind::kNone);
  } else {
    chr.valid = info.id_ < kTile8Count;
    chr.sheet_id = resolved_map.static_graphics(chr.slot);
    chr.high_palette_half = OverworldMap::SlotUsesHighPaletteHalf(chr.slot);
  }

  const auto& gfx = resolved_map.current_graphics();
  const auto& palette = resolved_map.current_palette();
  if (gfx.size() >= 0x10000 && info.id_ < kTile8Count) {
    out.has_pixels = true;
    const size_t src_base = static_cast<size_t>(info.id_ / 0x10) * 0x400 +
                            static_cast<size_t>(info.id_ % 0x10) * 0x08;
    uint64_t h_all = kFnvOffset;
    uint64_t h_n = kFnvOffset;
    uint64_t h_e = kFnvOffset;
    uint64_t h_s = kFnvOffset;
    uint64_t h_w = kFnvOffset;

    for (int ty = 0; ty < 8; ++ty) {
      const int sy = info.vertical_mirror_ ? 7 - ty : ty;
      for (int tx = 0; tx < 8; ++tx) {
        const int sx = info.horizontal_mirror_ ? 7 - tx : tx;
        const uint8_t nibble = gfx[src_base + sy * 0x80 + sx] & 0x0F;
        const size_t pal_idx =
            static_cast<size_t>(info.palette_ & 0x07) * 16 + nibble;
        const uint16_t color = pal_idx < palette.size()
                                   ? palette[pal_idx].snes()
                                   : static_cast<uint16_t>(pal_idx);
        FnvMix16(&h_all, color);
        if (ty == 0) {
          out.edges[static_cast<int>(CardinalDir::kNorth)][tx] = color;
          FnvMix16(&h_n, color);
        }
        if (tx == 7) {
          out.edges[static_cast<int>(CardinalDir::kEast)][ty] = color;
          FnvMix16(&h_e, color);
        }
        if (ty == 7) {
          out.edges[static_cast<int>(CardinalDir::kSouth)][tx] = color;
          FnvMix16(&h_s, color);
        }
        if (tx == 0) {
          out.edges[static_cast<int>(CardinalDir::kWest)][ty] = color;
          FnvMix16(&h_w, color);
        }
      }
    }
    chr.pixel_hash = h_all;
    chr.edge_north_hash = h_n;
    chr.edge_east_hash = h_e;
    chr.edge_south_hash = h_s;
    chr.edge_west_hash = h_w;
  }
  return out;
}

ResolvedTileProfile BuildTileProfile(const ResolvedMapContext& ctx,
                                     uint16_t tile_id) {
  ResolvedTileProfile p;
  p.tile_id = tile_id;
  if (tile_id >= ctx.effective_defs.size()) {
    return p;
  }
  p.is_page_override = ctx.page_overridden[tile_id];
  p.definition = ctx.effective_defs[tile_id];
  p.all_valid = true;
  p.all_zero_blank = true;
  for (int q = 0; q < 4; ++q) {
    const auto& info = Tile16QuadrantInfo(p.definition, q);
    if (gfx::TileInfoToWord(info) != 0) {
      p.all_zero_blank = false;
    }
    p.quads[q] = ResolveSingleQuad(*ctx.resolved_map, ctx.tile_types, info);
    if (!p.quads[q].chr.valid) {
      p.all_valid = false;
    }
  }
  return p;
}

bool SameResolvedSheetChr(const ResolvedQuadChr& a, const ResolvedQuadChr& b) {
  if (!a.valid || !b.valid)
    return false;
  if (a.sheet_id >= 0 && b.sheet_id >= 0) {
    return a.sheet_id == b.sheet_id && a.local_chr == b.local_chr;
  }
  return a.tile8_id == b.tile8_id;
}

bool IsSheetGridContinuation(const ResolvedQuadChr& anchor,
                             const ResolvedQuadChr& cand, CardinalDir dir) {
  if (!anchor.valid || !cand.valid)
    return false;
  const int a_row = anchor.local_chr / 16;
  const int c_row = cand.local_chr / 16;
  const int a_col = anchor.local_chr % 16;
  const int c_col = cand.local_chr % 16;
  const bool same_sheet = (anchor.sheet_id >= 0 && cand.sheet_id >= 0)
                              ? (anchor.sheet_id == cand.sheet_id)
                              : (anchor.slot == cand.slot);
  if (!same_sheet)
    return false;

  switch (dir) {
    case CardinalDir::kSouth:
      return !anchor.flip_y && !cand.flip_y && a_col == c_col &&
             c_row == a_row + 1;
    case CardinalDir::kNorth:
      return !anchor.flip_y && !cand.flip_y && a_col == c_col &&
             c_row + 1 == a_row;
    case CardinalDir::kEast:
      return !anchor.flip_x && !cand.flip_x && a_row == c_row &&
             c_col == a_col + 1;
    case CardinalDir::kWest:
      return !anchor.flip_x && !cand.flip_x && a_row == c_row &&
             c_col + 1 == a_col;
  }
  return false;
}

bool IsMirrorPair(const ResolvedQuadChr& a, const ResolvedQuadChr& b,
                  CardinalDir dir) {
  if (!SameResolvedSheetChr(a, b) || a.palette != b.palette)
    return false;
  if (dir == CardinalDir::kEast || dir == CardinalDir::kWest) {
    return a.flip_x != b.flip_x && a.flip_y == b.flip_y;
  }
  return a.flip_y != b.flip_y && a.flip_x == b.flip_x;
}

struct SeamCounts {
  int global = 0;
  int same_area = 0;
  int same_map = 0;
};

struct PairStep {
  int dx = 0;
  int dy = 0;
};

PairStep StepForDir(CardinalDir dir) {
  switch (dir) {
    case CardinalDir::kNorth:
      return {0, -1};
    case CardinalDir::kEast:
      return {1, 0};
    case CardinalDir::kSouth:
      return {0, 1};
    case CardinalDir::kWest:
      return {-1, 0};
  }
  return {0, 0};
}

// Counts empirical neighbor occurrences across all materialized screens for
// each constrained anchor direction.
std::array<std::unordered_map<uint16_t, SeamCounts>, 4> CollectEmpiricalSeams(
    Overworld& overworld, const ResolvedMapContext& ctx,
    const NeighborTileConstraints& constraints) {
  std::array<std::unordered_map<uint16_t, SeamCounts>, 4> result;
  const uint8_t target_gfx = ctx.resolved_map->area_graphics();

  for (int m = 0; m < ctx.map_count; ++m) {
    const int world = WorldIndexForMap(m);
    const auto& grid = overworld.GetMapTiles(world);
    const int local = m % kNumMapsPerWorld;
    const int x0 = (local % 8) * kScreenGridDim;
    const int y0 = (local / 8) * kScreenGridDim;
    if (x0 + kScreenGridDim > static_cast<int>(grid.size()))
      continue;

    const auto* screen_map = overworld.overworld_map(m);
    const bool same_area =
        screen_map != nullptr && screen_map->area_graphics() == target_gfx;
    const bool same_map = (m == ctx.map_id);

    // Remember constraint mapping: `constraints.north = N` means N sits to the
    // NORTH of our target cell, so from N looking SOUTH (`kSouth`) we see
    // our target candidate!
    const std::array<std::optional<uint16_t>, 4> anchors = {
        constraints.north, constraints.east, constraints.south,
        constraints.west};

    for (int x = 0; x < kScreenGridDim; ++x) {
      if (y0 + kScreenGridDim > static_cast<int>(grid[x0 + x].size()))
        continue;
      for (int y = 0; y < kScreenGridDim; ++y) {
        const uint16_t cell_tile = grid[x0 + x][y0 + y];
        for (int cdir = 0; cdir < 4; ++cdir) {
          if (!anchors[cdir].has_value())
            continue;
          const auto dir_from_cell = static_cast<CardinalDir>(cdir);
          const auto step = StepForDir(dir_from_cell);
          const int nx = x + step.dx;
          const int ny = y + step.dy;
          if (nx < 0 || nx >= kScreenGridDim || ny < 0 || ny >= kScreenGridDim)
            continue;
          if (grid[x0 + nx][y0 + ny] == *anchors[cdir]) {
            auto& entry = result[cdir][cell_tile];
            ++entry.global;
            if (same_area)
              ++entry.same_area;
            if (same_map)
              ++entry.same_map;
          }
        }
      }
    }
  }
  return result;
}

struct EdgeEvaluation {
  float score = 0.0f;
  uint32_t bond_flags = kBondNone;
  int seam_pixel_matches = 0;
};

// Scores `cand` placed in direction `dir_from_anchor` relative to `anchor`.
EdgeEvaluation EvaluateDirectionalBond(const ResolvedTileProfile& anchor,
                                       const ResolvedTileProfile& cand,
                                       CardinalDir dir_from_anchor,
                                       const SeamCounts& seams) {
  EdgeEvaluation eval;
  const auto [aq0_idx, aq1_idx] = EdgeQuadrantPair(dir_from_anchor);
  const auto [cq0_idx, cq1_idx] =
      EdgeQuadrantPair(OppositeDir(dir_from_anchor));
  const auto [cand_far0_idx, cand_far1_idx] = EdgeQuadrantPair(dir_from_anchor);

  const auto& aq0 = anchor.quads[aq0_idx];
  const auto& aq1 = anchor.quads[aq1_idx];
  const auto& cq0 = cand.quads[cq0_idx];
  const auto& cq1 = cand.quads[cq1_idx];
  const auto& cf0 = cand.quads[cand_far0_idx];
  const auto& cf1 = cand.quads[cand_far1_idx];

  const int anchor_edge_idx = static_cast<int>(dir_from_anchor);
  const int cand_edge_idx = static_cast<int>(OppositeDir(dir_from_anchor));

  const std::array<std::pair<const QuadWithBorder*, const QuadWithBorder*>, 2>
      pairs = {{{&aq0, &cq0}, {&aq1, &cq1}}};
  const std::array<const QuadWithBorder*, 2> cand_far = {&cf0, &cf1};

  int exact_pairs = 0;
  int strip_pairs = 0;
  int mirror_pairs = 0;
  int type_pairs = 0;
  int palette_pairs = 0;
  int total_edge_pixels = 0;

  for (int i = 0; i < 2; ++i) {
    const auto& a = *pairs[i].first;
    const auto& c = *pairs[i].second;
    const auto& cf = *cand_far[i];

    const bool same_pal = (a.chr.palette == c.chr.palette);
    if (same_pal) {
      ++palette_pairs;
      eval.score += 3.0f;
    }

    const bool same_chr = SameResolvedSheetChr(a.chr, c.chr);
    const bool same_pixel_hash =
        a.has_pixels && c.has_pixels && a.chr.pixel_hash == c.chr.pixel_hash;
    const bool same_seam_edge_hash =
        a.has_pixels && c.has_pixels &&
        ((dir_from_anchor == CardinalDir::kSouth &&
          a.chr.edge_south_hash == c.chr.edge_north_hash) ||
         (dir_from_anchor == CardinalDir::kNorth &&
          a.chr.edge_north_hash == c.chr.edge_south_hash) ||
         (dir_from_anchor == CardinalDir::kEast &&
          a.chr.edge_east_hash == c.chr.edge_west_hash) ||
         (dir_from_anchor == CardinalDir::kWest &&
          a.chr.edge_west_hash == c.chr.edge_east_hash));

    if ((same_chr && same_pal) || same_pixel_hash || same_seam_edge_hash) {
      ++exact_pairs;
    }

    if (IsSheetGridContinuation(a.chr, c.chr, dir_from_anchor) && same_pal) {
      ++strip_pairs;
      eval.score += 18.0f;
    } else if (same_chr && same_pal &&
               (SameResolvedSheetChr(c.chr, cf.chr) ||
                IsSheetGridContinuation(c.chr, cf.chr, dir_from_anchor))) {
      ++strip_pairs;
      eval.score += 14.0f;
    }

    if (IsMirrorPair(a.chr, c.chr, dir_from_anchor)) {
      ++mirror_pairs;
    }

    if (a.chr.tile_type == c.chr.tile_type) {
      ++type_pairs;
    }

    if (a.has_pixels && c.has_pixels) {
      const auto& a_row = a.edges[anchor_edge_idx];
      const auto& c_row = c.edges[cand_edge_idx];
      for (int p = 0; p < 8; ++p) {
        if (a_row[p] == c_row[p]) {
          ++total_edge_pixels;
        }
      }
    }
  }

  eval.seam_pixel_matches = total_edge_pixels;
  if (exact_pairs > 0) {
    eval.bond_flags |= kExactEdgeTile8;
    eval.score += (exact_pairs == 2) ? 26.0f : 11.0f;
  }

  // Full-tile mirror closure catches cases like [0x387, HFlip(0x387)] where
  // inner corners touch cleanly even when quadrants inside one tile differ.
  const auto full_mirror_check = [&]() -> bool {
    const gfx::Tile16 mirrored = (dir_from_anchor == CardinalDir::kEast ||
                                  dir_from_anchor == CardinalDir::kWest)
                                     ? HorizontalFlipTile16(anchor.definition)
                                     : VerticalFlipTile16(anchor.definition);
    for (int q = 0; q < 4; ++q) {
      const auto& expected_info = Tile16QuadrantInfo(mirrored, q);
      const auto& actual_info = Tile16QuadrantInfo(cand.definition, q);
      const int exp_slot = expected_info.id_ / 64;
      const int exp_chr = expected_info.id_ % 64;
      const auto& cq = cand.quads[q].chr;
      if (cq.palette != expected_info.palette_ ||
          cq.flip_x != expected_info.horizontal_mirror_ ||
          cq.flip_y != expected_info.vertical_mirror_) {
        return false;
      }
      if (cq.sheet_id >= 0 && anchor.quads[q].chr.sheet_id >= 0) {
        const auto& aq_src =
            anchor
                .quads[(dir_from_anchor == CardinalDir::kEast ||
                        dir_from_anchor == CardinalDir::kWest)
                           ? (q ^ 1)
                           : (q ^ 2)]
                .chr;
        if (cq.sheet_id != aq_src.sheet_id ||
            cq.local_chr != aq_src.local_chr) {
          return false;
        }
      } else if (actual_info.id_ != expected_info.id_ || cq.slot != exp_slot ||
                 cq.local_chr != exp_chr) {
        return false;
      }
    }
    return true;
  };

  if (mirror_pairs > 0 || full_mirror_check()) {
    eval.bond_flags |= kMirrorClosureTile8;
    eval.score +=
        full_mirror_check() ? 32.0f : (mirror_pairs == 2 ? 24.0f : 12.0f);
  }

  if (strip_pairs > 0 ||
      (total_edge_pixels >= 12 && palette_pairs == 2 && !cand.all_zero_blank)) {
    eval.bond_flags |= kContinuedStripTile8;
    eval.score += static_cast<float>(total_edge_pixels) * 0.75f;
  } else if (total_edge_pixels > 0) {
    eval.score += static_cast<float>(total_edge_pixels) * 0.35f;
  }

  if (seams.global > 0) {
    eval.bond_flags |= kEmpiricalMapSeam;
    eval.score += 12.0f * std::log2(1.0f + static_cast<float>(seams.global));
    eval.score += 14.0f * std::log2(1.0f + static_cast<float>(seams.same_area));
    if (seams.same_map > 0) {
      eval.score +=
          8.0f + 4.0f * std::log2(1.0f + static_cast<float>(seams.same_map));
    }
  }

  if (type_pairs > 0) {
    if (type_pairs == 2) {
      eval.bond_flags |= kTileTypeCompatible;
      eval.score += 14.0f;
    } else {
      eval.score += 5.0f;
    }
  }

  return eval;
}

absl::StatusOr<TileConnectionQueryResult> SolveWithProfiles(
    Overworld& overworld, const ResolvedMapContext& ctx,
    const NeighborTileConstraints& constraints,
    std::optional<uint16_t> anchor_tile_id, std::optional<CardinalDir> dir,
    std::optional<uint16_t> current_cell_tile_id, int top_k) {
  if (constraints.empty()) {
    return absl::InvalidArgumentError(
        "Tile connection solver requires at least one neighbor constraint");
  }
  if (top_k <= 0) {
    top_k = 16;
  }

  // Convert constraints ("neighbor in direction D from cell") into anchor
  // profiles and anchor->cell direction (`OppositeDir(D)`).
  std::array<std::optional<ResolvedTileProfile>, 4> anchor_profiles;
  std::array<std::optional<uint16_t>, 4> raw_constraints = {
      constraints.north, constraints.east, constraints.south, constraints.west};
  bool any_anchor_blank = false;
  for (int i = 0; i < 4; ++i) {
    if (!raw_constraints[i].has_value())
      continue;
    if (*raw_constraints[i] >= ctx.effective_defs.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Neighbor Tile16 0x%04X out of range", *raw_constraints[i]));
    }
    anchor_profiles[i] = BuildTileProfile(ctx, *raw_constraints[i]);
    if (anchor_profiles[i]->all_zero_blank) {
      any_anchor_blank = true;
    }
  }

  const auto seams_by_dir = CollectEmpiricalSeams(overworld, ctx, constraints);

  TileConnectionQueryResult result;
  result.map_id = ctx.map_id;
  result.source_map_id = ctx.source_map_id;
  result.anchor_tile_id = anchor_tile_id;
  result.dir = dir;
  result.constraints = constraints;
  result.current_cell_tile_id = current_cell_tile_id;

  if (dir.has_value()) {
    const int anchor_slot = static_cast<int>(OppositeDir(*dir));
    if (anchor_profiles[anchor_slot].has_value()) {
      for (int q = 0; q < 4; ++q) {
        result.anchor_quadrants[q] = anchor_profiles[anchor_slot]->quads[q].chr;
      }
    }
  }

  std::vector<TileConnectionCandidate> candidates;
  const int tile_count = static_cast<int>(ctx.effective_defs.size());
  for (int tid = 0; tid < tile_count; ++tid) {
    const auto cand_profile = BuildTileProfile(ctx, static_cast<uint16_t>(tid));
    ++result.candidates_evaluated;
    if (!cand_profile.all_valid) {
      ++result.rejected_broken_slots;
      continue;
    }

    TileConnectionCandidate cand;
    cand.tile_id = static_cast<uint16_t>(tid);
    cand.is_page_override = cand_profile.is_page_override;
    cand.definition = cand_profile.definition;
    for (int q = 0; q < 4; ++q) {
      cand.quadrants[q] = cand_profile.quads[q].chr;
    }

    bool any_seam = false;
    int max_seam_pixels = 0;
    for (int cdir = 0; cdir < 4; ++cdir) {
      if (!anchor_profiles[cdir].has_value())
        continue;
      const auto dir_to_cand = OppositeDir(static_cast<CardinalDir>(cdir));
      SeamCounts seams;
      if (auto it = seams_by_dir[cdir].find(cand.tile_id);
          it != seams_by_dir[cdir].end()) {
        seams = it->second;
      }
      if (seams.global > 0) {
        any_seam = true;
      }
      cand.empirical_seam_count += seams.global;
      cand.same_area_seam_count += seams.same_area;
      cand.same_map_seam_count += seams.same_map;

      const auto eval = EvaluateDirectionalBond(
          *anchor_profiles[cdir], cand_profile, dir_to_cand, seams);
      cand.score += eval.score;
      cand.bond_flags |= eval.bond_flags;
      max_seam_pixels = std::max(max_seam_pixels, eval.seam_pixel_matches);
    }
    cand.seam_pixel_matches = max_seam_pixels;

    // Skip completely empty 0x0000-like tiles unless empirically placed or
    // explicitly matching a blank anchor.
    if (cand_profile.all_zero_blank && !any_seam && !any_anchor_blank) {
      continue;
    }

    if (cand.bond_flags != kBondNone || any_seam || cand.score > 10.0f) {
      candidates.push_back(std::move(cand));
    }
  }

  std::stable_sort(
      candidates.begin(), candidates.end(),
      [](const TileConnectionCandidate& a, const TileConnectionCandidate& b) {
        if (a.score != b.score)
          return a.score > b.score;
        if (a.empirical_seam_count != b.empirical_seam_count)
          return a.empirical_seam_count > b.empirical_seam_count;
        return a.tile_id < b.tile_id;
      });

  if (static_cast<int>(candidates.size()) > top_k) {
    candidates.resize(static_cast<size_t>(top_k));
  }
  result.candidates = std::move(candidates);
  return result;
}

}  // namespace

const char* CardinalDirName(CardinalDir dir) {
  switch (dir) {
    case CardinalDir::kNorth:
      return "north";
    case CardinalDir::kEast:
      return "east";
    case CardinalDir::kSouth:
      return "south";
    case CardinalDir::kWest:
      return "west";
  }
  return "north";
}

absl::StatusOr<CardinalDir> ParseCardinalDir(std::string_view text) {
  const std::string lower = absl::AsciiStrToLower(text);
  if (lower == "n" || lower == "north")
    return CardinalDir::kNorth;
  if (lower == "e" || lower == "east")
    return CardinalDir::kEast;
  if (lower == "s" || lower == "south")
    return CardinalDir::kSouth;
  if (lower == "w" || lower == "west")
    return CardinalDir::kWest;
  return absl::InvalidArgumentError(absl::StrFormat(
      "Unknown cardinal direction '%s' (expected n|e|s|w)", text));
}

CardinalDir OppositeDir(CardinalDir dir) {
  switch (dir) {
    case CardinalDir::kNorth:
      return CardinalDir::kSouth;
    case CardinalDir::kEast:
      return CardinalDir::kWest;
    case CardinalDir::kSouth:
      return CardinalDir::kNorth;
    case CardinalDir::kWest:
      return CardinalDir::kEast;
  }
  return CardinalDir::kSouth;
}

std::vector<std::string> TileBondFlagNames(uint32_t bond_flags) {
  std::vector<std::string> names;
  if (bond_flags & kExactEdgeTile8)
    names.emplace_back("exact_edge_tile8");
  if (bond_flags & kContinuedStripTile8)
    names.emplace_back("continued_strip_tile8");
  if (bond_flags & kMirrorClosureTile8)
    names.emplace_back("mirror_closure_tile8");
  if (bond_flags & kEmpiricalMapSeam)
    names.emplace_back("empirical_map_seam");
  if (bond_flags & kTileTypeCompatible)
    names.emplace_back("tile_type_compatible");
  return names;
}

absl::StatusOr<std::array<ResolvedQuadChr, 4>> ResolveTile16Quadrants(
    Overworld& overworld, int map_id, uint16_t tile_id) {
  ASSIGN_OR_RETURN(const auto ctx, PrepareMapContext(overworld, map_id));
  if (tile_id >= ctx.effective_defs.size()) {
    return absl::OutOfRangeError(
        absl::StrFormat("Tile16 0x%04X out of range (count %zu)", tile_id,
                        ctx.effective_defs.size()));
  }
  const auto profile = BuildTileProfile(ctx, tile_id);
  std::array<ResolvedQuadChr, 4> quads{};
  for (int q = 0; q < 4; ++q) {
    quads[q] = profile.quads[q].chr;
  }
  return quads;
}

absl::StatusOr<TileConnectionQueryResult> RankDirectionalConnections(
    Overworld& overworld, int map_id, uint16_t anchor_tile16, CardinalDir dir,
    int top_k) {
  ASSIGN_OR_RETURN(const auto ctx, PrepareMapContext(overworld, map_id));
  NeighborTileConstraints constraints;
  // Query asks: "which candidate C goes in direction `dir` of `anchor_tile16`?"
  // That means `anchor_tile16` sits at `OppositeDir(dir)` relative to C.
  switch (OppositeDir(dir)) {
    case CardinalDir::kNorth:
      constraints.north = anchor_tile16;
      break;
    case CardinalDir::kEast:
      constraints.east = anchor_tile16;
      break;
    case CardinalDir::kSouth:
      constraints.south = anchor_tile16;
      break;
    case CardinalDir::kWest:
      constraints.west = anchor_tile16;
      break;
  }
  return SolveWithProfiles(overworld, ctx, constraints, anchor_tile16, dir,
                           std::nullopt, top_k);
}

absl::StatusOr<TileConnectionQueryResult> SolveCellConnections(
    Overworld& overworld, int map_id, int area_x, int area_y, int top_k) {
  ASSIGN_OR_RETURN(const auto ctx, PrepareMapContext(overworld, map_id));
  const auto* map = overworld.overworld_map(map_id);
  const int parent_map = map != nullptr ? map->parent() : map_id;
  const auto* parent = overworld.overworld_map(parent_map);
  int area_cols = 1;
  int area_rows = 1;
  if (parent != nullptr) {
    switch (parent->area_size()) {
      case AreaSizeEnum::LargeArea:
        area_cols = 2;
        area_rows = 2;
        break;
      case AreaSizeEnum::WideArea:
        area_cols = 2;
        break;
      case AreaSizeEnum::TallArea:
        area_rows = 2;
        break;
      case AreaSizeEnum::SmallArea:
      default:
        break;
    }
  }
  const int area_w = area_cols * kScreenGridDim;
  const int area_h = area_rows * kScreenGridDim;
  if (area_x < 0 || area_x >= area_w || area_y < 0 || area_y >= area_h) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Coordinates (%d, %d) outside map 0x%02X area span %dx%d", area_x,
        area_y, map_id, area_w, area_h));
  }

  const int world = WorldIndexForMap(parent_map);
  const auto& grid = overworld.GetMapTiles(world);
  const int parent_local = parent_map % kNumMapsPerWorld;
  const int wx = (parent_local % 8) * kScreenGridDim + area_x;
  const int wy = (parent_local / 8) * kScreenGridDim + area_y;
  if (wx < 0 || wx >= static_cast<int>(grid.size()) || wy < 0 ||
      wy >= static_cast<int>(grid[wx].size())) {
    return absl::FailedPreconditionError(
        "Overworld tile grid not loaded for cell lookup");
  }

  const int screen_id =
      parent_map + (area_x / kScreenGridDim) + (area_y / kScreenGridDim) * 8;
  ASSIGN_OR_RETURN(const auto screen_ctx,
                   PrepareMapContext(overworld, screen_id));

  NeighborTileConstraints constraints;
  if (area_y > 0)
    constraints.north = grid[wx][wy - 1];
  if (area_x + 1 < area_w && wx + 1 < static_cast<int>(grid.size()))
    constraints.east = grid[wx + 1][wy];
  if (area_y + 1 < area_h && wy + 1 < static_cast<int>(grid[wx].size()))
    constraints.south = grid[wx][wy + 1];
  if (area_x > 0)
    constraints.west = grid[wx - 1][wy];

  return SolveWithProfiles(overworld, screen_ctx, constraints, std::nullopt,
                           std::nullopt, grid[wx][wy], top_k);
}

absl::StatusOr<TileConnectionQueryResult> SolveCellConnections(
    Overworld& overworld, int map_id,
    const NeighborTileConstraints& constraints, int top_k) {
  ASSIGN_OR_RETURN(const auto ctx, PrepareMapContext(overworld, map_id));
  return SolveWithProfiles(overworld, ctx, constraints, std::nullopt,
                           std::nullopt, std::nullopt, top_k);
}

}  // namespace yaze::zelda3
