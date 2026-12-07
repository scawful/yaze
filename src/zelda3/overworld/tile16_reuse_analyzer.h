#ifndef YAZE_ZELDA3_OVERWORLD_TILE16_REUSE_ANALYZER_H_
#define YAZE_ZELDA3_OVERWORLD_TILE16_REUSE_ANALYZER_H_

#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "rom/expanded_overworld_layout_descriptor.h"

namespace yaze::zelda3 {

class Overworld;

enum class Tile16Role {
  kUnknown,
  kCliff,
  kStair,
  kWaterEdge,
};

Tile16Role ParseTile16Role(std::string_view text);
const char* Tile16RoleName(Tile16Role role);

struct Tile16ReuseAuditOptions {
  int map_id = 0;
  std::optional<int> reference_map_id;
  bool find_for_map = false;
  Tile16Role role = Tile16Role::kCliff;
  int max_candidates = 24;
  std::set<uint16_t> protected_ids;
};

struct Tile16ReuseMapInput {
  int map_id = 0;
  std::array<uint8_t, 8> static_graphics{};
  std::optional<std::array<uint8_t, 8>> reference_static_graphics;
  std::vector<gfx::Tile16> tile16_defs;
  // Optional overrides; if omitted, uses all tile8 slots directly when building
  // pixels. Matches OverworldMap::current_graphics() 64 KiB layout.
  std::vector<uint8_t> current_gfx;
  gfx::SnesPalette palette;
  // Area-local 32x32 grid in row-major order (y * 32 + x).
  std::vector<uint16_t> map_cells;
  // Optional 32x32 cells of the reference map to limit sheet-compatibility
  // counting to tiles used there.
  std::vector<uint16_t> reference_map_cells;
  std::vector<int> global_usage_counts;
  std::vector<rom::NativePageTile16Definition> page_tile16_rows;
  std::optional<std::array<uint8_t, 512>> tile8_collisions;
  std::set<uint16_t> protected_ids;
};

struct Tile16DuplicateGroup {
  uint64_t pixel_hash = 0;
  uint16_t canonical_id = 0;
  bool canonical_is_vanilla_range = false;
  bool same_tile_types = true;
  std::vector<uint16_t> member_ids;
  std::vector<uint16_t> retireable_ids;
  std::vector<uint16_t> skipped_protected_ids;
};

struct Tile16MirrorPair {
  uint16_t canonical_id = 0;
  uint16_t mirror_id = 0;
  std::string axis;  // "h", "v", or "hv"
  bool mirror_protected = false;
};

struct Tile16BrokenRef {
  uint16_t tile_id = 0;
  int map_count = 0;
  int global_count = 0;
  std::vector<int> broken_slots;
  std::array<uint8_t, 8> slot_sheets{};
};

struct Tile16ContextLeak {
  int x = 0;
  int y = 0;
  uint16_t tile_id = 0;
  std::string kind;
  std::vector<int> water_quadrants;
};

struct PageTile16AuditSummary {
  int total_rows_for_map = 0;
  int total_rows_all_pages = 0;
  std::vector<uint16_t> used_on_page;
  std::vector<uint16_t> unused_on_page;
  std::vector<uint16_t> single_use_on_page;
  std::vector<Tile16MirrorPair> mirror_pairs;
};

struct Tile16CandidateMatch {
  uint16_t tile_id = 0;
  int score = 0;
  int map_count = 0;
  int global_count = 0;
  bool sheet_compatible = false;
  bool is_vanilla_range = false;
  bool is_protected = false;
  std::string reason;
  std::array<uint16_t, 4> words{};
};

struct Tile16ReuseAuditReport {
  int map_id = 0;
  std::array<uint8_t, 8> static_graphics{};
  std::optional<std::array<uint8_t, 8>> reference_static_graphics;
  int unique_used_on_map = 0;
  int vanilla_range_used_on_map = 0;
  int expanded_used_on_map = 0;
  int total_reference_scanned = 0;
  int broken_reference_count = 0;
  std::vector<Tile16DuplicateGroup> duplicate_groups;
  std::vector<Tile16MirrorPair> mirror_pairs;
  std::vector<uint16_t> single_use_expanded_ids;
  std::vector<uint16_t> protected_ids_used_on_map;
  std::vector<Tile16BrokenRef> broken_vanilla_refs;
  std::vector<Tile16ContextLeak> context_leaks;
  PageTile16AuditSummary page_tile16;
  std::vector<Tile16CandidateMatch> role_candidates;
};

// Render one 16x16 Tile16 to 256 BGR555 pixels matching OverworldMap blockset
// layout ((gfx & 0x0F) + info.palette_ * 0x10).
std::array<uint16_t, 256> RenderTile16Bgr555(
    const gfx::Tile16& tile, std::span<const uint8_t> current_gfx,
    const gfx::SnesPalette& palette);

// Compute a 64-bit FNV-1a hash of rendered 16x16 BGR555 pixels under optional
// H/V flips.
uint64_t HashBgr555Tile(const std::array<uint16_t, 256>& pixels,
                        bool flip_h = false, bool flip_v = false);

// Analyze Tile16 reuse, pixel duplicates, H/V-mirror pairs, broken sheet
// references, page_tile16_ overrides, and context leaks from explicit inputs.
absl::StatusOr<Tile16ReuseAuditReport> AnalyzeTile16Reuse(
    const Tile16ReuseMapInput& input, const Tile16ReuseAuditOptions& options);

// Rank existing sheet-compatible Tile16 candidates for a target role on a map.
absl::StatusOr<std::vector<Tile16CandidateMatch>> FindTile16CandidatesForRole(
    const Tile16ReuseMapInput& input, Tile16Role role, int max_results);

// High-level entry point extracting live graphics, palette, tile grid, page
// overrides, and global usage counts from a loaded Overworld model.
absl::StatusOr<Tile16ReuseAuditReport> AnalyzeOverworldMapTile16Reuse(
    Overworld& overworld, const Tile16ReuseAuditOptions& options);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_TILE16_REUSE_ANALYZER_H_
