#ifndef YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_ALLOCATION_H_
#define YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_ALLOCATION_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/editor/overworld/project_graphics_import.h"
#include "app/gfx/types/snes_color_math.h"
#include "app/gfx/types/snes_tile.h"
#include "core/source_artifact_publisher.h"
#include "zelda3/graphics/resolved_graphics_context.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {

// Authorized color-index bitmasks within one SNES 4bpp BG palette row (0..15).
// Indices 0 and 8 are reserved/transparent in ALTTP overworld BG rows and are
// never writable.
constexpr uint16_t kForbiddenBgRowColorMask = 0x0101u;
constexpr uint16_t kLowHalfBgRowColors = 0x00FEu;      // Indices 1..7
constexpr uint16_t kHighHalfBgRowColors = 0xFE00u;     // Indices 9..15
constexpr uint16_t kAllWritableBgRowColors = 0xFEFEu;  // Indices 1..7, 9..15

struct CatalogPaletteRowGrant {
  int bg_row = -1;  // Overworld BG palette row in [2, 7].
  // Bitmask of color indices (1..7, 9..15) authorized for overwrite in bg_row.
  // Bits 0 and 8 must be 0. A mask of 0 authorizes read-only color reuse only.
  uint16_t writable_color_mask = 0;
};

struct CatalogCharacterRangeGrant {
  int first_character = -1;
  int character_count = 0;
};

struct CatalogTile16RangeGrant {
  int first_tile16 = -1;
  int tile16_count = 0;
};

struct CatalogDropAllocationReservations {
  // Must be non-null and equal to context.owner to reject stale cross-project
  // or cross-session reservations.
  const zelda3::GameData* expected_owner = nullptr;
  // Optional SHA-256 produced by ComputeCatalogImportContextFingerprint().
  // When non-empty, context must match this snapshot exactly.
  std::string expected_context_sha256;

  // Pending 4bpp resource bytes mapped into context.characters starting at
  // resource_first_character.
  std::vector<uint8_t> target_resource;
  int resource_first_character = -1;

  // Explicit caller-owned destination grants. Unreferenced slots are NEVER
  // treated as free unless explicitly listed here.
  std::vector<CatalogPaletteRowGrant> palette_rows;
  std::vector<CatalogCharacterRangeGrant> character_ranges;
  std::vector<CatalogTile16RangeGrant> tile16_ranges;
};

struct CatalogDropAllocationPlan {
  ProjectGraphicsImportAsset asset;
  ProjectGraphicsImportBindings bindings;
  ProjectGraphicsImportPlan plan;
  int selected_bg_row = -1;
  int selected_first_character = -1;
  int selected_owned_character_count = 0;
  int selected_first_tile16 = -1;
  int selected_owned_tile16_count = 0;
};

namespace catalog_drop_allocation_detail {

using Pixels8x8 = zelda3::Tile8PixelData;
using ColorRecordKey = std::tuple<std::string, int, int>;

inline void AppendU16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xFFu));
  out.push_back(static_cast<char>((value >> 8) & 0xFFu));
}

inline void AppendU32(std::string& out, uint32_t value) {
  out.push_back(static_cast<char>(value & 0xFFu));
  out.push_back(static_cast<char>((value >> 8) & 0xFFu));
  out.push_back(static_cast<char>((value >> 16) & 0xFFu));
  out.push_back(static_cast<char>((value >> 24) & 0xFFu));
}

inline Pixels8x8 Decode4bppCharacter(const std::vector<uint8_t>& bytes,
                                     int character) {
  const auto tile =
      gfx::UnpackBppTile(bytes, static_cast<uint32_t>(character * 32), 4);
  Pixels8x8 pixels{};
  std::copy(std::begin(tile.data), std::end(tile.data), pixels.begin());
  return pixels;
}

inline std::vector<uint8_t> Encode4bppCharacter(const Pixels8x8& pixels) {
  snes_tile8 tile{};
  std::copy(pixels.begin(), pixels.end(), std::begin(tile.data));
  return gfx::PackBppTile(tile, 4);
}

inline Pixels8x8 Flip8x8(const Pixels8x8& pixels, bool horizontal,
                         bool vertical) {
  Pixels8x8 result{};
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      result[static_cast<size_t>(y * 8 + x)] = pixels[static_cast<size_t>(
          (vertical ? 7 - y : y) * 8 + (horizontal ? 7 - x : x))];
    }
  }
  return result;
}

inline std::string ComputeAssetFingerprint(
    const ProjectGraphicsImportAsset& asset) {
  std::string bytes;
  AppendU32(bytes, static_cast<uint32_t>(asset.width));
  AppendU32(bytes, static_cast<uint32_t>(asset.height));
  AppendU32(bytes, static_cast<uint32_t>(asset.palettes.size()));
  for (const auto& palette : asset.palettes) {
    AppendU32(bytes, static_cast<uint32_t>(palette.id.size()));
    bytes.append(palette.id);
    for (const auto& color : palette.colors) {
      bytes.push_back(color.has_value() ? '\x01' : '\x00');
      AppendU16(bytes, color.value_or(0));
    }
    AppendU32(bytes, static_cast<uint32_t>(palette.characters.size()));
    bytes.append(reinterpret_cast<const char*>(palette.characters.data()),
                 palette.characters.size());
  }
  AppendU32(bytes, static_cast<uint32_t>(asset.cells.size()));
  for (const auto& cell : asset.cells) {
    for (const auto& q : cell.quadrants) {
      bytes.push_back(q.transparent ? '\x01' : '\x00');
      if (q.transparent)
        continue;
      AppendU32(bytes, static_cast<uint32_t>(q.palette.size()));
      bytes.append(q.palette);
      AppendU32(bytes, static_cast<uint32_t>(q.character));
      const uint8_t flags = static_cast<uint8_t>(
          (q.hflip ? 1u : 0u) | (q.vflip ? 2u : 0u) | (q.priority ? 4u : 0u));
      bytes.push_back(static_cast<char>(flags));
    }
  }
  return core::ComputeSourceArtifactSha256(bytes);
}

inline ColorRecordKey AddressKey(const zelda3::PaletteColorAddress& address) {
  return {zelda3::PaletteAddressGroupName(address.group), address.palette_index,
          address.color_index};
}

inline absl::Status ValidateContextShape(
    const ProjectGraphicsImportContext& context) {
  if (!context.owner || context.grid_width < 1 || context.grid_width > 256 ||
      context.grid_height < 1 || context.grid_height > 256 ||
      context.grid.size() !=
          static_cast<size_t>(context.grid_width) * context.grid_height ||
      context.characters.empty() || context.characters.size() > 1024 ||
      context.definitions.empty() || context.definitions.size() > 65536) {
    return absl::InvalidArgumentError("Invalid import context");
  }
  return absl::OkStatus();
}

// Remaps a single-palette asset's logical color indices to fit a granted BG
// row without overwriting any index outside grant.writable_color_mask.
// Read-only mapped indices are pinned to their current context colors so
// PlanProjectGraphicsImport's partial-alpha composer may reuse them without
// ever overwriting them.
inline absl::StatusOr<ProjectGraphicsImportAsset> RemapAssetToPaletteRowGrant(
    const ProjectGraphicsImportAsset& base_asset,
    const CatalogPaletteRowGrant& grant,
    const ProjectGraphicsImportContext& context) {
  const auto& src_palette = base_asset.palettes.front();
  std::array<uint8_t, 16> remap{};
  std::array<bool, 16> claimed{};
  std::vector<int> unmapped_indices;

  // Pass 1: match exact existing colors in context.palette, preferring
  // read-only slots first so writable grant slots remain available.
  for (int src_idx = 1; src_idx < 16; ++src_idx) {
    if (src_idx == 8 || !src_palette.colors[src_idx].has_value())
      continue;
    const uint16_t wanted = *src_palette.colors[src_idx];
    int match = -1;
    for (int pass = 0; pass < 2 && match == -1; ++pass) {
      const bool want_writable = (pass == 1);
      for (int dst_idx = 1; dst_idx < 16; ++dst_idx) {
        if (dst_idx == 8 || claimed[dst_idx])
          continue;
        const bool is_writable =
            (grant.writable_color_mask & (1u << dst_idx)) != 0;
        if (is_writable != want_writable)
          continue;
        const int palette_slot = grant.bg_row * 16 + dst_idx;
        if (!context.palette_addresses[palette_slot].has_value())
          continue;
        if (context.palette[palette_slot] == wanted) {
          match = dst_idx;
          break;
        }
      }
    }
    if (match != -1) {
      remap[src_idx] = static_cast<uint8_t>(match);
      claimed[match] = true;
    } else {
      unmapped_indices.push_back(src_idx);
    }
  }

  // Pass 2: assign remaining colors strictly to granted writable slots.
  for (int src_idx : unmapped_indices) {
    int chosen = -1;
    const auto can_use_writable = [&](int dst_idx) {
      if (dst_idx == 0 || dst_idx == 8 || claimed[dst_idx])
        return false;
      if ((grant.writable_color_mask & (1u << dst_idx)) == 0)
        return false;
      return context.palette_addresses[grant.bg_row * 16 + dst_idx].has_value();
    };
    if (can_use_writable(src_idx)) {
      chosen = src_idx;
    } else {
      for (int dst_idx = 1; dst_idx < 16; ++dst_idx) {
        if (can_use_writable(dst_idx)) {
          chosen = dst_idx;
          break;
        }
      }
    }
    if (chosen == -1) {
      return absl::FailedPreconditionError(
          "Granted palette row lacks authorized writable color slots for "
          "catalog artwork");
    }
    remap[src_idx] = static_cast<uint8_t>(chosen);
    claimed[chosen] = true;
  }

  ProjectGraphicsImportAsset remapped = base_asset;
  auto& dst_palette = remapped.palettes.front();
  dst_palette.colors.fill(std::nullopt);
  for (int src_idx = 1; src_idx < 16; ++src_idx) {
    if (src_idx == 8 || !src_palette.colors[src_idx].has_value())
      continue;
    dst_palette.colors[remap[src_idx]] = *src_palette.colors[src_idx];
  }
  // Pin unclaimed read-only mapped slots to their current color so
  // PlanProjectGraphicsImport cannot allocate partial-alpha background colors
  // into non-granted slots.
  for (int dst_idx = 1; dst_idx < 16; ++dst_idx) {
    if (dst_idx == 8 || claimed[dst_idx])
      continue;
    if ((grant.writable_color_mask & (1u << dst_idx)) != 0)
      continue;
    const int palette_slot = grant.bg_row * 16 + dst_idx;
    if (context.palette_addresses[palette_slot].has_value()) {
      dst_palette.colors[dst_idx] = context.palette[palette_slot];
    }
  }

  const int chr_count = static_cast<int>(src_palette.characters.size() / 32);
  dst_palette.characters.clear();
  dst_palette.characters.reserve(src_palette.characters.size());
  for (int c = 0; c < chr_count; ++c) {
    Pixels8x8 pixels = Decode4bppCharacter(src_palette.characters, c);
    for (auto& px : pixels) {
      px = (px == 0 || px == 8) ? 0 : remap[px];
    }
    const auto packed = Encode4bppCharacter(pixels);
    dst_palette.characters.insert(dst_palette.characters.end(), packed.begin(),
                                  packed.end());
  }
  return remapped;
}

inline bool PlanRespectsGrants(const ProjectGraphicsImportPlan& plan,
                               const CatalogPaletteRowGrant& palette_grant,
                               const CatalogCharacterRangeGrant& chr_grant,
                               const CatalogTile16RangeGrant& tile16_grant,
                               const ProjectGraphicsImportContext& context) {
  std::set<ColorRecordKey> allowed_palette_records;
  std::set<ColorRecordKey> readonly_palette_records;
  for (int p = 1; p < 16; ++p) {
    if (p == 8)
      continue;
    const auto& addr = context.palette_addresses[palette_grant.bg_row * 16 + p];
    if (!addr.has_value())
      continue;
    if ((palette_grant.writable_color_mask & (1u << p)) != 0) {
      allowed_palette_records.insert(AddressKey(*addr));
    } else {
      readonly_palette_records.insert(AddressKey(*addr));
    }
  }
  for (const auto& change : plan.palette_changes) {
    const ColorRecordKey key{change.group_name, change.palette_index,
                             change.color_index};
    if (!allowed_palette_records.contains(key) ||
        readonly_palette_records.contains(key)) {
      return false;
    }
  }
  for (const auto& rep : plan.replacements) {
    if (rep.character < chr_grant.first_character ||
        rep.character >=
            chr_grant.first_character + chr_grant.character_count) {
      return false;
    }
  }
  for (const auto& def : plan.definitions) {
    if (def.tile_id < tile16_grant.first_tile16 ||
        def.tile_id >= tile16_grant.first_tile16 + tile16_grant.tile16_count) {
      return false;
    }
  }
  return true;
}

}  // namespace catalog_drop_allocation_detail

// Computes a deterministic SHA-256 over the full resolved import context so
// callers can detect any map, character, palette, or Tile16 drift before
// planning an allocation.
inline std::string ComputeCatalogImportContextFingerprint(
    const ProjectGraphicsImportContext& context) {
  namespace detail = catalog_drop_allocation_detail;
  std::string bytes;
  detail::AppendU32(bytes, static_cast<uint32_t>(context.grid_width));
  detail::AppendU32(bytes, static_cast<uint32_t>(context.grid_height));
  detail::AppendU32(bytes, static_cast<uint32_t>(context.grid.size()));
  for (uint16_t id : context.grid)
    detail::AppendU16(bytes, id);
  for (uint16_t color : context.palette)
    detail::AppendU16(bytes, color);
  for (const auto& addr : context.palette_addresses) {
    bytes.push_back(addr.has_value() ? '\x01' : '\x00');
    if (addr.has_value()) {
      detail::AppendU32(bytes, static_cast<uint32_t>(addr->group));
      detail::AppendU32(bytes, static_cast<uint32_t>(addr->palette_index));
      detail::AppendU32(bytes, static_cast<uint32_t>(addr->color_index));
    }
  }
  detail::AppendU32(bytes, static_cast<uint32_t>(context.characters.size()));
  for (const auto& chr : context.characters) {
    bytes.append(reinterpret_cast<const char*>(chr.data()), chr.size());
  }
  detail::AppendU32(bytes, static_cast<uint32_t>(context.definitions.size()));
  for (const auto& tile : context.definitions) {
    for (int q = 0; q < 4; ++q) {
      detail::AppendU16(
          bytes, gfx::TileInfoToWord(zelda3::Tile16QuadrantInfo(tile, q)));
    }
  }
  return core::ComputeSourceArtifactSha256(bytes);
}

// Losslessly converts a CatalogAssetPreview needing new 4bpp artwork into a
// logical ProjectGraphicsImportAsset. Refuses unsupported page formats,
// non-Tile16-aligned dimensions, unloaded RGBA previews, partial alpha,
// non-exact BGR555 colors, or color counts requiring quantization.
inline absl::StatusOr<ProjectGraphicsImportAsset> BuildCatalogImportAsset(
    const CatalogAssetPreview& art,
    std::string_view palette_id = "catalog_art") {
  namespace detail = catalog_drop_allocation_detail;
  if (palette_id.empty()) {
    return absl::InvalidArgumentError("Catalog import palette ID is empty");
  }
  if (art.width <= 0 || art.height <= 0 || art.width > 4096 ||
      art.height > 4096 || (art.width % 16) != 0 || (art.height % 16) != 0) {
    return absl::InvalidArgumentError(
        "Catalog preview must be non-empty, Tile16-aligned (16x16), and at "
        "most 4096x4096 pixels");
  }

  const size_t pixel_count =
      static_cast<size_t>(art.width) * static_cast<size_t>(art.height);
  std::vector<uint8_t> normalized_pixels(pixel_count, 0);
  ProjectImportPalette palette;
  palette.id = std::string(palette_id);
  bool has_opaque_pixel = false;

  if (art.is_rgba) {
    if (!art.rgba_source_loaded) {
      return absl::FailedPreconditionError(
          "RGBA catalog preview has no loaded source artwork");
    }
    if (art.rgba_pixels.size() != pixel_count * 4) {
      return absl::InvalidArgumentError(
          "RGBA catalog preview buffer size does not match dimensions");
    }
    constexpr std::array<uint8_t, 14> kOpaqueSlots = {
        1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15};
    std::map<uint16_t, uint8_t> color_to_index;
    for (size_t i = 0; i < pixel_count; ++i) {
      const uint8_t r = art.rgba_pixels[i * 4 + 0];
      const uint8_t g = art.rgba_pixels[i * 4 + 1];
      const uint8_t b = art.rgba_pixels[i * 4 + 2];
      const uint8_t a = art.rgba_pixels[i * 4 + 3];
      if (a == 0) {
        normalized_pixels[i] = 0;
        continue;
      }
      if (a != 255) {
        return absl::FailedPreconditionError(
            "RGBA catalog preview contains partial alpha; refusing lossy "
            "conversion");
      }
      const uint8_t r5 = static_cast<uint8_t>(r >> 3);
      const uint8_t g5 = static_cast<uint8_t>(g >> 3);
      const uint8_t b5 = static_cast<uint8_t>(b >> 3);
      if (gfx::ExpandSnesChannel(r5) != r || gfx::ExpandSnesChannel(g5) != g ||
          gfx::ExpandSnesChannel(b5) != b) {
        return absl::FailedPreconditionError(
            "RGBA catalog preview pixel is not an exact SNES BGR555 color; "
            "refusing lossy conversion");
      }
      const uint16_t bgr555 =
          static_cast<uint16_t>(r5 | (static_cast<uint16_t>(g5) << 5) |
                                (static_cast<uint16_t>(b5) << 10));
      auto it = color_to_index.find(bgr555);
      if (it == color_to_index.end()) {
        if (color_to_index.size() >= kOpaqueSlots.size()) {
          return absl::FailedPreconditionError(
              "RGBA catalog preview exceeds 14 distinct opaque colors for a "
              "4bpp overworld palette row; refusing lossy quantization");
        }
        const uint8_t slot = kOpaqueSlots[color_to_index.size()];
        it = color_to_index.emplace(bgr555, slot).first;
        palette.colors[slot] = bgr555;
      }
      normalized_pixels[i] = it->second;
      has_opaque_pixel = true;
    }
  } else {
    if (art.bpp != 3 && art.bpp != 4) {
      return absl::FailedPreconditionError(
          "Unsupported catalog page bit depth; only 3bpp and 4bpp indexed "
          "pages are supported");
    }
    const size_t expected_palette_size = size_t{1} << art.bpp;
    if (art.palette.size() != expected_palette_size) {
      return absl::FailedPreconditionError(
          "Catalog preview palette is missing or does not match page bit "
          "depth");
    }
    for (uint16_t color : art.palette) {
      if (color > 0x7FFFu) {
        return absl::InvalidArgumentError(
            "Catalog preview palette color exceeds BGR555");
      }
    }
    if (art.indexed_pixels.size() != pixel_count) {
      return absl::InvalidArgumentError(
          "Indexed catalog preview buffer size does not match dimensions");
    }
    std::array<bool, 16> used{};
    for (uint8_t px : art.indexed_pixels) {
      if (px >= expected_palette_size) {
        return absl::InvalidArgumentError(
            "Catalog preview pixel index exceeds page bit depth");
      }
      used[px] = true;
      if (px != 0)
        has_opaque_pixel = true;
    }
    std::array<uint8_t, 16> index_remap{};
    for (uint8_t i = 0; i < 16; ++i)
      index_remap[i] = i;
    for (int i = 1; i < static_cast<int>(expected_palette_size); ++i) {
      if (i == 8 || !used[i])
        continue;
      palette.colors[i] = art.palette[i];
    }
    if (used[8]) {
      int replacement = -1;
      for (int j = 1; j < 16; ++j) {
        if (j == 8 || !used[j])
          continue;
        if (art.palette[j] == art.palette[8]) {
          replacement = j;
          break;
        }
      }
      if (replacement == -1) {
        for (int j = 1; j < 16; ++j) {
          if (j == 8 || used[j])
            continue;
          replacement = j;
          used[j] = true;
          palette.colors[j] = art.palette[8];
          break;
        }
      }
      if (replacement == -1) {
        return absl::FailedPreconditionError(
            "4bpp catalog preview uses 15 distinct opaque colors including "
            "index 8; refusing lossy conversion");
      }
      index_remap[8] = static_cast<uint8_t>(replacement);
    }
    for (size_t i = 0; i < pixel_count; ++i) {
      const uint8_t px = art.indexed_pixels[i];
      normalized_pixels[i] = (px == 0) ? 0 : index_remap[px];
    }
  }

  if (!has_opaque_pixel) {
    return absl::InvalidArgumentError(
        "Catalog preview has no opaque pixels requiring new 4bpp artwork");
  }

  ProjectGraphicsImportAsset asset;
  asset.width = art.width / 16;
  asset.height = art.height / 16;
  asset.cells.resize(static_cast<size_t>(asset.width) * asset.height);

  std::map<detail::Pixels8x8, int> dedup_characters;
  int next_character = 0;
  for (int ty = 0; ty < asset.height; ++ty) {
    for (int tx = 0; tx < asset.width; ++tx) {
      auto& cell = asset.cells[static_cast<size_t>(ty * asset.width + tx)];
      for (int q = 0; q < 4; ++q) {
        detail::Pixels8x8 block{};
        const int base_x = tx * 16 + (q % 2) * 8;
        const int base_y = ty * 16 + (q / 2) * 8;
        bool opaque = false;
        for (int y = 0; y < 8; ++y) {
          for (int x = 0; x < 8; ++x) {
            const uint8_t px = normalized_pixels[static_cast<size_t>(
                (base_y + y) * art.width + (base_x + x))];
            block[static_cast<size_t>(y * 8 + x)] = px;
            if (px != 0)
              opaque = true;
          }
        }
        auto& dst_q = cell.quadrants[q];
        if (!opaque) {
          dst_q = ProjectImportQuadrant{};
          continue;
        }
        detail::Pixels8x8 canonical = block;
        bool hflip = false;
        bool vflip = false;
        for (const auto [h, v] :
             {std::pair{true, false}, {false, true}, {true, true}}) {
          const auto candidate = detail::Flip8x8(block, h, v);
          if (candidate < canonical) {
            canonical = candidate;
            hflip = h;
            vflip = v;
          }
        }
        auto found = dedup_characters.find(canonical);
        int chr_id = -1;
        if (found != dedup_characters.end()) {
          chr_id = found->second;
        } else {
          if (next_character >= 1024) {
            return absl::FailedPreconditionError(
                "Catalog preview exceeds maximum 1024 unique 4bpp characters");
          }
          chr_id = next_character++;
          dedup_characters.emplace(canonical, chr_id);
          const auto packed = detail::Encode4bppCharacter(canonical);
          palette.characters.insert(palette.characters.end(), packed.begin(),
                                    packed.end());
        }
        dst_q.transparent = false;
        dst_q.palette = palette.id;
        dst_q.character = chr_id;
        dst_q.hflip = hflip;
        dst_q.vflip = vflip;
        dst_q.priority = false;
      }
    }
  }

  asset.palettes.push_back(std::move(palette));
  asset.source_sha256 = detail::ComputeAssetFingerprint(asset);
  return asset;
}

// Allocation fallback preview for catalog drops needing NEW 4bpp art.
// Converts art to ProjectGraphicsImportAsset, automatically selects a palette
// row, character range, and Tile16 range strictly from caller-provided
// authorized reservations, and delegates preview planning to
// PlanProjectGraphicsImport.
inline absl::StatusOr<CatalogDropAllocationPlan> PlanCatalogDropAllocation(
    const CatalogAssetPreview& art,
    const CatalogDropAllocationReservations& reservations,
    const ProjectGraphicsImportContext& context, int anchor_x, int anchor_y) {
  namespace detail = catalog_drop_allocation_detail;
  const auto context_status = detail::ValidateContextShape(context);
  if (!context_status.ok())
    return context_status;

  if (!reservations.expected_owner) {
    return absl::InvalidArgumentError(
        "Allocation reservations must bind an explicit GameData owner");
  }
  if (reservations.expected_owner != context.owner) {
    return absl::FailedPreconditionError(
        "Stale allocation context: owner does not match authorized "
        "reservations");
  }
  if (!reservations.expected_context_sha256.empty() &&
      ComputeCatalogImportContextFingerprint(context) !=
          reservations.expected_context_sha256) {
    return absl::FailedPreconditionError(
        "Stale allocation context: resolved map snapshot changed since "
        "reservations were authorized");
  }

  if (reservations.target_resource.empty() ||
      (reservations.target_resource.size() % 32) != 0 ||
      reservations.target_resource.size() > 0x8000u) {
    return absl::InvalidArgumentError(
        "Allocation target resource must be non-empty 4bpp bytes (<= 32 KiB)");
  }
  const int resource_count =
      static_cast<int>(reservations.target_resource.size() / 32);
  if (reservations.resource_first_character < 0 ||
      reservations.resource_first_character > 1023 ||
      reservations.resource_first_character + resource_count >
          static_cast<int>(context.characters.size())) {
    return absl::InvalidArgumentError(
        "Allocation target resource character range is out of bounds");
  }
  for (int i = 0; i < resource_count; ++i) {
    if (detail::Decode4bppCharacter(reservations.target_resource, i) !=
        context.characters[static_cast<size_t>(
            reservations.resource_first_character + i)]) {
      return absl::FailedPreconditionError(
          "Stale allocation context: pending target resource differs from "
          "resolved map characters");
    }
  }

  if (reservations.palette_rows.empty()) {
    return absl::FailedPreconditionError(
        "No authorized palette row grants provided");
  }
  if (reservations.character_ranges.empty()) {
    return absl::FailedPreconditionError(
        "No authorized character range grants provided");
  }
  if (reservations.tile16_ranges.empty()) {
    return absl::FailedPreconditionError(
        "No authorized Tile16 range grants provided");
  }

  std::set<int> seen_rows;
  for (const auto& grant : reservations.palette_rows) {
    if (grant.bg_row < 2 || grant.bg_row > 7 ||
        !seen_rows.insert(grant.bg_row).second) {
      return absl::InvalidArgumentError(
          "Invalid or duplicate authorized BG palette row grant");
    }
    if ((grant.writable_color_mask & kForbiddenBgRowColorMask) != 0) {
      return absl::InvalidArgumentError(
          "Palette row grant cannot authorize transparent indices 0 or 8");
    }
    for (int p = 1; p < 16; ++p) {
      if (p == 8)
        continue;
      const int slot = grant.bg_row * 16 + p;
      const auto& addr = context.palette_addresses[slot];
      if (!addr.has_value())
        continue;
      auto live = zelda3::ReadPaletteColor(*context.owner, *addr);
      if (!live.ok())
        return live.status();
      if (live->snes() != context.palette[slot]) {
        return absl::FailedPreconditionError(
            "Stale allocation context: resolved palette changed since capture");
      }
    }
  }

  std::set<int> seen_characters;
  for (const auto& range : reservations.character_ranges) {
    if (range.character_count < 1 ||
        range.first_character < reservations.resource_first_character ||
        range.first_character > reservations.resource_first_character +
                                    resource_count - range.character_count) {
      return absl::InvalidArgumentError(
          "Authorized character range falls outside target resource");
    }
    for (int i = 0; i < range.character_count; ++i) {
      if (!seen_characters.insert(range.first_character + i).second) {
        return absl::InvalidArgumentError(
            "Authorized character ranges overlap");
      }
    }
  }

  std::set<int> seen_tile16;
  for (const auto& range : reservations.tile16_ranges) {
    if (range.tile16_count < 1 || range.first_tile16 < 0 ||
        range.first_tile16 >
            static_cast<int>(context.definitions.size()) - range.tile16_count) {
      return absl::InvalidArgumentError(
          "Authorized Tile16 range is out of bounds");
    }
    for (int i = 0; i < range.tile16_count; ++i) {
      if (!seen_tile16.insert(range.first_tile16 + i).second) {
        return absl::InvalidArgumentError("Authorized Tile16 ranges overlap");
      }
    }
  }

  auto base_asset = BuildCatalogImportAsset(art);
  if (!base_asset.ok())
    return base_asset.status();

  if (anchor_x < 0 || anchor_y < 0 ||
      anchor_x > context.grid_width - base_asset->width ||
      anchor_y > context.grid_height - base_asset->height) {
    return absl::InvalidArgumentError(
        "Catalog drop anchor is outside the current map grid");
  }

  const int base_chr_count =
      static_cast<int>(base_asset->palettes.front().characters.size() / 32);

  using RankKey = std::tuple<size_t, size_t, size_t, int, int, int, int, int>;
  std::optional<CatalogDropAllocationPlan> best;
  std::optional<RankKey> best_rank;
  std::string last_refusal =
      "No authorized reservation combination could accommodate catalog art";

  for (const auto& palette_grant : reservations.palette_rows) {
    auto row_asset = detail::RemapAssetToPaletteRowGrant(
        *base_asset, palette_grant, context);
    if (!row_asset.ok()) {
      last_refusal = std::string(row_asset.status().message());
      continue;
    }

    for (const auto& chr_grant : reservations.character_ranges) {
      if (chr_grant.character_count < base_chr_count) {
        last_refusal =
            "Authorized character range is smaller than unique 4bpp characters "
            "needed";
        continue;
      }

      for (const auto& tile16_grant : reservations.tile16_ranges) {
        ProjectGraphicsImportBindings bindings;
        bindings.target_resource = reservations.target_resource;
        bindings.resource_first_character =
            reservations.resource_first_character;
        bindings.palettes.push_back(
            {row_asset->palettes.front().id, palette_grant.bg_row,
             chr_grant.first_character, chr_grant.character_count});
        bindings.first_tile16 = tile16_grant.first_tile16;
        bindings.owned_tile16_count = tile16_grant.tile16_count;
        bindings.anchor_x = anchor_x;
        bindings.anchor_y = anchor_y;

        auto planned = PlanProjectGraphicsImport(*row_asset, bindings, context);
        if (!planned.ok()) {
          last_refusal = std::string(planned.status().message());
          continue;
        }
        if (!detail::PlanRespectsGrants(*planned, palette_grant, chr_grant,
                                        tile16_grant, context)) {
          last_refusal =
              "Planned writes exceed authorized palette, character, or Tile16 "
              "grants";
          continue;
        }

        const RankKey rank{
            planned->palette_changes.size(), planned->replacements.size(),
            planned->definitions.size(),     chr_grant.character_count,
            tile16_grant.tile16_count,       palette_grant.bg_row,
            chr_grant.first_character,       tile16_grant.first_tile16};
        if (!best_rank.has_value() || rank < *best_rank) {
          best_rank = rank;
          CatalogDropAllocationPlan candidate;
          candidate.asset = *row_asset;
          candidate.bindings = std::move(bindings);
          candidate.plan = std::move(*planned);
          candidate.selected_bg_row = palette_grant.bg_row;
          candidate.selected_first_character = chr_grant.first_character;
          candidate.selected_owned_character_count = chr_grant.character_count;
          candidate.selected_first_tile16 = tile16_grant.first_tile16;
          candidate.selected_owned_tile16_count = tile16_grant.tile16_count;
          best = std::move(candidate);
        }
      }
    }
  }

  if (!best.has_value()) {
    return absl::FailedPreconditionError("Catalog drop allocation refused: " +
                                         last_refusal);
  }
  return std::move(*best);
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_ALLOCATION_H_
