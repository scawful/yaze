#include "zelda3/overworld/overworld_terrain_io.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/gfx/util/compression.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/transaction.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/overworld/oosv_overlay_table.h"
#include "zelda3/overworld/overworld_allocation.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {
namespace {

using Plane = std::vector<uint8_t>;

absl::StatusOr<rom::WriteFence> StorageFence(
    const OverworldTerrainStorage& storage, size_t image_size) {
  if ((storage.map_count != 160 && storage.map_count != 192) ||
      storage.stream_regions.empty() || image_size > 0x400000) {
    return absl::InvalidArgumentError(
        "Invalid overworld terrain capacity/storage");
  }
  auto ranges = storage.stream_regions;
  ranges.push_back({storage.high_table_pc,
                    storage.high_table_pc + storage.map_count * 3,
                    "terrain high pointers"});
  ranges.push_back({storage.low_table_pc,
                    storage.low_table_pc + storage.map_count * 3,
                    "terrain low pointers"});
  if (storage.native_prefix) {
    const auto& prefix = *storage.native_prefix;
    if (prefix.map_count != 160 || prefix.map_count > storage.map_count) {
      return absl::InvalidArgumentError("Invalid native terrain prefix count");
    }
    ranges.push_back({prefix.high_table_pc,
                      prefix.high_table_pc + prefix.map_count * 3,
                      "native high pointers"});
    ranges.push_back({prefix.low_table_pc,
                      prefix.low_table_pc + prefix.map_count * 3,
                      "native low pointers"});
  }
  rom::WriteFence fence;
  rom::WriteFence all_storage;
  for (const auto& range : ranges) {
    if (range.start >= range.end || range.end > image_size) {
      return absl::OutOfRangeError("Overworld terrain storage outside ROM");
    }
    RETURN_IF_ERROR(fence.Allow(range.start, range.end, range.label));
    RETURN_IF_ERROR(all_storage.Allow(range.start, range.end, range.label));
  }
  for (const auto& range : storage.read_only_stream_regions) {
    if (range.start >= range.end || range.end > image_size) {
      return absl::OutOfRangeError("Read-only terrain storage outside ROM");
    }
    RETURN_IF_ERROR(all_storage.Allow(range.start, range.end, range.label));
  }
  return fence;
}

uint32_t Pointer(const std::vector<uint8_t>& image, uint32_t slot) {
  return image[slot] | (image[slot + 1] << 8) | (image[slot + 2] << 16);
}

absl::StatusOr<MapStreamScan> ReadPlane(const std::vector<uint8_t>& image,
                                        const OverworldTerrainStorage& storage,
                                        uint32_t pointer_slot) {
  const uint32_t pointer = Pointer(image, pointer_slot);
  const uint32_t raw_bank = pointer >> 16;
  if ((pointer & 0x8000) == 0 || raw_bank == 0x7E || raw_bank == 0x7F) {
    return absl::FailedPreconditionError(
        "Invalid terrain LoROM stream pointer");
  }
  const uint32_t pc = (raw_bank & 0x7F) * 0x8000 + (pointer & 0x7FFF);
  const rom::WriteRange* containing = nullptr;
  for (const auto* regions :
       {&storage.stream_regions, &storage.read_only_stream_regions}) {
    for (const auto& region : *regions) {
      if (pc >= region.start && pc < region.end)
        containing = &region;
    }
  }
  if (containing) {
    const size_t limit =
        std::min<uint32_t>(containing->end, (pc / 0x8000 + 1) * 0x8000);
    // US retail map $47's high plane has two trailing bytes beyond
    // the 16x16 page. Keep its entire span occupied, but compare only
    // the cells the game uses. Never admit arbitrary overlong streams.
    constexpr size_t kRetailLength = 199;
    const bool retail_tail =
        pc == 0x5D244 && pc + kRetailLength <= limit &&
        util::CalculateCrc32(image.data() + pc, kRetailLength) == 0xE5E6FE20;
    auto scan = ScanMapStream(image.data(), limit, pc, retail_tail ? 258 : 256);
    if (retail_tail && scan.decoded_bytes == 258 &&
        scan.compressed_bytes == kRetailLength) {
      scan.decoded.resize(256);
    }
    if (!scan.error.empty() || !scan.terminated || scan.decoded.size() != 256) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Invalid terrain stream at 0x%06X: %s", pc, scan.error));
    }
    return scan;
  }
  return absl::FailedPreconditionError(
      "Terrain stream outside assigned storage");
}

Plane PagePlane(const OverworldTerrainPage& page, bool high) {
  Plane bytes;
  bytes.reserve(page.size());
  for (uint16_t tile : page)
    bytes.push_back(static_cast<uint8_t>(high ? tile >> 8 : tile));
  return bytes;
}

void AddWrite(OverworldTerrainSavePlan* plan, std::vector<uint8_t>* staged,
              uint32_t pc, const std::vector<uint8_t>& bytes) {
  auto start = plan->baseline.begin() + pc;
  if (!std::equal(bytes.begin(), bytes.end(), start)) {
    plan->writes.push_back({pc, {start, start + bytes.size()}, bytes});
    std::copy(bytes.begin(), bytes.end(), staged->begin() + pc);
  }
}

}  // namespace

namespace {

void EncodeTile32Quadrants(OverworldTile32Packing* plan) {
  for (int q = 0; q < 4; ++q) {
    auto& bytes = plan->quadrant_bytes[q];
    bytes.clear();
    bytes.reserve(plan->definitions.size() / 4 * 6);
    for (size_t i = 0; i < plan->definitions.size(); i += 4) {
      std::array<uint16_t, 4> values;
      for (size_t n = 0; n < 4; ++n) {
        const auto& t = plan->definitions[i + n];
        const std::array<uint16_t, 4> quadrants = {t.tile0_, t.tile1_, t.tile2_,
                                                   t.tile3_};
        values[n] = quadrants[q];
        bytes.push_back(static_cast<uint8_t>(values[n]));
      }
      bytes.push_back(((values[0] >> 4) & 0xF0) | ((values[1] >> 8) & 0xF));
      bytes.push_back(((values[2] >> 4) & 0xF0) | ((values[3] >> 8) & 0xF));
    }
  }
}

}  // namespace

absl::StatusOr<OverworldTile32Packing> PlanOverworldTile32Packing(
    const OverworldMapTiles& tiles, int map_count, size_t definition_capacity) {
  return PlanOverworldTile32Packing(tiles, map_count, definition_capacity,
                                    nullptr, nullptr);
}

absl::StatusOr<OverworldTile32Packing> PlanOverworldTile32Packing(
    const OverworldMapTiles& tiles, int map_count, size_t definition_capacity,
    std::vector<gfx::Tile32>* overflow_definitions) {
  return PlanOverworldTile32Packing(tiles, map_count, definition_capacity,
                                    overflow_definitions, nullptr);
}

absl::StatusOr<OverworldTile32Packing> PlanOverworldTile32Packing(
    const OverworldMapTiles& tiles, int map_count, size_t definition_capacity,
    std::vector<gfx::Tile32>* overflow_definitions,
    const OverworldTile32StableBaseline* baseline) {
  if ((map_count != 160 && map_count != 192) || definition_capacity < 4 ||
      definition_capacity > 65536)
    return absl::InvalidArgumentError("Invalid Tile32 packing capacity");
  const std::array<const OverworldBlockset*, 3> grids = {
      &tiles.light_world, &tiles.dark_world, &tiles.special_world};
  for (size_t kind = 0; kind < grids.size(); ++kind) {
    const size_t rows = kind == 2 ? (map_count - 128) / 8 * 32 : 256;
    const auto& grid = *grids[kind];
    if (grid.size() < 256 || std::any_of(grid.begin(), grid.begin() + 256,
                                         [rows](const auto& column) {
                                           return column.size() < rows;
                                         }))
      return absl::FailedPreconditionError(
          "Overworld terrain grid is incomplete");
  }
  std::vector<uint64_t> packed;
  packed.reserve(map_count * 256);
  for (int map = 0; map < map_count; ++map) {
    const auto& grid = *grids[map / 64];
    const int sx = map % 8 * 32, sy = map % 64 / 8 * 32;
    for (int y = 0; y < 32; y += 2)
      for (int x = 0; x < 32; x += 2) {
        const gfx::Tile32 tile(grid[sx + x][sy + y], grid[sx + x + 1][sy + y],
                               grid[sx + x][sy + y + 1],
                               grid[sx + x + 1][sy + y + 1]);
        if (tile.tile0_ >= 4096 || tile.tile1_ >= 4096 || tile.tile2_ >= 4096 ||
            tile.tile3_ >= 4096)
          return absl::InvalidArgumentError(
              "Overworld terrain uses an undefined Tile16");
        packed.push_back(tile.GetPackedValue());
      }
  }

  const auto overlay_ids =
      baseline ? baseline->overlay_ids : std::span<const uint16_t>{};
  const size_t usable = definition_capacity & ~size_t{3};
  for (uint16_t id : overlay_ids) {
    if (id >= baseline->definitions.size() || id >= usable)
      return absl::DataLossError("Invalid BG Tile32 reference");
  }

  // Append-only stable packing: when a ROM baseline is supplied and appending
  // newly introduced Tile32s fits within definition_capacity, preserve every
  // baseline slot [0, prefix_len) in place so external Tile32 ID references
  // (e.g. OOSV subscreen overlays) never shift and untouched maps stay
  // byte-identical. Fall back to compact packing only if append-only exceeds
  // capacity.
  if (baseline != nullptr && !baseline->definitions.empty() &&
      baseline->definitions.size() <= definition_capacity) {
    const size_t prefix_len = baseline->definitions.size();
    std::map<uint64_t, uint16_t> stable_ids;
    for (size_t i = 0; i < prefix_len; ++i) {
      const auto& def = baseline->definitions[i];
      if (def.tile0_ < 4096 && def.tile1_ < 4096 && def.tile2_ < 4096 &&
          def.tile3_ < 4096) {
        stable_ids.emplace(def.GetPackedValue(), static_cast<uint16_t>(i));
      }
    }
    std::set<uint64_t> new_unique;
    for (uint64_t pv : packed) {
      if (stable_ids.find(pv) == stable_ids.end()) {
        new_unique.insert(pv);
      }
    }
    const size_t appended_active = prefix_len + new_unique.size();
    const size_t appended_aligned = (appended_active + 3) / 4 * 4;
    if (appended_aligned <= definition_capacity) {
      OverworldTile32Packing plan;
      plan.definitions.reserve(appended_aligned);
      plan.definitions.insert(plan.definitions.end(),
                              baseline->definitions.begin(),
                              baseline->definitions.end());
      for (uint64_t pv : new_unique) {
        stable_ids.emplace(pv, static_cast<uint16_t>(plan.definitions.size()));
        plan.definitions.emplace_back(pv);
      }
      plan.active_definition_count = plan.definitions.size();
      while (plan.definitions.size() % 4)
        plan.definitions.emplace_back(0, 0, 0, 0);
      plan.pages.resize(map_count);
      for (int map = 0; map < map_count; ++map) {
        const bool has_prev_page =
            static_cast<size_t>(map) < baseline->pages.size();
        for (int cell = 0; cell < 256; ++cell) {
          const uint64_t pv = packed[static_cast<size_t>(map) * 256 + cell];
          if (has_prev_page) {
            const uint16_t prev_id = baseline->pages[map][cell];
            if (prev_id < prefix_len &&
                baseline->definitions[prev_id].GetPackedValue() == pv) {
              plan.pages[map][cell] = prev_id;
              continue;
            }
          }
          plan.pages[map][cell] = stable_ids.at(pv);
        }
      }
      EncodeTile32Quadrants(&plan);
      return plan;
    }
  }

  const std::set<uint64_t> unique(packed.begin(), packed.end());
  const size_t aligned_count = (unique.size() + 3) / 4 * 4;
  if (aligned_count > definition_capacity) {
    // Callers such as CreateTile32Tilemap report the refused dictionary size
    // without writing the ROM. Padding matches the stored group alignment.
    if (overflow_definitions != nullptr) {
      overflow_definitions->clear();
      overflow_definitions->reserve(aligned_count);
      for (uint64_t value : unique)
        overflow_definitions->emplace_back(value);
      while (overflow_definitions->size() % 4)
        overflow_definitions->emplace_back(0, 0, 0, 0);
    }
    return absl::ResourceExhaustedError(
        absl::StrFormat("Tile32 dictionary full (%zu unique patterns, %zu "
                        "slots). Reuse a 2x2 tile pattern or expand a copy.",
                        unique.size(), definition_capacity));
  }
  OverworldTile32Packing plan;
  std::map<uint64_t, uint16_t> ids;
  // Independent BG streams hold exact indices, including duplicate quads.
  std::vector<bool> reserved(usable);
  for (uint16_t id : overlay_ids) {
    reserved[id] = true;
    if (plan.definitions.size() <= id)
      plan.definitions.resize(id + 1, gfx::Tile32(0, 0, 0, 0));
    plan.definitions[id] = baseline->definitions[id];
    ids.try_emplace(plan.definitions[id].GetPackedValue(), id);
  }
  size_t next = 0;
  for (uint64_t value : unique) {
    if (ids.contains(value))
      continue;
    while (next < usable && reserved[next])
      ++next;
    if (next == usable)
      return absl::ResourceExhaustedError(
          "Tile32 dictionary including BG layouts is full");
    if (next == plan.definitions.size())
      plan.definitions.emplace_back(value);
    else
      plan.definitions[next] = gfx::Tile32(value);
    ids.emplace(value, static_cast<uint16_t>(next++));
  }
  plan.active_definition_count = plan.definitions.size();
  while (plan.definitions.size() % 4)
    plan.definitions.emplace_back(0, 0, 0, 0);
  plan.pages.resize(map_count);
  for (size_t i = 0; i < packed.size(); ++i)
    plan.pages[i / 256][i % 256] = ids.at(packed[i]);
  EncodeTile32Quadrants(&plan);
  return plan;
}

absl::StatusOr<OverworldTerrainStorage> ResolveNativeOverworldTerrainStorage(
    const Rom& rom) {
  const auto layout = rom.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(layout))
    return absl::FailedPreconditionError("Native terrain directory required");
  auto entry = [&](int id) -> const rom::LyraLayoutEntry& {
    return *std::find_if(layout.entries.begin(), layout.entries.end(),
                         [id](const auto& e) { return e.id == id; });
  };
  OverworldTerrainStorage result;
  result.stream_regions_exclusive = true;
  result.high_table_pc = entry(20).pc_address;
  result.low_table_pc = entry(21).pc_address;
  result.map_count = layout.capacity;
  for (int id : {200, 201, 202, 210, 211, 212, 213}) {
    const auto& e = entry(id);
    auto& ranges =
        id < 210 ? result.read_only_stream_regions : result.stream_regions;
    ranges.push_back(
        {e.pc_address, e.pc_address + e.count * e.stride,
         id < 210 ? "native source streams" : "native terrain streams"});
  }
  if (result.high_table_pc != 0x1794D || result.low_table_pc != 0x17B2D)
    result.native_prefix = OverworldTerrainPointerTables{0x1794D, 0x17B2D, 160};
  return result;
}

namespace {
absl::Status CheckNativeStorage(const Rom& rom,
                                const OverworldTerrainStorage& storage) {
  if (!rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()))
    return absl::OkStatus();
  ASSIGN_OR_RETURN(auto expected, ResolveNativeOverworldTerrainStorage(rom));
  auto equal_ranges = [](const auto& a, const auto& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
                                              [](const auto& x, const auto& y) {
                                                return x.start == y.start &&
                                                       x.end == y.end;
                                              });
  };
  const bool prefix_matches =
      storage.native_prefix.has_value() == expected.native_prefix.has_value() &&
      (!expected.native_prefix ||
       (storage.native_prefix->high_table_pc ==
            expected.native_prefix->high_table_pc &&
        storage.native_prefix->low_table_pc ==
            expected.native_prefix->low_table_pc &&
        storage.native_prefix->map_count == expected.native_prefix->map_count));
  if (storage.high_table_pc != expected.high_table_pc ||
      storage.low_table_pc != expected.low_table_pc ||
      storage.map_count != expected.map_count || !prefix_matches ||
      !equal_ranges(storage.stream_regions, expected.stream_regions) ||
      !equal_ranges(storage.read_only_stream_regions,
                    expected.read_only_stream_regions))
    return absl::FailedPreconditionError(
        "Terrain storage differs from the native directory");
  return absl::OkStatus();
}
}  // namespace

namespace {
// Retail has almost no slack, and changing a shared page needs a whole
// additional stream. Find a minimum-length LC_LZ2 encoding for one 256-byte
// plane. The suffix cost includes the terminator. Copy offsets are big endian.
Plane PackRetailPlane(const Plane& data) {
  constexpr int n = 256;
  struct Choice {
    int cost, command, length, offset;
  };
  std::array<Choice, n + 1> best{};
  best[n].cost = 1;
  for (int i = n - 1; i >= 0; --i) {
    best[i].cost = n + 4;
    auto consider = [&](int command, int len, int payload, int offset = 0) {
      const int cost = (len > 32 ? 2 : 1) + payload + best[i + len].cost;
      if (cost < best[i].cost)
        best[i] = {cost, command, len, offset};
    };
    for (int len = 1; i + len <= n; ++len)
      consider(0, len, len);
    for (int j = i; j < n && data[j] == data[i]; ++j)
      consider(1, j - i + 1, 1);
    for (int j = i + 1; j < n && data[j] == data[i + ((j - i) & 1)]; ++j)
      consider(2, j - i + 1, 2);
    for (int j = i; j < n && data[j] == static_cast<uint8_t>(data[i] + j - i);
         ++j)
      consider(3, j - i + 1, 1);
    // Forward copies permit overlap. Shorter matches already examined at
    // another offset have the same cost and need not be retried.
    int longest = 2;
    for (int start = 0; start < i; ++start) {
      int len = 0;
      while (i + len < n && data[start + len] == data[i + len])
        ++len;
      while (longest < len)
        consider(4, ++longest, 2, start);
    }
  }
  Plane result;
  for (int i = 0; i < n;) {
    const auto& c = best[i];
    if (c.length > 32) {
      result.push_back(0xE0 | (c.command << 2));
      result.push_back(c.length - 1);
    } else {
      result.push_back((c.command << 5) | (c.length - 1));
    }
    if (c.command == 4) {
      result.push_back(0);
      result.push_back(c.offset);
    } else {
      const int count = c.command == 0 ? c.length : (c.command == 2 ? 2 : 1);
      result.insert(result.end(), data.begin() + i, data.begin() + i + count);
    }
    i += c.length;
  }
  result.push_back(0xFF);
  return result;
}

absl::StatusOr<OverworldTerrainSavePlan> PlanTerrainSave(
    const Rom& rom, const OverworldTerrainStorage& storage,
    std::span<const OverworldTerrainPage> pages, bool initial_import,
    bool compact = false) {
  RETURN_IF_ERROR(rom.CheckLayoutSaveable());
  if (initial_import) {
    if (rom.InspectLyraLayout().presence != rom::LyraLayoutPresence::kAbsent ||
        !storage.native_prefix ||
        storage.native_prefix->high_table_pc != 0x1794D ||
        storage.native_prefix->low_table_pc != 0x17B2D ||
        storage.native_prefix->map_count != 160)
      return absl::FailedPreconditionError(
          "Initial terrain import requires the original 160-map pointer tables "
          "and no existing native directory");
  } else {
    RETURN_IF_ERROR(CheckNativeStorage(rom, storage));
  }
  ASSIGN_OR_RETURN(auto fence, StorageFence(storage, rom.size()));
  if (pages.size() != static_cast<size_t>(storage.map_count)) {
    return absl::InvalidArgumentError(
        "Terrain page count differs from storage");
  }
  OverworldTerrainSavePlan plan{storage, rom.vector(), {}, initial_import};
  auto staged = plan.baseline;
  if (storage.native_prefix && !initial_import) {
    const auto& prefix = *storage.native_prefix;
    for (int map = 0; map < prefix.map_count; ++map) {
      if (Pointer(staged, prefix.high_table_pc + map * 3) !=
              Pointer(staged, storage.high_table_pc + map * 3) ||
          Pointer(staged, prefix.low_table_pc + map * 3) !=
              Pointer(staged, storage.low_table_pc + map * 3)) {
        return absl::FailedPreconditionError(
            "Native terrain pointers disagree with directory prefix");
      }
    }
  }
  struct Request {
    uint32_t slot;
    std::optional<MapStreamScan> old;
    Plane wanted;
  };
  std::vector<Request> requests;
  std::map<Plane, uint32_t> existing;
  std::map<uint32_t, int> stream_sizes;
  for (size_t map = 0; map < pages.size(); ++map) {
    for (bool high : {true, false}) {
      const uint32_t slot =
          (high ? storage.high_table_pc : storage.low_table_pc) + map * 3;
      std::optional<MapStreamScan> old;
      if (!initial_import || map < 160) {
        const uint32_t source_slot =
            initial_import ? (high ? storage.native_prefix->high_table_pc
                                   : storage.native_prefix->low_table_pc) +
                                 map * 3
                           : slot;
        ASSIGN_OR_RETURN(auto scan,
                         ReadPlane(plan.baseline, storage, source_slot));
        if (initial_import &&
            std::none_of(storage.read_only_stream_regions.begin(),
                         storage.read_only_stream_regions.end(),
                         [&](const auto& region) {
                           return scan.pc >= region.start &&
                                  scan.pc + scan.compressed_bytes <= region.end;
                         }))
          return absl::FailedPreconditionError(
              "Initial terrain source stream must be read-only");
        if (scan.decoded_bytes == 256)
          existing.try_emplace(scan.decoded, scan.pc);
        stream_sizes.emplace(scan.pc, scan.compressed_bytes);
        old = std::move(scan);
      }
      requests.push_back({slot, std::move(old), PagePlane(pages[map], high)});
    }
  }

  // Pin every stream byte referenced by populated OOSV v1 overlay entries so
  // aliased overlays (like b110 where OOSV points at physical map streams) are
  // never reclaimed or overwritten during ordinary saves or compaction.
  std::vector<bool> oosv_pinned(rom.size(), false);
  ASSIGN_OR_RETURN(const auto oosv_header, InspectOosvHeader(plan.baseline));
  if (oosv_header.has_value() && oosv_header->relocated_active()) {
    for (const auto& entry : oosv_header->entries) {
      if (!entry.populated) {
        continue;
      }
      for (uint32_t pc : {entry.high_pc, entry.low_pc}) {
        const MapStreamScan scan =
            ScanMapStream(plan.baseline.data(), plan.baseline.size(), pc);
        if (!scan.terminated || !scan.error.empty() ||
            scan.decoded_bytes < 256) {
          return absl::FailedPreconditionError(absl::StrFormat(
              "Cannot preserve incomplete overlay 0x%02X at PC 0x%06X",
              entry.overlay_id, pc));
        }
        std::fill_n(oosv_pinned.begin() + pc, scan.compressed_bytes, true);
      }
    }
  }

  // Reclaim old streams only after choosing every surviving pointer. This
  // includes sharing across planes and pointers into another stream's span.
  std::vector<bool> occupied(rom.size(), false);
  std::vector<bool> reusable(rom.size(), false);
  for (const auto& request : requests) {
    if (request.old)
      std::fill_n(reusable.begin() + request.old->pc,
                  request.old->compressed_bytes, true);
  }
  for (size_t at = 0; at < oosv_pinned.size(); ++at) {
    if (oosv_pinned[at]) {
      occupied[at] = true;
      reusable[at] = false;
    }
  }
  std::map<Plane, uint32_t> placements;
  for (const auto& request : requests) {
    // Preserve the retail tail in place without sharing it with other pages.
    if (request.old && request.old->decoded_bytes > 256 &&
        request.old->decoded == request.wanted) {
      std::fill_n(occupied.begin() + request.old->pc,
                  request.old->compressed_bytes, true);
      continue;
    }
    auto match = existing.find(request.wanted);
    if (match == existing.end())
      continue;
    // A no-op keeps its own pointer even when another identical stream exists.
    const uint32_t pc = request.old && request.old->decoded == request.wanted
                            ? request.old->pc
                            : match->second;
    placements.try_emplace(request.wanted, pc);
    std::fill_n(occupied.begin() + pc, stream_sizes.at(pc), true);
  }

  // Only retry a full stock image. Old spans are reusable but foreign
  // bytes, pointer tables and bank boundaries stay protected as above.
  std::map<Plane, Plane> encoded;
  if (compact) {
    std::fill(occupied.begin(), occupied.end(), false);
    for (size_t at = 0; at < oosv_pinned.size(); ++at) {
      if (oosv_pinned[at]) {
        occupied[at] = true;
      }
    }
    placements.clear();
    for (const auto& r : requests) {
      if (!encoded.contains(r.wanted))
        encoded.emplace(r.wanted, PackRetailPlane(r.wanted));
    }
    std::stable_sort(requests.begin(), requests.end(),
                     [&](const Request& a, const Request& b) {
                       return encoded.at(a.wanted).size() >
                              encoded.at(b.wanted).size();
                     });
  }
  for (const auto& request : requests) {
    uint32_t pc = request.old ? request.old->pc : 0;
    const bool unchanged =
        !compact && request.old && request.old->decoded == request.wanted;
    if (!unchanged) {
      auto match = placements.find(request.wanted);
      if (match != placements.end()) {
        pc = match->second;
      } else {
        int compressed_size = compact ? encoded.at(request.wanted).size() : 0;
        auto bytes = compact
                         ? encoded.at(request.wanted)
                         : gfx::HyruleMagicCompress(request.wanted.data(), 256,
                                                    &compressed_size, 1);
        if (bytes.empty() ||
            compressed_size != static_cast<int>(bytes.size())) {
          return absl::InternalError("Error compressing overworld terrain");
        }
        bool found = false;
        for (const auto& region : storage.stream_regions) {
          size_t run = 0;
          for (uint32_t at = region.start; at < region.end; ++at) {
            if ((at & 0x7FFF) == 0)
              run = 0;
            // Regions reserved for terrain streams: free space is the region
            // minus the spans that survive this Save, so bytes left by earlier
            // Saves are reclaimed. Other regions may hold foreign data, and an
            // initial import has no live pointers yet: both need blank bytes.
            const bool available =
                !occupied[at] &&
                ((storage.stream_regions_exclusive && !initial_import) ||
                 reusable[at] || staged[at] == 0 || staged[at] == 0xFF);
            run = available ? run + 1 : 0;
            if (run == bytes.size()) {
              pc = at + 1 - bytes.size();
              AddWrite(&plan, &staged, pc, bytes);
              std::fill_n(occupied.begin() + pc, bytes.size(), true);
              placements.emplace(request.wanted, pc);
              found = true;
              break;
            }
          }
          if (found)
            break;
        }
        if (!found && !compact && !initial_import && rom.size() == 0x100000 &&
            storage.map_count == 160 && !storage.native_prefix &&
            storage.high_table_pc == 0x1794D &&
            storage.low_table_pc == 0x17B2D &&
            storage.read_only_stream_regions.empty()) {
          return PlanTerrainSave(rom, storage, pages, false, true);
        }
        if (!found)
          return absl::ResourceExhaustedError(absl::StrFormat(
              "Terrain storage full. Need %zu contiguous bytes for pointer "
              "$%06X. Reuse an existing tile pattern or expand a copy.",
              bytes.size(), request.slot));
      }
    }
    if (initial_import || !unchanged) {
      const uint32_t pointer = 0x808000 | ((pc / 0x8000) << 16) | (pc & 0x7FFF);
      AddWrite(
          &plan, &staged, request.slot,
          {static_cast<uint8_t>(pointer), static_cast<uint8_t>(pointer >> 8),
           static_cast<uint8_t>(pointer >> 16)});
    }
  }
  if (storage.native_prefix) {
    const auto& prefix = *storage.native_prefix;
    for (int map = 0; map < prefix.map_count; ++map) {
      for (bool high : {true, false}) {
        const uint32_t from =
            (high ? storage.high_table_pc : storage.low_table_pc) + map * 3;
        const uint32_t to =
            (high ? prefix.high_table_pc : prefix.low_table_pc) + map * 3;
        AddWrite(&plan, &staged, to,
                 {staged.begin() + from, staged.begin() + from + 3});
        ASSIGN_OR_RETURN(auto mirror, ReadPlane(staged, storage, to));
        if (mirror.decoded != PagePlane(pages[map], high)) {
          return absl::InternalError(
              "Staged native terrain prefix readback differs");
        }
      }
    }
  }
  for (const auto& request : requests) {
    ASSIGN_OR_RETURN(auto scan, ReadPlane(staged, storage, request.slot));
    if (scan.decoded != request.wanted)
      return absl::InternalError("Staged overworld terrain readback differs");
  }
  for (const auto& write : plan.writes)
    RETURN_IF_ERROR(fence.Check(write.pc, write.after.size(), "terrain plan"));
  return plan;
}
}  // namespace

absl::StatusOr<OverworldTerrainSavePlan> PlanOverworldTerrainSave(
    const Rom& rom, const OverworldTerrainStorage& storage,
    std::span<const OverworldTerrainPage> pages) {
  return PlanTerrainSave(rom, storage, pages, false);
}

absl::StatusOr<OverworldTerrainSavePlan> PlanInitialOverworldTerrainImport(
    const Rom& rom, const OverworldTerrainStorage& storage,
    std::span<const OverworldTerrainPage> pages) {
  return PlanTerrainSave(rom, storage, pages, true);
}

absl::Status ApplyOverworldTerrainSave(Rom& rom,
                                       const OverworldTerrainSavePlan& plan) {
  if (plan.initial_import)
    return absl::FailedPreconditionError(
        "Initial terrain import must publish with its complete dictionaries "
        "and native directory");
  RETURN_IF_ERROR(rom.CheckLayoutSaveable());
  RETURN_IF_ERROR(CheckNativeStorage(rom, plan.storage));
  ASSIGN_OR_RETURN(auto fence, StorageFence(plan.storage, rom.size()));
  if (rom.vector() != plan.baseline) {
    return absl::FailedPreconditionError(
        "ROM changed after terrain save was planned");
  }
  auto ordered = plan.writes;
  std::sort(ordered.begin(), ordered.end(),
            [](const auto& a, const auto& b) { return a.pc < b.pc; });
  uint64_t previous_end = 0;
  for (const auto& write : ordered) {
    if (write.before.empty() || write.before.size() != write.after.size() ||
        write.pc < previous_end) {
      return absl::InvalidArgumentError(
          "Invalid or overlapping terrain save writes");
    }
    RETURN_IF_ERROR(fence.Check(write.pc, write.after.size(), "terrain save"));
    if (!std::equal(write.before.begin(), write.before.end(),
                    rom.vector().begin() + write.pc)) {
      return absl::FailedPreconditionError("Terrain save preimage differs");
    }
    previous_end = static_cast<uint64_t>(write.pc) + write.after.size();
  }
  if (ordered.empty())
    return absl::OkStatus();
  if (rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout())) {
    auto candidate = plan.baseline;
    for (const auto& write : ordered)
      std::copy(write.after.begin(), write.after.end(),
                candidate.begin() + write.pc);
    return rom.CommitNativeTerrainImage(plan.baseline, std::move(candidate));
  }
  ScopedRomTransaction transaction(rom);
  rom::ScopedWriteFence scope(&rom, &fence);
  for (const auto& write : ordered)
    RETURN_IF_ERROR(rom.WriteVector(write.pc, write.after));
  transaction.Commit();
  return absl::OkStatus();
}

}  // namespace yaze::zelda3
