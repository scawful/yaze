#include "zelda3/overworld/tile16_reuse_analyzer.h"

#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_metadata.h"
#include "zelda3/overworld/tile16_usage_index.h"

namespace yaze::zelda3 {

namespace {

constexpr int kVanillaTile16Limit = 0x400;
constexpr int kTilesPerMapSide = 32;
constexpr int kSlotTile8Count = 64;
constexpr int kNumStaticSlots = 8;
constexpr int kSlot7FirstTile8 = 7 * kSlotTile8Count;  // 0x1C0 (animated/water)

uint64_t Fnv1aStep(uint64_t h, uint16_t value) {
  h ^= (value & 0xFFu);
  h *= 1099511628211ULL;
  h ^= ((value >> 8) & 0xFFu);
  h *= 1099511628211ULL;
  return h;
}

bool IsTileWaterChar(const gfx::TileInfo& info) {
  const int t8 = info.id_ & 0x1FF;
  return t8 >= kSlot7FirstTile8;
}

bool IsCliffWallChar(const gfx::TileInfo& info) {
  const int t8 = info.id_ & 0x1FF;
  // Slots 0..1 hold vanilla/base terrain + cliffs/grass chars (0x00..0x7F),
  // excluding plain grass 0x0A0 (slot 2) and water slot 7 (>=0x1C0).
  return t8 < 0x80 && t8 != 0x00;
}

std::vector<int> MapCountsFromGrid(const Tile16ReuseMapInput& input) {
  std::vector<int> counts(input.tile16_defs.size(), 0);
  for (uint16_t tid : input.map_cells) {
    if (tid < counts.size()) {
      ++counts[tid];
    }
  }
  return counts;
}

int GlobalCountFor(const Tile16ReuseMapInput& input,
                   const std::vector<int>& map_counts, uint16_t tid) {
  if (tid < input.global_usage_counts.size()) {
    return input.global_usage_counts[tid];
  }
  return tid < map_counts.size() ? map_counts[tid] : 0;
}

bool HasSameTileTypes(const Tile16ReuseMapInput& input, uint16_t a,
                      uint16_t b) {
  if (!input.tile8_collisions.has_value() || a >= input.tile16_defs.size() ||
      b >= input.tile16_defs.size()) {
    return true;
  }
  const auto& col = *input.tile8_collisions;
  const auto& ta = input.tile16_defs[a];
  const auto& tb = input.tile16_defs[b];
  for (int q = 0; q < 4; ++q) {
    const int idx_a = Tile16QuadrantInfo(ta, q).id_ & 0x1FF;
    const int idx_b = Tile16QuadrantInfo(tb, q).id_ & 0x1FF;
    if (col[static_cast<size_t>(idx_a)] != col[static_cast<size_t>(idx_b)]) {
      return false;
    }
  }
  return true;
}

std::vector<int> BrokenSlotsForTile(const Tile16ReuseMapInput& input,
                                    const gfx::Tile16& tile) {
  std::vector<int> broken;
  if (!input.reference_static_graphics.has_value()) {
    return broken;
  }
  const auto& ref = *input.reference_static_graphics;
  std::array<bool, kNumStaticSlots> seen{};
  for (int q = 0; q < 4; ++q) {
    const int t8 = Tile16QuadrantInfo(tile, q).id_ & 0x1FF;
    const int slot = t8 / kSlotTile8Count;
    if (slot >= 0 && slot < kNumStaticSlots && !seen[slot] &&
        input.static_graphics[slot] != ref[slot]) {
      seen[slot] = true;
      broken.push_back(slot);
    }
  }
  return broken;
}

std::array<uint16_t, 4> TileWords(const gfx::Tile16& tile) {
  return {
      gfx::TileInfoToWord(tile.tile0_),
      gfx::TileInfoToWord(tile.tile1_),
      gfx::TileInfoToWord(tile.tile2_),
      gfx::TileInfoToWord(tile.tile3_),
  };
}

int HorizontalSymmetryScore(const std::array<uint16_t, 256>& pixels) {
  int row_variance = 0;
  int horiz_stripes = 0;
  for (int y = 0; y < 16; ++y) {
    bool uniform_pairs = true;
    int changes = 0;
    for (int x = 1; x < 16; ++x) {
      if (pixels[static_cast<size_t>(y * 16 + x)] !=
          pixels[static_cast<size_t>(y * 16 + x - 1)]) {
        ++changes;
      }
    }
    if (changes <= 2) {
      ++horiz_stripes;
    }
    if (y > 0) {
      int row_diff = 0;
      for (int x = 0; x < 16; ++x) {
        if (pixels[static_cast<size_t>(y * 16 + x)] !=
            pixels[static_cast<size_t>((y - 1) * 16 + x)]) {
          ++row_diff;
        }
      }
      if (row_diff >= 4) {
        ++row_variance;
      }
    }
    (void)uniform_pairs;
  }
  if (horiz_stripes >= 6 && row_variance >= 3) {
    return horiz_stripes * 2 + row_variance;
  }
  return 0;
}

bool HasHorizontalEdgeContrast(const std::array<uint16_t, 256>& pixels) {
  int distinct = 0;
  std::set<uint16_t> colors;
  for (uint16_t p : pixels) {
    if (colors.insert(p).second) {
      ++distinct;
      if (distinct >= 2) {
        return true;
      }
    }
  }
  return false;
}

const OverworldBlockset& WorldTilesForMap(Overworld& overworld, int map_id,
                                          int* local_map) {
  if (map_id >= kSpecialWorldMapIdStart) {
    *local_map = map_id - kSpecialWorldMapIdStart;
    return overworld.GetMapTiles(2);
  }
  if (map_id >= kDarkWorldMapIdStart) {
    *local_map = map_id - kDarkWorldMapIdStart;
    return overworld.GetMapTiles(1);
  }
  *local_map = map_id;
  return overworld.GetMapTiles(0);
}

std::vector<uint16_t> ExtractMapCells(Overworld& overworld, int map_id) {
  int local_map = 0;
  const auto& world = WorldTilesForMap(overworld, map_id, &local_map);
  constexpr int kMapsPerRow = 8;
  const int x0 = (local_map % kMapsPerRow) * kTilesPerMapSide;
  const int y0 = (local_map / kMapsPerRow) * kTilesPerMapSide;
  std::vector<uint16_t> cells(kTilesPerMapSide * kTilesPerMapSide, 0);
  for (int y = 0; y < kTilesPerMapSide; ++y) {
    const int wy = y0 + y;
    for (int x = 0; x < kTilesPerMapSide; ++x) {
      const int wx = x0 + x;
      if (wx >= 0 && wx < static_cast<int>(world.size()) && wy >= 0 &&
          wy < static_cast<int>(world[static_cast<size_t>(wx)].size())) {
        cells[static_cast<size_t>(y * kTilesPerMapSide + x)] =
            world[static_cast<size_t>(wx)][static_cast<size_t>(wy)];
      }
    }
  }
  return cells;
}

std::vector<int> ComputeGlobalUsageCounts(Overworld& overworld,
                                          size_t num_tiles) {
  std::vector<int> counts(num_tiles, 0);
  const int map_count = overworld.materialized_map_count();
  for (int m = 0; m < map_count; ++m) {
    int local_map = 0;
    const auto& world = WorldTilesForMap(overworld, m, &local_map);
    AccumulateTile16MapUsage(world, local_map, &counts);
  }
  return counts;
}

std::array<uint8_t, 8> StaticSheetsFromMap(const OverworldMap& map) {
  std::array<uint8_t, 8> sheets{};
  for (int slot = 0; slot < kNumStaticSlots; ++slot) {
    sheets[slot] = map.static_graphics(slot);
  }
  return sheets;
}

void AuditPageTile16Rows(
    const Tile16ReuseMapInput& input, const std::vector<int>& map_counts,
    const std::unordered_map<uint16_t, uint64_t>& pixel_hashes,
    const std::unordered_map<uint16_t, uint64_t>& hflip_hashes,
    PageTile16AuditSummary* out) {
  out->total_rows_all_pages = static_cast<int>(input.page_tile16_rows.size());
  std::vector<uint16_t> page_ids;
  for (const auto& row : input.page_tile16_rows) {
    if (row.map_id != input.map_id) {
      continue;
    }
    ++out->total_rows_for_map;
    page_ids.push_back(row.tile_id);
    const int c = row.tile_id < map_counts.size() ? map_counts[row.tile_id] : 0;
    if (c == 0) {
      out->unused_on_page.push_back(row.tile_id);
    } else {
      out->used_on_page.push_back(row.tile_id);
      if (c == 1) {
        out->single_use_on_page.push_back(row.tile_id);
      }
    }
  }
  std::sort(page_ids.begin(), page_ids.end());
  for (size_t i = 0; i < page_ids.size(); ++i) {
    const uint16_t a = page_ids[i];
    const auto ha = pixel_hashes.find(a);
    if (ha == pixel_hashes.end()) {
      continue;
    }
    for (size_t j = i + 1; j < page_ids.size(); ++j) {
      const uint16_t b = page_ids[j];
      const auto pb = pixel_hashes.find(b);
      if (pb != pixel_hashes.end() && ha->second == pb->second) {
        continue;
      }
      const auto hfb = hflip_hashes.find(b);
      if (hfb != hflip_hashes.end() && ha->second == hfb->second) {
        out->mirror_pairs.push_back(
            {a, b, "h", input.protected_ids.contains(b)});
      }
    }
  }
}

void DetectContextLeaks(const Tile16ReuseMapInput& input,
                        std::vector<Tile16ContextLeak>* out) {
  if (input.map_cells.size() != kTilesPerMapSide * kTilesPerMapSide) {
    return;
  }
  auto has_adjacent_dry_tile = [&](int x, int y) {
    static constexpr int kDx[4] = {-1, 1, 0, 0};
    static constexpr int kDy[4] = {0, 0, -1, 1};
    for (int d = 0; d < 4; ++d) {
      const int nx = x + kDx[d];
      const int ny = y + kDy[d];
      if (nx < 0 || nx >= kTilesPerMapSide || ny < 0 ||
          ny >= kTilesPerMapSide) {
        continue;
      }
      const uint16_t nid =
          input.map_cells[static_cast<size_t>(ny * kTilesPerMapSide + nx)];
      if (nid >= input.tile16_defs.size()) {
        continue;
      }
      bool all_dry = true;
      for (int q = 0; q < 4; ++q) {
        if (IsTileWaterChar(Tile16QuadrantInfo(input.tile16_defs[nid], q))) {
          all_dry = false;
          break;
        }
      }
      if (all_dry) {
        return true;
      }
    }
    return false;
  };

  for (int y = 0; y < kTilesPerMapSide; ++y) {
    for (int x = 0; x < kTilesPerMapSide; ++x) {
      const uint16_t tid =
          input.map_cells[static_cast<size_t>(y * kTilesPerMapSide + x)];
      if (tid >= input.tile16_defs.size()) {
        continue;
      }
      const auto& tile = input.tile16_defs[tid];
      std::vector<int> water_quads;
      bool has_dry_quad = false;
      for (int q = 0; q < 4; ++q) {
        if (IsTileWaterChar(Tile16QuadrantInfo(tile, q))) {
          water_quads.push_back(q);
        } else {
          has_dry_quad = true;
        }
      }
      if (!water_quads.empty() && has_dry_quad && has_adjacent_dry_tile(x, y)) {
        // Check specifically if a dry grass tile (palette >= 6 / 0x0A0) shares a
        // tile with slot-7 water.
        bool has_grass_quad = false;
        for (int q = 0; q < 4; ++q) {
          const auto& qi = Tile16QuadrantInfo(tile, q);
          if ((qi.id_ & 0x1FF) == 0x0A0 ||
              (qi.id_ >= 0x40 && qi.id_ < 0x80 && !IsTileWaterChar(qi))) {
            has_grass_quad = true;
          }
        }
        if (has_grass_quad && water_quads.size() <= 2) {
          out->push_back({x, y, tid, "slot7_water_with_dry_terrain",
                          std::move(water_quads)});
        }
      }
    }
  }
}

}  // namespace

Tile16Role ParseTile16Role(std::string_view text) {
  const std::string lower = absl::AsciiStrToLower(text);
  if (lower == "cliff" || lower == "cliffs") {
    return Tile16Role::kCliff;
  }
  if (lower == "stair" || lower == "stairs") {
    return Tile16Role::kStair;
  }
  if (lower == "water-edge" || lower == "water_edge" || lower == "water") {
    return Tile16Role::kWaterEdge;
  }
  return Tile16Role::kUnknown;
}

const char* Tile16RoleName(Tile16Role role) {
  switch (role) {
    case Tile16Role::kCliff:
      return "cliff";
    case Tile16Role::kStair:
      return "stair";
    case Tile16Role::kWaterEdge:
      return "water-edge";
    case Tile16Role::kUnknown:
      return "unknown";
  }
  return "unknown";
}

std::array<uint16_t, 256> RenderTile16Bgr555(
    const gfx::Tile16& tile, std::span<const uint8_t> current_gfx,
    const gfx::SnesPalette& palette) {
  std::array<uint16_t, 256> out{};
  if (current_gfx.empty()) {
    return out;
  }
  static constexpr int kQx[4] = {0, 8, 0, 8};
  static constexpr int kQy[4] = {0, 0, 8, 8};
  for (int q = 0; q < 4; ++q) {
    const gfx::TileInfo& info = Tile16QuadrantInfo(tile, q);
    const size_t src_base = static_cast<size_t>(info.id_ / 0x10) * 0x400 +
                            static_cast<size_t>(info.id_ % 0x10) * 0x08;
    if (src_base + 7 * 0x80 + 8 > current_gfx.size()) {
      continue;
    }
    const uint8_t pal_base =
        static_cast<uint8_t>((info.palette_ & 0x07) * 0x10);
    for (int y = 0; y < 8; ++y) {
      const int dst_y = kQy[q] + (info.vertical_mirror_ ? (7 - y) : y);
      const size_t src_row = src_base + static_cast<size_t>(y) * 0x80;
      for (int x = 0; x < 8; ++x) {
        const int dst_x = kQx[q] + (info.horizontal_mirror_ ? (7 - x) : x);
        const uint8_t pal_idx =
            static_cast<uint8_t>((current_gfx[src_row + x] & 0x0F) + pal_base);
        out[static_cast<size_t>(dst_y * 16 + dst_x)] =
            pal_idx < palette.size() ? palette[pal_idx].snes() : 0;
      }
    }
  }
  return out;
}

uint64_t HashBgr555Tile(const std::array<uint16_t, 256>& pixels, bool flip_h,
                        bool flip_v) {
  uint64_t h = 14695981039346656037ULL;
  for (int y = 0; y < 16; ++y) {
    const int sy = flip_v ? (15 - y) : y;
    for (int x = 0; x < 16; ++x) {
      const int sx = flip_h ? (15 - x) : x;
      h = Fnv1aStep(h, pixels[static_cast<size_t>(sy * 16 + sx)]);
    }
  }
  return h;
}

absl::StatusOr<std::vector<Tile16CandidateMatch>> FindTile16CandidatesForRole(
    const Tile16ReuseMapInput& input, Tile16Role role, int max_results) {
  if (role == Tile16Role::kUnknown) {
    return absl::InvalidArgumentError(
        "Unknown role: expected cliff, stair, or water-edge");
  }
  if (max_results <= 0) {
    return std::vector<Tile16CandidateMatch>{};
  }
  const auto map_counts = MapCountsFromGrid(input);
  std::vector<Tile16CandidateMatch> matches;

  for (size_t i = 0; i < input.tile16_defs.size(); ++i) {
    const uint16_t tid = static_cast<uint16_t>(i);
    const auto& tile = input.tile16_defs[i];
    const auto broken = BrokenSlotsForTile(input, tile);
    const bool sheet_ok = broken.empty();

    int cliff_quads = 0;
    int water_quads = 0;
    int non_zero_quads = 0;
    for (int q = 0; q < 4; ++q) {
      const auto& qi = Tile16QuadrantInfo(tile, q);
      if (qi.id_ != 0) {
        ++non_zero_quads;
      }
      if (IsCliffWallChar(qi)) {
        ++cliff_quads;
      }
      if (IsTileWaterChar(qi)) {
        ++water_quads;
      }
    }
    if (non_zero_quads == 0) {
      continue;
    }

    const auto pixels =
        RenderTile16Bgr555(tile, input.current_gfx, input.palette);
    if (!input.current_gfx.empty() && !HasHorizontalEdgeContrast(pixels)) {
      continue;
    }

    int score = 0;
    std::string reason;
    if (role == Tile16Role::kCliff) {
      if (cliff_quads == 0 || water_quads >= 3) {
        continue;
      }
      score += cliff_quads * 20;
      if (water_quads == 0) {
        score += 15;
      }
      reason = absl::StrFormat("%d cliff quadrant(s)", cliff_quads);
    } else if (role == Tile16Role::kStair) {
      const int sym =
          input.current_gfx.empty() ? 0 : HorizontalSymmetryScore(pixels);
      // Allow structural fallback when graphics aren't loaded (e.g., synthetic
      // metadata checks): repeating/mirrored halves on stair patterns.
      const bool mirrored_halves = tile.tile0_.id_ == tile.tile1_.id_ &&
                                   tile.tile2_.id_ == tile.tile3_.id_ &&
                                   tile.tile0_.id_ != 0;
      if (sym == 0 && !mirrored_halves) {
        continue;
      }
      score += sym * 4 + (mirrored_halves ? 25 : 0);
      reason =
          sym > 0 ? absl::StrFormat("step-striped horizontal texture (%d)", sym)
                  : "symmetric stair quadrant pattern";
    } else if (role == Tile16Role::kWaterEdge) {
      if (water_quads == 0 || water_quads == 4) {
        continue;
      }
      score += water_quads * 15 + cliff_quads * 15;
      reason = absl::StrFormat("%d water + %d terrain edge quadrant(s)",
                               water_quads, 4 - water_quads);
    }

    if (!sheet_ok) {
      score -= 100;
      reason += " (broken ref slot)";
    } else {
      score += 40;
    }
    if (tid < kVanillaTile16Limit) {
      score += 20;
    }
    const int mc = tid < map_counts.size() ? map_counts[tid] : 0;
    const int gc = GlobalCountFor(input, map_counts, tid);
    if (mc > 0) {
      score += 15;
    }
    score += std::min(gc, 30);

    matches.push_back({tid, score, mc, gc, sheet_ok, tid < kVanillaTile16Limit,
                       input.protected_ids.contains(tid), reason,
                       TileWords(tile)});
  }

  std::sort(matches.begin(), matches.end(),
            [](const Tile16CandidateMatch& a, const Tile16CandidateMatch& b) {
              if (a.score != b.score) {
                return a.score > b.score;
              }
              if (a.global_count != b.global_count) {
                return a.global_count > b.global_count;
              }
              return a.tile_id < b.tile_id;
            });
  if (static_cast<int>(matches.size()) > max_results) {
    matches.resize(static_cast<size_t>(max_results));
  }
  return matches;
}

absl::StatusOr<Tile16ReuseAuditReport> AnalyzeTile16Reuse(
    const Tile16ReuseMapInput& input, const Tile16ReuseAuditOptions& options) {
  Tile16ReuseAuditReport report;
  report.map_id = input.map_id;
  report.static_graphics = input.static_graphics;
  report.reference_static_graphics = input.reference_static_graphics;

  const auto map_counts = MapCountsFromGrid(input);
  std::vector<uint16_t> used_ids;
  for (size_t i = 0; i < input.tile16_defs.size() && i < map_counts.size();
       ++i) {
    if (map_counts[i] == 0) {
      continue;
    }
    const uint16_t tid = static_cast<uint16_t>(i);
    used_ids.push_back(tid);
    ++report.unique_used_on_map;
    if (tid < kVanillaTile16Limit) {
      ++report.vanilla_range_used_on_map;
    } else {
      ++report.expanded_used_on_map;
      if (GlobalCountFor(input, map_counts, tid) == 1 &&
          !input.protected_ids.contains(tid)) {
        report.single_use_expanded_ids.push_back(tid);
      }
    }
    if (input.protected_ids.contains(tid)) {
      report.protected_ids_used_on_map.push_back(tid);
    }
  }

  // Hash rendered BGR555 pixels for all definitions needed (used on map +
  // page_tile16 overrides + <0x400 existing candidates).
  const std::set<uint16_t> used_set(used_ids.begin(), used_ids.end());
  std::set<uint16_t> hash_ids(used_set.begin(), used_set.end());
  for (const auto& row : input.page_tile16_rows) {
    if (row.map_id == input.map_id && row.tile_id < input.tile16_defs.size()) {
      hash_ids.insert(row.tile_id);
    }
  }
  for (size_t i = 0; i < input.tile16_defs.size() &&
                     i < static_cast<size_t>(kVanillaTile16Limit);
       ++i) {
    const auto broken = BrokenSlotsForTile(input, input.tile16_defs[i]);
    if (broken.empty()) {
      hash_ids.insert(static_cast<uint16_t>(i));
    }
  }

  std::unordered_map<uint16_t, uint64_t> pixel_hashes;
  std::unordered_map<uint16_t, uint64_t> hflip_hashes;
  std::unordered_map<uint16_t, uint64_t> vflip_hashes;
  std::unordered_map<uint16_t, uint64_t> hvflip_hashes;
  std::map<uint64_t, std::vector<uint16_t>> by_hash;

  const bool has_loaded_gfx =
      !input.current_gfx.empty() &&
      std::any_of(input.current_gfx.begin(), input.current_gfx.end(),
                  [](uint8_t b) { return b != 0; });
  auto hash_words = [](const gfx::Tile16& t) {
    uint64_t h = 14695981039346656037ULL;
    for (uint16_t w : TileWords(t)) {
      h = Fnv1aStep(h, w);
    }
    return h;
  };

  for (uint16_t tid : hash_ids) {
    const auto& tile = input.tile16_defs[tid];
    // Skip completely zero unused <0x400 placeholder definitions unless used.
    if (!used_set.contains(tid) && tid < kVanillaTile16Limit &&
        TileWords(tile) == std::array<uint16_t, 4>{0, 0, 0, 0}) {
      continue;
    }
    uint64_t h = 0, hh = 0, vh = 0, hvh = 0;
    if (has_loaded_gfx) {
      const auto pixels =
          RenderTile16Bgr555(tile, input.current_gfx, input.palette);
      h = HashBgr555Tile(pixels, false, false);
      hh = HashBgr555Tile(pixels, true, false);
      vh = HashBgr555Tile(pixels, false, true);
      hvh = HashBgr555Tile(pixels, true, true);
    } else {
      h = hash_words(tile);
      hh = hash_words(HorizontalFlipTile16(tile));
      vh = hash_words(VerticalFlipTile16(tile));
      hvh = hash_words(HorizontalFlipTile16(VerticalFlipTile16(tile)));
    }
    pixel_hashes[tid] = h;
    hflip_hashes[tid] = hh;
    vflip_hashes[tid] = vh;
    hvflip_hashes[tid] = hvh;
    by_hash[h].push_back(tid);
  }

  // Group duplicate sets touching >=1 used tile on this map and >=2 members.
  for (const auto& [h, members] : by_hash) {
    if (members.size() < 2) {
      continue;
    }
    int used_members = 0;
    for (uint16_t m : members) {
      if (used_set.contains(m)) {
        ++used_members;
      }
    }
    if (used_members == 0) {
      continue;
    }
    // Canonical preference: protected/vanilla first, then highest global use,
    // then lowest ID.
    uint16_t canonical = members.front();
    auto score_canonical = [&](uint16_t id) {
      const bool vanilla = id < kVanillaTile16Limit;
      const int gc = GlobalCountFor(input, map_counts, id);
      const bool used_here = used_set.contains(id);
      return std::tuple<bool, bool, int, uint16_t>{
          vanilla, used_here, gc, static_cast<uint16_t>(0xFFFF - id)};
    };
    for (uint16_t m : members) {
      if (score_canonical(m) > score_canonical(canonical)) {
        canonical = m;
      }
    }
    Tile16DuplicateGroup group;
    group.pixel_hash = h;
    group.canonical_id = canonical;
    group.canonical_is_vanilla_range = canonical < kVanillaTile16Limit;
    group.member_ids = members;
    for (uint16_t m : members) {
      if (!HasSameTileTypes(input, canonical, m)) {
        group.same_tile_types = false;
      }
      if (m == canonical || !used_set.contains(m)) {
        continue;
      }
      if (input.protected_ids.contains(m)) {
        group.skipped_protected_ids.push_back(m);
      } else {
        group.retireable_ids.push_back(m);
      }
    }
    // Report groups that have >=2 used members OR >=1 used member matching an
    // existing <0x400 equivalent (so bespoke 0x529 == <0x400 0x084 surfaces!).
    if (!group.retireable_ids.empty() || !group.skipped_protected_ids.empty()) {
      report.duplicate_groups.push_back(std::move(group));
    }
  }

  // Detect H/V/HV mirror pairs among tiles used on this map.
  for (size_t i = 0; i < used_ids.size(); ++i) {
    const uint16_t a = used_ids[i];
    const uint64_t ha = pixel_hashes[a];
    for (size_t j = i + 1; j < used_ids.size(); ++j) {
      const uint16_t b = used_ids[j];
      // Exact duplicates (including self-symmetric ones) belong in
      // duplicate_groups, not mirror_pairs.
      if (ha == pixel_hashes[b]) {
        continue;
      }
      if (ha == hflip_hashes[b]) {
        report.mirror_pairs.push_back(
            {a, b, "h", input.protected_ids.contains(b)});
      } else if (ha == vflip_hashes[b]) {
        report.mirror_pairs.push_back(
            {a, b, "v", input.protected_ids.contains(b)});
      } else if (ha == hvflip_hashes[b]) {
        report.mirror_pairs.push_back(
            {a, b, "hv", input.protected_ids.contains(b)});
      }
    }
  }

  // Sheet compatibility across reference map's used tiles (or <0x400 defs).
  if (input.reference_static_graphics.has_value()) {
    std::set<uint16_t> ref_ids;
    if (!input.reference_map_cells.empty()) {
      for (uint16_t tid : input.reference_map_cells) {
        if (tid < input.tile16_defs.size()) {
          ref_ids.insert(tid);
        }
      }
    } else {
      const size_t limit = std::min(input.tile16_defs.size(),
                                    static_cast<size_t>(kVanillaTile16Limit));
      for (size_t i = 0; i < limit; ++i) {
        const auto& t = input.tile16_defs[i];
        if (t.tile0_.id_ != 0 || t.tile1_.id_ != 0 || t.tile2_.id_ != 0 ||
            t.tile3_.id_ != 0) {
          ref_ids.insert(static_cast<uint16_t>(i));
        }
      }
    }
    for (uint16_t tid : ref_ids) {
      const auto& t = input.tile16_defs[tid];
      ++report.total_reference_scanned;
      auto broken = BrokenSlotsForTile(input, t);
      if (!broken.empty()) {
        ++report.broken_reference_count;
        if (map_counts[tid] > 0 || report.broken_vanilla_refs.size() < 64) {
          report.broken_vanilla_refs.push_back(
              {tid, map_counts[tid], GlobalCountFor(input, map_counts, tid),
               std::move(broken), input.static_graphics});
        }
      }
    }
  }

  AuditPageTile16Rows(input, map_counts, pixel_hashes, hflip_hashes,
                      &report.page_tile16);
  DetectContextLeaks(input, &report.context_leaks);

  if (options.find_for_map) {
    ASSIGN_OR_RETURN(report.role_candidates,
                     FindTile16CandidatesForRole(input, options.role,
                                                 options.max_candidates));
  }
  return report;
}

absl::StatusOr<Tile16ReuseAuditReport> AnalyzeOverworldMapTile16Reuse(
    Overworld& overworld, const Tile16ReuseAuditOptions& options) {
  const int map_count = overworld.materialized_map_count();
  if (options.map_id < 0 || options.map_id >= map_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Map 0x%02X is out of range", options.map_id));
  }
  RETURN_IF_ERROR(overworld.EnsureMapBuilt(options.map_id));
  const auto* map = overworld.overworld_map(options.map_id);
  if (map == nullptr) {
    return absl::InternalError("Target overworld map missing after build");
  }

  Tile16ReuseMapInput input;
  input.map_id = options.map_id;
  input.static_graphics = StaticSheetsFromMap(*map);
  input.tile16_defs = overworld.Tiles16ForMap(options.map_id);
  input.current_gfx = map->current_graphics();
  input.palette = map->current_palette();
  input.map_cells = ExtractMapCells(overworld, options.map_id);
  input.global_usage_counts =
      ComputeGlobalUsageCounts(overworld, input.tile16_defs.size());
  input.page_tile16_rows = overworld.page_tile16();
  input.protected_ids = options.protected_ids;

  if (auto collisions = overworld.GetTile8CollisionTypes(options.map_id);
      collisions.ok()) {
    input.tile8_collisions = *collisions;
  }

  if (options.reference_map_id.has_value()) {
    const int ref_id = *options.reference_map_id;
    if (ref_id < 0 || ref_id >= map_count) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Reference map 0x%02X is out of range", ref_id));
    }
    RETURN_IF_ERROR(overworld.EnsureMapBuilt(ref_id));
    if (const auto* ref_map = overworld.overworld_map(ref_id);
        ref_map != nullptr) {
      input.reference_static_graphics = StaticSheetsFromMap(*ref_map);
      input.reference_map_cells = ExtractMapCells(overworld, ref_id);
    }
  }

  return AnalyzeTile16Reuse(input, options);
}

}  // namespace yaze::zelda3
