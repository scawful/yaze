#ifndef YAZE_APP_EDITOR_OVERWORLD_LYRA_SHORELINE_KIT_H_
#define YAZE_APP_EDITOR_OVERWORLD_LYRA_SHORELINE_KIT_H_

// Lyra common shoreline kit: physical-page source Tile16 brush ->
// destination-local TileBrush remapper.
//
// Solves cross-island shoreline reuse (e.g. picking a shoreline formation from
// a Fishing Village physical page and painting it onto another island) without
// emitting wrong local Tile16 IDs, broken art, or mismatched gameplay physics:
//   * Operates on physical pages (respecting per-page Tile16 overrides,
//     per-page display_words, resident 4bpp overlays, and native 3bpp fallback).
//   * Compares rendered 16x16 pixels through the destination palette, along
//     with exact 4-quadrant spatial collision, 4-quadrant priority (`over_`),
//     hazard metadata ($64 portal, $65 Minish-only, pit, interactive, external
//     pins/hazards), and effective animation compatibility.
//   * Prefers the identical Tile16 ID if safe on the destination, then selects
//     the best deterministic safe destination-local equivalent.
//   * Optionally consults an explicit per-region hand-verified semantic variant
//     table for different-color regional shoreline equivalents, refusing
//     incomplete, stale, ambiguous, or unsafe variants.
//   * Retains transparent (-1) holes verbatim and fails closed with an empty
//     output brush on any unresolved/blocked opaque cell (zero silent raw ID
//     fallback).
//
// Header-only and pure: never builds maps, never mutates Overworld/ROM state,
// carries no ImGui state, and hardcodes zero donor screen or Tile16 IDs.

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/formation_destination_check.h"
#include "app/editor/overworld/lyra_shoreline_variant.h"
#include "app/editor/overworld/sea_zora_preview_config.h"
#include "app/editor/overworld/sea_zora_source_inspector.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_collision_audit.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/tile_brush.h"

namespace yaze::editor::lyra_shoreline {

enum class ShorelineMatchKind {
  kTransparent,      // source cell was -1; transparent hole retained
  kIdenticalId,      // same Tile16 ID verified safe on destination
  kLocalEquivalent,  // different destination-local Tile16 verified safe
  kSemanticVariant,  // hand-verified per-region variant accepted
  kBlocked,          // no safe local ID or valid semantic variant found
  kUnresolved,       // missing/unbuilt page, tile, collision, or palette data
};

inline const char* ShorelineMatchKindName(ShorelineMatchKind kind) {
  switch (kind) {
    case ShorelineMatchKind::kTransparent:
      return "transparent";
    case ShorelineMatchKind::kIdenticalId:
      return "identical_id";
    case ShorelineMatchKind::kLocalEquivalent:
      return "local_equivalent";
    case ShorelineMatchKind::kSemanticVariant:
      return "semantic_variant";
    case ShorelineMatchKind::kBlocked:
      return "blocked";
    case ShorelineMatchKind::kUnresolved:
      return "unresolved";
  }
  return "unknown";
}

// Per-Tile16 physical-page record used by both the live Overworld adapter and
// pure unit-test snapshots.
struct PhysicalTileRecord {
  int tile16_id = -1;
  bool resolved = false;
  std::string unresolved_reason;
  bool has_page_tile16_override = false;
  bool has_display_override = false;

  sea_zora::ScreenResolution resolution;
  bool has_collision = false;
  std::array<uint8_t, 4> tile_types{};
  TileHazardFlags hazards;

  bool has_pixels = false;
  // Raw 8-bit palette indices from the map's Tile16 blockset (row-major 16x16).
  std::array<uint8_t, 256> blockset_indices{};
  // Pixels rendered through this physical page's own palette.
  std::array<sea_zora::PreviewPixel, 256> native_pixels{};
  std::array<uint16_t, 256> native_bgr555{};

  // Deterministic live fingerprint over graphics signatures, priority,
  // collision, hazards, blockset indices, and native palette colors.
  uint64_t live_fingerprint = 0;

  std::array<bool, 4> PriorityArray() const {
    return {resolution.quadrants[0].priority, resolution.quadrants[1].priority,
            resolution.quadrants[2].priority, resolution.quadrants[3].priority};
  }
};

struct PhysicalPageSnapshot {
  int screen = -1;
  int parent_map = -1;
  bool built = false;
  std::string error;
  gfx::SnesPalette palette;
  std::vector<PhysicalTileRecord> tiles;

  const PhysicalTileRecord* FindTile(int tile16_id) const {
    if (tile16_id < 0)
      return nullptr;
    if (static_cast<size_t>(tile16_id) < tiles.size() &&
        tiles[static_cast<size_t>(tile16_id)].tile16_id == tile16_id) {
      return &tiles[static_cast<size_t>(tile16_id)];
    }
    for (const auto& t : tiles) {
      if (t.tile16_id == tile16_id)
        return &t;
    }
    return nullptr;
  }
};

struct ShorelineRemapOptions {
  // Optional hand-verified per-region semantic variant table.
  const SemanticVariantTable* variant_table = nullptr;
  // Optional expected revision tag; if set, variant table and matching entry
  // revisions must match or the variant is refused as stale.
  std::optional<std::string> expected_variant_revision;
  // Optional custom collision rules; defaults to ALTTP/Oracle classification.
  const zelda3::OverworldCollisionRuleSet* collision_rules = nullptr;
  // Destination Tile16 IDs that must never be emitted (e.g., ASM-pinned slots).
  std::set<int> forbidden_dest_tile16_ids;
  // Destination Tile16 IDs externally marked hazardous in project metadata.
  std::set<int> external_hazard_dest_tile16_ids;
  // Fail closed when project graphics have unsaved edits.
  bool graphics_dirty = false;
  // Require OverworldMap::is_built() when extracting from live Overworld.
  bool require_built_maps = true;
  // By default, shoreline remapping refuses tiles carrying blocking gameplay
  // hazards ($64 portal, $65 Minish-only, pit, interactive, external hazard).
  bool allow_blocking_hazard_tiles = false;
};

struct ShorelineCellRemap {
  int dx = 0;
  int dy = 0;
  int source_tile16 = zelda3::TileBrush::kTransparentTile;
  // Populated ONLY when match_kind is kIdenticalId / kLocalEquivalent /
  // kSemanticVariant. Remains kTransparentTile (-1) on failure or hole.
  int dest_tile16 = zelda3::TileBrush::kTransparentTile;
  ShorelineMatchKind match_kind = ShorelineMatchKind::kTransparent;
  VariantRejectionReason variant_rejection = VariantRejectionReason::kNone;
  std::string matched_variant_id;
  std::string matched_role;
  std::string reason;
  std::array<bool, 4> quadrant_bad{};

  bool has_pixels = false;
  std::array<sea_zora::PreviewPixel, 256> source_px{};
  std::array<sea_zora::PreviewPixel, 256> source_in_dest_palette_px{};
  std::array<sea_zora::PreviewPixel, 256> dest_px{};
  std::array<std::string, 4> dest_signature;
  uint64_t source_tile_fingerprint = 0;
  uint64_t dest_tile_fingerprint = 0;
};

struct ShorelineRemapResult {
  bool ok = false;
  std::string error;
  int source_screen = -1;
  int dest_screen = -1;
  int width = 0;
  int height = 0;
  // Valid ONLY when ok == true (and placeable() == true). Empty when !ok so
  // callers can never fall back silently to raw source IDs.
  zelda3::TileBrush remapped_brush;
  std::vector<ShorelineCellRemap> cells;
  int first_failure = -1;
  int identical_count = 0;
  int remapped_local_count = 0;
  int semantic_variant_count = 0;
  int transparent_count = 0;
  int blocked_count = 0;
  int unresolved_count = 0;
  uint64_t fingerprint = 0;

  int matched_opaque_count() const {
    return identical_count + remapped_local_count + semantic_variant_count;
  }

  bool placeable() const {
    return ok && blocked_count == 0 && unresolved_count == 0 &&
           matched_opaque_count() > 0 && remapped_brush.valid();
  }
};

// Ordinary 3bpp overworld sheets map pixel 0 in both halves (indices 0 and 8)
// to the backdrop; resident 4bpp tiles use all 4 bits and treat only 0 as
// transparent (matching overworld_overlap.h).
inline bool IsQuadrantPixelTransparent(uint8_t palette_index,
                                       sea_zora::SourceClass cls) {
  if (cls == sea_zora::SourceClass::kResident4bpp) {
    return (palette_index & 0x0F) == 0;
  }
  return zelda3::IsOverworldBackdropPixel(palette_index);
}

inline bool RenderTileViaPalette(
    const PhysicalTileRecord& tile, const gfx::SnesPalette& target_palette,
    std::array<sea_zora::PreviewPixel, 256>* out_pixels,
    std::array<uint16_t, 256>* out_bgr555,
    std::array<uint8_t, 256>* out_transparent_mask) {
  if (!tile.has_pixels || target_palette.empty())
    return false;
  const bool has_backdrop = target_palette.size() > 0;
  sea_zora::PreviewPixel backdrop_px{};
  if (has_backdrop) {
    const auto rgb = target_palette[0].rgb();
    backdrop_px.r = static_cast<uint8_t>(std::clamp(rgb.x, 0.0f, 255.0f));
    backdrop_px.g = static_cast<uint8_t>(std::clamp(rgb.y, 0.0f, 255.0f));
    backdrop_px.b = static_cast<uint8_t>(std::clamp(rgb.z, 0.0f, 255.0f));
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      const size_t p = static_cast<size_t>(y * 16 + x);
      const int q = (y / 8) * 2 + (x / 8);
      const uint8_t idx = tile.blockset_indices[p];
      const bool trans =
          IsQuadrantPixelTransparent(idx, tile.resolution.quadrants[q].cls);
      if (out_transparent_mask)
        (*out_transparent_mask)[p] = trans ? 1 : 0;
      if (trans) {
        if (out_pixels) {
          sea_zora::PreviewPixel px = backdrop_px;
          px.index = idx;
          (*out_pixels)[p] = px;
        }
        if (out_bgr555)
          (*out_bgr555)[p] = 0;
        continue;
      }
      if (idx >= target_palette.size())
        return false;
      const auto& col = target_palette[idx];
      if (out_bgr555) {
        (*out_bgr555)[p] = static_cast<uint16_t>(col.snes() & 0x7FFF);
      }
      if (out_pixels) {
        sea_zora::PreviewPixel px;
        px.index = idx;
        const auto rgb = col.rgb();
        px.r = static_cast<uint8_t>(std::clamp(rgb.x, 0.0f, 255.0f));
        px.g = static_cast<uint8_t>(std::clamp(rgb.y, 0.0f, 255.0f));
        px.b = static_cast<uint8_t>(std::clamp(rgb.z, 0.0f, 255.0f));
        (*out_pixels)[p] = px;
      }
    }
  }
  return true;
}

// Computes a deterministic non-zero 64-bit live fingerprint for one Tile16 on
// its physical page. Captures graphics signatures, quadrant priority, spatial
// collision, hazards, raw blockset indices, and native rendered BGR555 colors.
inline uint64_t ComputeTileLiveFingerprint(
    const PhysicalTileRecord& tile, const gfx::SnesPalette& page_palette) {
  uint64_t h = 0xcbf29ce484222325ULL;
  variant_internal::MixHash(&h, static_cast<uint64_t>(tile.tile16_id + 1));
  variant_internal::MixHash(&h, tile.has_page_tile16_override ? 1ULL : 0ULL);
  variant_internal::MixHash(&h, tile.has_display_override ? 1ULL : 0ULL);
  for (int q = 0; q < 4; ++q) {
    const auto& qs = tile.resolution.quadrants[q];
    variant_internal::MixString(&h, tile.resolution.signature[q]);
    variant_internal::MixHash(&h, static_cast<uint64_t>(qs.cls));
    variant_internal::MixHash(&h, static_cast<uint64_t>(qs.basis));
    variant_internal::MixHash(&h, static_cast<uint64_t>(qs.drawn_tile8));
    variant_internal::MixHash(&h, static_cast<uint64_t>(qs.drawn_palette));
    variant_internal::MixHash(&h, qs.flip_x ? 1ULL : 0ULL);
    variant_internal::MixHash(&h, qs.flip_y ? 1ULL : 0ULL);
    variant_internal::MixHash(&h, qs.priority ? 1ULL : 0ULL);
    variant_internal::MixHash(&h, static_cast<uint64_t>(qs.sheet + 2));
    variant_internal::MixHash(&h, qs.sheet_override ? 1ULL : 0ULL);
    variant_internal::MixHash(&h, static_cast<uint64_t>(qs.animation.kind));
    variant_internal::MixHash(&h,
                              static_cast<uint64_t>(qs.animation.frame_count));
    variant_internal::MixHash(&h, qs.animation.frames_differ ? 1ULL : 0ULL);
    for (const auto& fb : qs.animation.frame_bytes) {
      variant_internal::MixString(&h, fb);
    }
    variant_internal::MixHash(&h, tile.tile_types[q]);
  }
  variant_internal::MixHash(&h, tile.hazards.portal_64 ? 1ULL : 0ULL);
  variant_internal::MixHash(&h, tile.hazards.minish_65 ? 1ULL : 0ULL);
  variant_internal::MixHash(&h, tile.hazards.minish_mixed ? 1ULL : 0ULL);
  variant_internal::MixHash(&h, tile.hazards.pit ? 1ULL : 0ULL);
  variant_internal::MixHash(&h, tile.hazards.interactive ? 1ULL : 0ULL);
  variant_internal::MixHash(&h, tile.hazards.rough_water ? 1ULL : 0ULL);
  variant_internal::MixHash(&h, tile.hazards.ledge ? 1ULL : 0ULL);
  variant_internal::MixHash(&h, tile.hazards.external_hazard ? 1ULL : 0ULL);

  if (tile.has_pixels) {
    std::array<uint16_t, 256> bgr{};
    std::array<uint8_t, 256> mask{};
    const bool rendered =
        RenderTileViaPalette(tile, page_palette, nullptr, &bgr, &mask);
    for (size_t p = 0; p < 256; ++p) {
      variant_internal::MixHash(&h, tile.blockset_indices[p]);
      if (rendered) {
        variant_internal::MixHash(
            &h, (static_cast<uint64_t>(mask[p]) << 16) | bgr[p]);
      }
    }
  }
  // Never return 0 so 0 can remain an unambiguous "missing fingerprint" marker.
  return h == 0 ? 1ULL : h;
}

// Populates native rendered pixels, hazard flags, and live_fingerprint on a
// PhysicalTileRecord. Useful for both Overworld extraction and unit tests.
inline bool FinalizePhysicalTileRecord(
    PhysicalTileRecord* tile, const gfx::SnesPalette& page_palette,
    bool external_hazard = false,
    const zelda3::OverworldCollisionRuleSet* rules = nullptr) {
  if (tile == nullptr)
    return false;
  if (tile->has_collision) {
    tile->hazards =
        ComputeTileHazardFlags(tile->tile_types, external_hazard, rules);
  }
  if (tile->has_pixels) {
    if (!RenderTileViaPalette(*tile, page_palette, &tile->native_pixels,
                              &tile->native_bgr555, nullptr)) {
      tile->has_pixels = false;
      tile->resolved = false;
      tile->unresolved_reason =
          "Tile16 pixel index exceeds physical page palette size";
      tile->live_fingerprint = 0;
      return false;
    }
  }
  tile->live_fingerprint = ComputeTileLiveFingerprint(*tile, page_palette);
  return true;
}

namespace kit_internal {

inline bool HexNibble(char c, uint8_t* out) {
  if (c >= '0' && c <= '9') {
    *out = static_cast<uint8_t>(c - '0');
    return true;
  }
  if (c >= 'a' && c <= 'f') {
    *out = static_cast<uint8_t>(c - 'a' + 10);
    return true;
  }
  if (c >= 'A' && c <= 'F') {
    *out = static_cast<uint8_t>(c - 'A' + 10);
    return true;
  }
  return false;
}

inline bool DecodeHex4bppTile8(std::string_view hex,
                               std::array<uint8_t, 64>* out_nibbles) {
  if (hex.size() != 64 || out_nibbles == nullptr)
    return false;
  std::array<uint8_t, 32> bytes{};
  for (size_t i = 0; i < 32; ++i) {
    uint8_t hi = 0, lo = 0;
    if (!HexNibble(hex[i * 2], &hi) || !HexNibble(hex[i * 2 + 1], &lo)) {
      return false;
    }
    bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  out_nibbles->fill(0);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      uint8_t val = 0;
      for (int plane = 0; plane < 4; ++plane) {
        const size_t offset =
            static_cast<size_t>((plane / 2) * 16 + y * 2 + (plane % 2));
        val |= static_cast<uint8_t>(((bytes[offset] >> (7 - x)) & 1) << plane);
      }
      (*out_nibbles)[static_cast<size_t>(y * 8 + x)] = val;
    }
  }
  return true;
}

inline bool IsEffectivelyAnimated(const sea_zora::EffectiveAnimation& anim) {
  if (anim.kind == sea_zora::AnimationKind::kNativeSheet)
    return true;
  if (anim.kind == sea_zora::AnimationKind::kProjectFrames) {
    return anim.frames_differ;
  }
  return false;
}

inline bool ValidateQuadrantSources(const sea_zora::ScreenResolution& res,
                                    const char* side_label, std::string* reason,
                                    std::array<bool, 4>* bad) {
  static constexpr const char* kCorner[] = {"TL", "TR", "BL", "BR"};
  bool ok = true;
  for (int q = 0; q < 4; ++q) {
    const auto& qs = res.quadrants[q];
    std::string why;
    if (qs.cls == sea_zora::SourceClass::kNone) {
      why = absl::StrFormat("%s %s has no graphics source", side_label,
                            kCorner[q]);
    } else if (qs.cls == sea_zora::SourceClass::kResident4bpp &&
               !qs.resident.resolved) {
      why = absl::StrFormat("%s %s resident 4bpp origin unresolved (%s)",
                            side_label, kCorner[q],
                            qs.resident.unresolved_reason);
    } else if (qs.animation.kind == sea_zora::AnimationKind::kUnknown) {
      why = absl::StrFormat("%s %s animation state unknown", side_label,
                            kCorner[q]);
    }
    if (!why.empty()) {
      ok = false;
      if (bad)
        (*bad)[q] = true;
      if (reason && reason->empty())
        *reason = std::move(why);
    }
  }
  return ok;
}

inline bool CompareAnimationFramesViaPalette(
    const sea_zora::QuadrantSource& src_q,
    const sea_zora::QuadrantSource& dst_q, const gfx::SnesPalette& dest_palette,
    std::string* reason) {
  const auto fail = [&](std::string why) {
    if (reason)
      *reason = std::move(why);
    return false;
  };
  if (src_q.animation.kind == sea_zora::AnimationKind::kUnknown ||
      dst_q.animation.kind == sea_zora::AnimationKind::kUnknown) {
    return fail("animation state is unknown");
  }
  if (src_q.animation.kind != dst_q.animation.kind ||
      src_q.animation.frame_count != dst_q.animation.frame_count ||
      src_q.animation.frames_differ != dst_q.animation.frames_differ) {
    return fail(absl::StrFormat(
        "animation differs: donor %s (%d frames) vs dest %s (%d frames)",
        formation::internal::AnimationText(src_q.animation),
        src_q.animation.frame_count,
        formation::internal::AnimationText(dst_q.animation),
        dst_q.animation.frame_count));
  }
  if (src_q.animation.kind == sea_zora::AnimationKind::kStatic) {
    return true;
  }
  if (src_q.animation.kind == sea_zora::AnimationKind::kNativeSheet) {
    if (src_q.sheet < 0 || src_q.sheet != dst_q.sheet) {
      return fail(
          absl::StrFormat("animated sheet differs: donor $%02X vs dest $%02X",
                          src_q.sheet, dst_q.sheet));
    }
    if (src_q.slot_character != dst_q.slot_character ||
        src_q.flip_x != dst_q.flip_x || src_q.flip_y != dst_q.flip_y) {
      return fail("animated sheet character or orientation differs");
    }
    return true;
  }
  // kProjectFrames: verify every frame renders identically via dest_palette
  // (supporting H/V flip-compensated slots while catching frame-1+ drift).
  const int fc = src_q.animation.frame_count;
  if (fc <= 0 ||
      src_q.animation.frame_bytes.size() != static_cast<size_t>(fc) ||
      dst_q.animation.frame_bytes.size() != static_cast<size_t>(fc)) {
    return fail("project animation frame payload data is incomplete");
  }
  for (int f = 0; f < fc; ++f) {
    std::array<uint8_t, 64> src_n{}, dst_n{};
    if (!DecodeHex4bppTile8(src_q.animation.frame_bytes[f], &src_n) ||
        !DecodeHex4bppTile8(dst_q.animation.frame_bytes[f], &dst_n)) {
      return fail(
          absl::StrFormat("project animation frame %d payload is invalid", f));
    }
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        const int sx = src_q.flip_x ? 7 - x : x;
        const int sy = src_q.flip_y ? 7 - y : y;
        const int dx = dst_q.flip_x ? 7 - x : x;
        const int dy = dst_q.flip_y ? 7 - y : y;
        const uint8_t sn = src_n[static_cast<size_t>(sy * 8 + sx)];
        const uint8_t dn = dst_n[static_cast<size_t>(dy * 8 + dx)];
        if ((sn == 0) != (dn == 0)) {
          return fail(absl::StrFormat(
              "project animation frame %d transparency differs", f));
        }
        if (sn == 0)
          continue;
        const size_t sidx = static_cast<size_t>(src_q.drawn_palette * 16 + sn);
        const size_t didx = static_cast<size_t>(dst_q.drawn_palette * 16 + dn);
        if (sidx >= dest_palette.size() || didx >= dest_palette.size()) {
          return fail("project animation frame palette index out of range");
        }
        if ((dest_palette[sidx].snes() & 0x7FFF) !=
            (dest_palette[didx].snes() & 0x7FFF)) {
          return fail(absl::StrFormat(
              "project animation frame %d rendered color differs", f));
        }
      }
    }
  }
  return true;
}

inline bool CompareVariantAnimationSafety(const sea_zora::QuadrantSource& src_q,
                                          const sea_zora::QuadrantSource& dst_q,
                                          std::string* reason) {
  const auto fail = [&](std::string why) {
    if (reason)
      *reason = std::move(why);
    return false;
  };
  if (src_q.animation.kind == sea_zora::AnimationKind::kUnknown ||
      dst_q.animation.kind == sea_zora::AnimationKind::kUnknown) {
    return fail("animation state is unknown");
  }
  const bool src_anim = IsEffectivelyAnimated(src_q.animation);
  const bool dst_anim = IsEffectivelyAnimated(dst_q.animation);
  if (src_anim != dst_anim) {
    return fail("static vs animated mismatch between donor and variant");
  }
  if (!src_anim)
    return true;
  if (src_q.animation.kind != dst_q.animation.kind ||
      src_q.animation.frame_count != dst_q.animation.frame_count) {
    return fail("animated variant kind or frame count mismatch");
  }
  if (dst_q.animation.kind == sea_zora::AnimationKind::kProjectFrames) {
    if (dst_q.animation.frame_count <= 0 ||
        dst_q.animation.frame_bytes.size() !=
            static_cast<size_t>(dst_q.animation.frame_count)) {
      return fail("animated variant has incomplete project frame payloads");
    }
    for (const auto& hex : dst_q.animation.frame_bytes) {
      std::array<uint8_t, 64> tmp{};
      if (!DecodeHex4bppTile8(hex, &tmp)) {
        return fail("animated variant has malformed project frame payload");
      }
    }
  }
  return true;
}

struct ExactCandidateEval {
  bool match = false;
  bool exact_index_match = false;
  int same_source_class_count = 0;
  int same_drawn_palette_count = 0;
  std::string first_failure;
  std::array<bool, 4> quadrant_bad{};
  std::array<sea_zora::PreviewPixel, 256> dest_px{};
  bool has_dest_px = false;
};

inline ExactCandidateEval EvaluateExactCandidate(
    const PhysicalTileRecord& src,
    const std::array<uint16_t, 256>& src_in_dst_bgr555,
    const std::array<uint8_t, 256>& src_trans_mask,
    const PhysicalTileRecord& dst, const gfx::SnesPalette& dest_palette,
    const ShorelineRemapOptions& options) {
  static constexpr const char* kCorner[] = {"TL", "TR", "BL", "BR"};
  ExactCandidateEval out;
  const auto note = [&](int q, std::string why) {
    if (q >= 0 && q < 4) {
      out.quadrant_bad[q] = true;
    } else {
      out.quadrant_bad = {true, true, true, true};
    }
    if (out.first_failure.empty())
      out.first_failure = std::move(why);
  };

  if (!dst.resolved || !dst.resolution.built) {
    note(-1, dst.unresolved_reason.empty() ? "destination Tile16 is unresolved"
                                           : dst.unresolved_reason);
    return out;
  }
  if (!dst.has_collision) {
    note(-1, "destination collision metadata unavailable");
    return out;
  }
  if (!dst.has_pixels) {
    note(-1, "destination rendered pixels unavailable");
    return out;
  }
  if (options.forbidden_dest_tile16_ids.count(dst.tile16_id) > 0) {
    note(-1, absl::StrFormat("destination Tile16 $%03X is forbidden/pinned",
                             dst.tile16_id));
    return out;
  }
  if (dst.hazards.external_hazard) {
    note(-1, absl::StrFormat("destination Tile16 $%03X carries external hazard",
                             dst.tile16_id));
    return out;
  }
  if (!options.allow_blocking_hazard_tiles &&
      dst.hazards.HasBlockingShorelineHazard()) {
    note(-1, absl::StrFormat("destination Tile16 $%03X carries hazard: %s",
                             dst.tile16_id, dst.hazards.Describe()));
    return out;
  }

  // Render destination pixels early so diagnostics always have visual context.
  std::array<uint16_t, 256> dst_bgr555{};
  std::array<uint8_t, 256> dst_trans_mask{};
  out.has_dest_px = RenderTileViaPalette(dst, dest_palette, &out.dest_px,
                                         &dst_bgr555, &dst_trans_mask);
  if (!out.has_dest_px) {
    note(-1, "destination pixel index exceeds destination palette");
    return out;
  }

  // 1. Validate graphics sources on all destination quadrants.
  std::string src_err;
  if (!ValidateQuadrantSources(dst.resolution, "Destination", &src_err,
                               &out.quadrant_bad)) {
    if (out.first_failure.empty())
      out.first_failure = std::move(src_err);
  }

  // 2. Spatial 4-quadrant collision + priority + animation checks.
  for (int q = 0; q < 4; ++q) {
    if (src.tile_types[q] != dst.tile_types[q]) {
      note(q, absl::StrFormat(
                  "%s spatial collision differs: donor $%02X vs dest $%02X",
                  kCorner[q], src.tile_types[q], dst.tile_types[q]));
    }
    const auto& sq = src.resolution.quadrants[q];
    const auto& dq = dst.resolution.quadrants[q];
    if (sq.priority != dq.priority) {
      note(q, absl::StrFormat("%s priority differs: donor %s vs dest %s",
                              kCorner[q], sq.priority ? "high" : "low",
                              dq.priority ? "high" : "low"));
    }
    std::string anim_why;
    if (!CompareAnimationFramesViaPalette(sq, dq, dest_palette, &anim_why)) {
      note(q, absl::StrFormat("%s %s", kCorner[q], anim_why));
    }
    if (sq.cls == dq.cls)
      ++out.same_source_class_count;
    if (sq.drawn_palette == dq.drawn_palette)
      ++out.same_drawn_palette_count;
  }

  // 3. Hazard metadata equality.
  if (src.hazards != dst.hazards) {
    note(-1, absl::StrFormat("hazard metadata differs: donor [%s] vs dest [%s]",
                             src.hazards.Describe(), dst.hazards.Describe()));
  }

  // 4. Rendered pixels via destination palette (all 256 pixels + transparency).
  int diff_pixels = 0;
  bool all_indices_equal = true;
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      const size_t p = static_cast<size_t>(y * 16 + x);
      const int q = (y / 8) * 2 + (x / 8);
      if (src_trans_mask[p] != dst_trans_mask[p]) {
        ++diff_pixels;
        all_indices_equal = false;
        out.quadrant_bad[q] = true;
        continue;
      }
      if (src_trans_mask[p] != 0)
        continue;
      if (src_in_dst_bgr555[p] != dst_bgr555[p]) {
        ++diff_pixels;
        all_indices_equal = false;
        out.quadrant_bad[q] = true;
      } else if (src.blockset_indices[p] != dst.blockset_indices[p]) {
        all_indices_equal = false;
      }
    }
  }
  if (diff_pixels > 0) {
    note(-1, absl::StrFormat(
                 "rendered pixels via destination palette differ in %d of 256 "
                 "pixels",
                 diff_pixels));
  }

  out.exact_index_match = all_indices_equal;
  out.match = out.first_failure.empty();
  return out;
}

inline VariantValidationResult EvaluateSemanticVariant(
    const SemanticVariantTable& table, const SemanticVariantEntry& entry,
    const PhysicalTileRecord& src,
    const std::array<uint16_t, 256>& src_in_dst_bgr555,
    const std::array<uint8_t, 256>& src_trans_mask,
    const PhysicalPageSnapshot& dest, const ShorelineRemapOptions& options,
    std::array<sea_zora::PreviewPixel, 256>* out_dest_px) {
  static constexpr const char* kCorner[] = {"TL", "TR", "BL", "BR"};
  const auto reject = [&](VariantRejectionReason code, std::string why,
                          std::array<bool, 4> bad = {true, true, true, true}) {
    VariantValidationResult res;
    res.accepted = false;
    res.rejection = code;
    res.reason = std::move(why);
    res.quadrant_bad = bad;
    return res;
  };

  if (options.expected_variant_revision.has_value() &&
      table.revision != *options.expected_variant_revision) {
    return reject(
        VariantRejectionReason::kStaleRevision,
        absl::StrFormat("variant table revision '%s' is stale (expected '%s')",
                        table.revision, *options.expected_variant_revision));
  }

  const auto structural = ValidateVariantEntryStructure(entry);
  if (!structural.accepted)
    return structural;

  if (options.expected_variant_revision.has_value() &&
      entry.verified_revision != *options.expected_variant_revision) {
    return reject(
        VariantRejectionReason::kStaleRevision,
        absl::StrFormat(
            "semantic variant '%s' verified_revision '%s' is stale (expected "
            "'%s')",
            entry.variant_id, entry.verified_revision,
            *options.expected_variant_revision));
  }

  const PhysicalTileRecord* dst = dest.FindTile(entry.dest_tile16);
  if (dst == nullptr || !dst->resolved || !dst->resolution.built ||
      !dst->has_collision || !dst->has_pixels) {
    return reject(
        VariantRejectionReason::kUnresolvedGraphics,
        absl::StrFormat(
            "semantic variant '%s' target Tile16 $%03X is unresolved on $%02X",
            entry.variant_id, entry.dest_tile16, dest.screen));
  }
  if (options.forbidden_dest_tile16_ids.count(dst->tile16_id) > 0 ||
      dst->hazards.external_hazard) {
    return reject(
        VariantRejectionReason::kHazardUnsafe,
        absl::StrFormat(
            "semantic variant '%s' target Tile16 $%03X is forbidden/hazardous",
            entry.variant_id, dst->tile16_id));
  }

  std::string dst_src_err;
  std::array<bool, 4> bad{};
  if (!ValidateQuadrantSources(dst->resolution, "Variant destination",
                               &dst_src_err, &bad)) {
    return reject(VariantRejectionReason::kUnresolvedGraphics,
                  absl::StrFormat("semantic variant '%s': %s", entry.variant_id,
                                  dst_src_err),
                  bad);
  }

  // Freshness checks against live physical-page fingerprints.
  if (entry.source_fingerprint != src.live_fingerprint) {
    return reject(
        VariantRejectionReason::kStaleSourceFingerprint,
        absl::StrFormat(
            "semantic variant '%s' is stale: donor Tile16 $%03X changed "
            "(recorded 0x%016llx vs live 0x%016llx)",
            entry.variant_id, src.tile16_id,
            static_cast<unsigned long long>(entry.source_fingerprint),
            static_cast<unsigned long long>(src.live_fingerprint)));
  }
  if (entry.dest_fingerprint != dst->live_fingerprint) {
    return reject(
        VariantRejectionReason::kStaleDestFingerprint,
        absl::StrFormat(
            "semantic variant '%s' is stale: destination Tile16 $%03X changed "
            "(recorded 0x%016llx vs live 0x%016llx)",
            entry.variant_id, dst->tile16_id,
            static_cast<unsigned long long>(entry.dest_fingerprint),
            static_cast<unsigned long long>(dst->live_fingerprint)));
  }

  // Verify declared water depth agrees with actual live collision types.
  const ShorelineWaterDepth live_src_depth =
      DeriveWaterDepthFromTileTypes(src.tile_types, options.collision_rules);
  const ShorelineWaterDepth live_dst_depth =
      DeriveWaterDepthFromTileTypes(dst->tile_types, options.collision_rules);
  if (live_src_depth != entry.source_water_depth ||
      live_dst_depth != entry.dest_water_depth) {
    return reject(
        VariantRejectionReason::kWaterDepthMismatch,
        absl::StrFormat(
            "semantic variant '%s' water depth disagrees with live collision "
            "(declared %s, live donor %s, live dest %s)",
            entry.variant_id, ShorelineWaterDepthName(entry.source_water_depth),
            ShorelineWaterDepthName(live_src_depth),
            ShorelineWaterDepthName(live_dst_depth)));
  }

  // Exact 4-quadrant spatial collision must match expected and each other.
  std::array<bool, 4> col_bad{};
  std::string col_why;
  for (int q = 0; q < 4; ++q) {
    const uint8_t exp = (*entry.expected_collision_types)[q];
    if (src.tile_types[q] != exp || dst->tile_types[q] != exp) {
      col_bad[q] = true;
      if (col_why.empty()) {
        col_why = absl::StrFormat(
            "semantic variant '%s' %s collision mismatch (expected $%02X, "
            "donor $%02X, dest $%02X)",
            entry.variant_id, kCorner[q], exp, src.tile_types[q],
            dst->tile_types[q]);
      }
    }
  }
  if (!col_why.empty()) {
    return reject(VariantRejectionReason::kCollisionMismatch,
                  std::move(col_why), col_bad);
  }

  // Exact 4-quadrant priority must match expected and each other.
  std::array<bool, 4> pri_bad{};
  std::string pri_why;
  const auto src_pri = src.PriorityArray();
  const auto dst_pri = dst->PriorityArray();
  for (int q = 0; q < 4; ++q) {
    const bool exp = (*entry.expected_priority)[q];
    if (src_pri[q] != exp || dst_pri[q] != exp) {
      pri_bad[q] = true;
      if (pri_why.empty()) {
        pri_why = absl::StrFormat(
            "semantic variant '%s' %s priority mismatch (expected %d, donor "
            "%d, dest %d)",
            entry.variant_id, kCorner[q], exp ? 1 : 0, src_pri[q] ? 1 : 0,
            dst_pri[q] ? 1 : 0);
      }
    }
  }
  if (!pri_why.empty()) {
    return reject(VariantRejectionReason::kPriorityMismatch, std::move(pri_why),
                  pri_bad);
  }

  // Hazard safety: never allow blocking hazards or mismatched hazards.
  if (dst->hazards.HasBlockingShorelineHazard() ||
      (!options.allow_blocking_hazard_tiles &&
       src.hazards.HasBlockingShorelineHazard()) ||
      src.hazards != dst->hazards) {
    return reject(
        VariantRejectionReason::kHazardUnsafe,
        absl::StrFormat(
            "semantic variant '%s' is unsafe due to hazard metadata (donor "
            "[%s] vs dest [%s])",
            entry.variant_id, src.hazards.Describe(), dst->hazards.Describe()));
  }

  // Animation safety across all 4 quadrants.
  std::array<bool, 4> anim_bad{};
  std::string anim_why;
  for (int q = 0; q < 4; ++q) {
    std::string q_why;
    if (!CompareVariantAnimationSafety(src.resolution.quadrants[q],
                                       dst->resolution.quadrants[q], &q_why)) {
      anim_bad[q] = true;
      if (anim_why.empty()) {
        anim_why = absl::StrFormat("semantic variant '%s' %s %s",
                                   entry.variant_id, kCorner[q], q_why);
      }
    }
  }
  if (!anim_why.empty()) {
    return reject(VariantRejectionReason::kAnimationUnsafe, std::move(anim_why),
                  anim_bad);
  }

  // Render destination pixels and verify colors if different colors disallowed.
  std::array<sea_zora::PreviewPixel, 256> dst_px{};
  std::array<uint16_t, 256> dst_bgr555{};
  std::array<uint8_t, 256> dst_trans_mask{};
  if (!RenderTileViaPalette(*dst, dest.palette, &dst_px, &dst_bgr555,
                            &dst_trans_mask)) {
    return reject(
        VariantRejectionReason::kUnresolvedGraphics,
        absl::StrFormat(
            "semantic variant '%s' destination Tile16 $%03X exceeds palette",
            entry.variant_id, dst->tile16_id));
  }
  if (!entry.allow_different_colors) {
    std::array<bool, 4> px_bad{};
    int diff = 0;
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        const size_t p = static_cast<size_t>(y * 16 + x);
        const int q = (y / 8) * 2 + (x / 8);
        if (src_trans_mask[p] != dst_trans_mask[p] ||
            (src_trans_mask[p] == 0 && src_in_dst_bgr555[p] != dst_bgr555[p])) {
          ++diff;
          px_bad[q] = true;
        }
      }
    }
    if (diff > 0) {
      return reject(
          VariantRejectionReason::kColorMismatchWhenDisallowed,
          absl::StrFormat(
              "semantic variant '%s' forbids color differences but %d pixels "
              "differ",
              entry.variant_id, diff),
          px_bad);
    }
  }

  if (out_dest_px)
    *out_dest_px = dst_px;
  VariantValidationResult ok;
  ok.accepted = true;
  return ok;
}

inline std::optional<PhysicalTileRecord> ExtractPhysicalTileRecord(
    const zelda3::Overworld& overworld, const zelda3::OverworldMap& map,
    int screen, int tile16_id, const gfx::Tile16& def,
    const std::array<uint8_t, zelda3::kNumTileTypes>& collision_types,
    const ProjectGraphicsSource* graphics_source,
    const sea_zora::PreviewConfigInfo* cfg, bool require_built,
    bool external_hazard,
    const zelda3::OverworldCollisionRuleSet* collision_rules) {
  PhysicalTileRecord rec;
  rec.tile16_id = tile16_id;
  rec.has_page_tile16_override =
      overworld.HasPageTile16Override(screen, static_cast<uint16_t>(tile16_id));
  const auto& display_words = map.graphics_display_override().display_words;
  rec.has_display_override =
      display_words.find(static_cast<uint16_t>(tile16_id)) !=
      display_words.end();

  rec.resolution = sea_zora::ResolveMapTile(
      map, def, tile16_id, graphics_source, require_built, cfg);
  rec.resolution.screen = screen;
  if (!rec.resolution.built) {
    rec.resolved = false;
    rec.unresolved_reason = rec.resolution.reason;
    return rec;
  }

  rec.has_collision = true;
  for (int q = 0; q < 4; ++q) {
    rec.tile_types[q] = collision_types[def.tiles_info[q].id_ & 0x1FF];
  }

  const auto& blockset = map.current_tile16_blockset();
  const size_t base = static_cast<size_t>(tile16_id / 8) * 0x800 +
                      static_cast<size_t>(tile16_id % 8) * 0x10;
  if (base + 15 * 0x80 + 16 <= blockset.size()) {
    rec.has_pixels = true;
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        rec.blockset_indices[static_cast<size_t>(y * 16 + x)] =
            blockset[base + static_cast<size_t>(y) * 0x80 +
                     static_cast<size_t>(x)];
      }
    }
  } else {
    rec.has_pixels = false;
    rec.resolved = false;
    rec.unresolved_reason = "Tile16 is outside the map's built Tile16 blockset";
    return rec;
  }

  rec.resolved = true;
  FinalizePhysicalTileRecord(&rec, map.current_palette(), external_hazard,
                             collision_rules);
  return rec;
}

}  // namespace kit_internal

// Pure physical-page Tile16 brush -> destination-local TileBrush remapper.
// Operates strictly on the provided physical-page snapshots with zero
// hardcoded donor IDs and zero silent raw-ID fallback.
inline ShorelineRemapResult RemapShorelineBrush(
    const PhysicalPageSnapshot& source, const PhysicalPageSnapshot& dest,
    const zelda3::TileBrush& source_brush,
    const ShorelineRemapOptions& options = {}) {
  ShorelineRemapResult out;
  out.source_screen = source.screen;
  out.dest_screen = dest.screen;

  const auto fail_top = [&](std::string why) {
    out.ok = false;
    out.error = std::move(why);
    out.remapped_brush = zelda3::TileBrush{};
    return out;
  };

  if (options.graphics_dirty) {
    return fail_top(
        "Project graphics have unsaved edits; save or revert before remapping "
        "a shoreline brush.");
  }
  if (!source_brush.valid()) {
    return fail_top(
        "Source shoreline brush is invalid or has no opaque cells.");
  }
  if (source.screen < 0 || dest.screen < 0) {
    return fail_top("Source or destination physical page is unbound.");
  }
  if (!source.built) {
    return fail_top(source.error.empty() ? "Source physical page is not built."
                                         : source.error);
  }
  if (!dest.built) {
    return fail_top(dest.error.empty()
                        ? "Destination physical page is not built."
                        : dest.error);
  }
  if (source.palette.empty() || dest.palette.empty()) {
    return fail_top(
        "Source or destination physical page palette is unavailable.");
  }

  out.width = source_brush.width;
  out.height = source_brush.height;
  out.cells.reserve(source_brush.tile_ids.size());

  std::vector<int> remapped_ids(source_brush.tile_ids.size(),
                                zelda3::TileBrush::kTransparentTile);

  uint64_t fp = 0xcbf29ce484222325ULL;
  variant_internal::MixHash(&fp, static_cast<uint64_t>(source.screen));
  variant_internal::MixHash(&fp, static_cast<uint64_t>(dest.screen));
  variant_internal::MixHash(&fp, static_cast<uint64_t>(out.width));
  variant_internal::MixHash(&fp, static_cast<uint64_t>(out.height));
  if (options.variant_table != nullptr) {
    variant_internal::MixHash(&fp, options.variant_table->Fingerprint());
  }

  for (int i = 0; i < out.width * out.height; ++i) {
    ShorelineCellRemap cell;
    cell.dx = i % out.width;
    cell.dy = i / out.width;
    cell.source_tile16 = source_brush.tile_ids[static_cast<size_t>(i)];
    variant_internal::MixHash(&fp,
                              static_cast<uint64_t>(cell.source_tile16 + 2));

    // Step 0: Transparent holes are always retained verbatim.
    if (zelda3::TileBrush::IsTransparent(cell.source_tile16)) {
      cell.dest_tile16 = zelda3::TileBrush::kTransparentTile;
      cell.match_kind = ShorelineMatchKind::kTransparent;
      remapped_ids[static_cast<size_t>(i)] =
          zelda3::TileBrush::kTransparentTile;
      ++out.transparent_count;
      out.cells.push_back(std::move(cell));
      continue;
    }

    const auto record_cell = [&]() {
      switch (cell.match_kind) {
        case ShorelineMatchKind::kIdenticalId:
          ++out.identical_count;
          break;
        case ShorelineMatchKind::kLocalEquivalent:
          ++out.remapped_local_count;
          break;
        case ShorelineMatchKind::kSemanticVariant:
          ++out.semantic_variant_count;
          break;
        case ShorelineMatchKind::kTransparent:
          ++out.transparent_count;
          break;
        case ShorelineMatchKind::kBlocked:
          ++out.blocked_count;
          if (out.first_failure < 0)
            out.first_failure = i;
          break;
        case ShorelineMatchKind::kUnresolved:
          ++out.unresolved_count;
          if (out.first_failure < 0)
            out.first_failure = i;
          break;
      }
      variant_internal::MixHash(&fp,
                                static_cast<uint64_t>(cell.dest_tile16 + 2));
      variant_internal::MixHash(&fp, static_cast<uint64_t>(cell.match_kind));
      variant_internal::MixHash(&fp, cell.source_tile_fingerprint);
      variant_internal::MixHash(&fp, cell.dest_tile_fingerprint);
      for (const auto& sig : cell.dest_signature) {
        variant_internal::MixString(&fp, sig);
      }
      out.cells.push_back(std::move(cell));
    };

    // Step 1: Resolve source tile on the physical source page.
    const PhysicalTileRecord* src = source.FindTile(cell.source_tile16);
    if (src == nullptr || !src->resolved || !src->resolution.built) {
      cell.match_kind = ShorelineMatchKind::kUnresolved;
      cell.quadrant_bad = {true, true, true, true};
      cell.reason =
          src == nullptr
              ? absl::StrFormat(
                    "Source $%02X Tile16 $%03X is outside the page catalog",
                    source.screen, cell.source_tile16)
              : absl::StrFormat("Source $%02X Tile16 $%03X: %s", source.screen,
                                cell.source_tile16,
                                src->unresolved_reason.empty()
                                    ? "unresolved"
                                    : src->unresolved_reason);
      record_cell();
      continue;
    }
    if (!src->has_collision) {
      cell.match_kind = ShorelineMatchKind::kUnresolved;
      cell.quadrant_bad = {true, true, true, true};
      cell.reason =
          absl::StrFormat("Source $%02X Tile16 $%03X has no collision metadata",
                          source.screen, cell.source_tile16);
      record_cell();
      continue;
    }
    if (!src->has_pixels) {
      cell.match_kind = ShorelineMatchKind::kUnresolved;
      cell.quadrant_bad = {true, true, true, true};
      cell.reason =
          absl::StrFormat("Source $%02X Tile16 $%03X has no rendered pixels",
                          source.screen, cell.source_tile16);
      record_cell();
      continue;
    }
    std::string src_q_err;
    if (!kit_internal::ValidateQuadrantSources(
            src->resolution, "Source", &src_q_err, &cell.quadrant_bad)) {
      cell.match_kind = ShorelineMatchKind::kUnresolved;
      cell.reason = std::move(src_q_err);
      record_cell();
      continue;
    }

    cell.source_px = src->native_pixels;
    cell.source_tile_fingerprint = src->live_fingerprint;

    if (!options.allow_blocking_hazard_tiles &&
        src->hazards.HasBlockingShorelineHazard()) {
      cell.match_kind = ShorelineMatchKind::kBlocked;
      cell.quadrant_bad = {true, true, true, true};
      cell.reason = absl::StrFormat(
          "Source Tile16 $%03X carries blocking hazard (%s); refused for "
          "shoreline remap",
          src->tile16_id, src->hazards.Describe());
      record_cell();
      continue;
    }

    // Step 2: Render source pixels through destination palette.
    std::array<uint16_t, 256> src_in_dst_bgr555{};
    std::array<uint8_t, 256> src_trans_mask{};
    if (!RenderTileViaPalette(*src, dest.palette,
                              &cell.source_in_dest_palette_px,
                              &src_in_dst_bgr555, &src_trans_mask)) {
      cell.match_kind = ShorelineMatchKind::kUnresolved;
      cell.quadrant_bad = {true, true, true, true};
      cell.reason = absl::StrFormat(
          "Source Tile16 $%03X cannot be rendered through destination $%02X "
          "palette",
          src->tile16_id, dest.screen);
      record_cell();
      continue;
    }
    cell.has_pixels = true;

    // Step 3: Prefer identical Tile16 ID on destination if safe.
    std::string identical_failure_reason;
    std::array<bool, 4> identical_bad{};
    const PhysicalTileRecord* same_dst = dest.FindTile(cell.source_tile16);
    if (same_dst != nullptr) {
      const auto eval = kit_internal::EvaluateExactCandidate(
          *src, src_in_dst_bgr555, src_trans_mask, *same_dst, dest.palette,
          options);
      if (eval.has_dest_px)
        cell.dest_px = eval.dest_px;
      if (eval.match) {
        cell.dest_tile16 = same_dst->tile16_id;
        cell.match_kind = ShorelineMatchKind::kIdenticalId;
        cell.dest_signature = same_dst->resolution.signature;
        cell.dest_tile_fingerprint = same_dst->live_fingerprint;
        remapped_ids[static_cast<size_t>(i)] = cell.dest_tile16;
        record_cell();
        continue;
      }
      identical_failure_reason = eval.first_failure;
      identical_bad = eval.quadrant_bad;
    } else {
      identical_failure_reason = absl::StrFormat(
          "identical Tile16 $%03X is absent on destination $%02X",
          cell.source_tile16, dest.screen);
      identical_bad = {true, true, true, true};
    }

    // Step 4: Search for the best deterministic safe destination-local
    // equivalent (different Tile16 ID on destination).
    const PhysicalTileRecord* best_local = nullptr;
    kit_internal::ExactCandidateEval best_eval;
    for (const auto& cand : dest.tiles) {
      if (cand.tile16_id < 0 || cand.tile16_id == cell.source_tile16)
        continue;
      if (!cand.resolved || !cand.has_collision || !cand.has_pixels)
        continue;
      if (cand.tile_types != src->tile_types)
        continue;
      if (cand.PriorityArray() != src->PriorityArray())
        continue;
      const auto eval = kit_internal::EvaluateExactCandidate(
          *src, src_in_dst_bgr555, src_trans_mask, cand, dest.palette, options);
      if (!eval.match)
        continue;
      if (best_local == nullptr) {
        best_local = &cand;
        best_eval = eval;
      } else {
        const auto cand_rank = std::make_tuple(
            eval.exact_index_match ? 1 : 0, eval.same_source_class_count,
            eval.same_drawn_palette_count, -cand.tile16_id);
        const auto best_rank = std::make_tuple(
            best_eval.exact_index_match ? 1 : 0,
            best_eval.same_source_class_count,
            best_eval.same_drawn_palette_count, -best_local->tile16_id);
        if (cand_rank > best_rank) {
          best_local = &cand;
          best_eval = eval;
        }
      }
    }
    if (best_local != nullptr) {
      cell.dest_tile16 = best_local->tile16_id;
      cell.match_kind = ShorelineMatchKind::kLocalEquivalent;
      cell.dest_px = best_eval.dest_px;
      cell.dest_signature = best_local->resolution.signature;
      cell.dest_tile_fingerprint = best_local->live_fingerprint;
      cell.reason = absl::StrFormat(
          "Remapped $%03X -> local $%03X (identical ID unsafe: %s)",
          cell.source_tile16, best_local->tile16_id, identical_failure_reason);
      remapped_ids[static_cast<size_t>(i)] = cell.dest_tile16;
      record_cell();
      continue;
    }

    // Step 5: Optional explicit per-region hand-verified semantic variant.
    if (options.variant_table != nullptr) {
      const auto matches = options.variant_table->FindMatches(
          source.screen, dest.screen, cell.source_tile16);
      if (matches.size() > 1) {
        cell.match_kind = ShorelineMatchKind::kBlocked;
        cell.variant_rejection = VariantRejectionReason::kAmbiguousDuplicate;
        cell.quadrant_bad = {true, true, true, true};
        cell.reason = absl::StrFormat(
            "Refused: %zu conflicting semantic variant entries match ($%02X -> "
            "$%02X, Tile16 $%03X)",
            matches.size(), source.screen, dest.screen, cell.source_tile16);
        record_cell();
        continue;
      }
      if (matches.size() == 1) {
        const SemanticVariantEntry& entry = *matches.front();
        std::array<sea_zora::PreviewPixel, 256> var_px{};
        const auto vres = kit_internal::EvaluateSemanticVariant(
            *options.variant_table, entry, *src, src_in_dst_bgr555,
            src_trans_mask, dest, options, &var_px);
        if (vres.accepted) {
          const PhysicalTileRecord* vdst = dest.FindTile(entry.dest_tile16);
          cell.dest_tile16 = vdst->tile16_id;
          cell.match_kind = ShorelineMatchKind::kSemanticVariant;
          cell.matched_variant_id = entry.variant_id;
          cell.matched_role = ShorelineDirectionalRoleName(entry.dest_role);
          cell.dest_px = var_px;
          cell.dest_signature = vdst->resolution.signature;
          cell.dest_tile_fingerprint = vdst->live_fingerprint;
          cell.reason = absl::StrFormat(
              "Semantic variant '%s' (%s, %s, %s): $%03X -> $%03X",
              entry.variant_id, entry.region_id,
              ShorelineDirectionalRoleName(entry.dest_role),
              ShorelineWaterDepthName(entry.dest_water_depth),
              cell.source_tile16, vdst->tile16_id);
          remapped_ids[static_cast<size_t>(i)] = cell.dest_tile16;
          record_cell();
          continue;
        }
        cell.match_kind = ShorelineMatchKind::kBlocked;
        cell.variant_rejection = vres.rejection;
        cell.quadrant_bad = vres.quadrant_bad;
        cell.reason = absl::StrFormat("No safe local equivalent (%s); %s",
                                      identical_failure_reason, vres.reason);
        record_cell();
        continue;
      }
    }

    // Step 6: Fail closed — never emit a raw source ID fallback.
    cell.match_kind = ShorelineMatchKind::kBlocked;
    cell.quadrant_bad = identical_bad;
    cell.reason = absl::StrFormat(
        "No safe local equivalent on $%02X (identical $%03X blocked: %s)",
        dest.screen, cell.source_tile16, identical_failure_reason);
    record_cell();
  }

  out.fingerprint = fp;
  if (out.blocked_count == 0 && out.unresolved_count == 0 &&
      out.matched_opaque_count() > 0) {
    zelda3::TileBrush built_brush;
    built_brush.width = out.width;
    built_brush.height = out.height;
    built_brush.tile_ids = std::move(remapped_ids);
    if (built_brush.valid()) {
      out.remapped_brush = std::move(built_brush);
      out.ok = true;
    } else {
      out.ok = false;
      out.error = "Remapped brush failed validation.";
    }
  } else {
    out.ok = false;
    out.remapped_brush = zelda3::TileBrush{};
    if (out.first_failure >= 0) {
      const auto& fc = out.cells[static_cast<size_t>(out.first_failure)];
      out.error = absl::StrFormat("Cell (%d,%d) Tile16 $%03X: %s", fc.dx, fc.dy,
                                  fc.source_tile16, fc.reason);
    } else {
      out.error = "Shoreline brush has no remappable opaque cells.";
    }
  }
  return out;
}

// Extracts a full physical-page snapshot from a loaded Overworld (useful for
// authoring variant fingerprints or inspecting a whole page catalog).
inline PhysicalPageSnapshot BuildPhysicalPageSnapshot(
    const zelda3::Overworld& overworld, int screen,
    const ProjectGraphicsSource* graphics_source = nullptr,
    const std::string& preview_config_path = "",
    const ShorelineRemapOptions& options = {},
    formation::ConfigCache* config_cache = nullptr, bool force_reload = false) {
  PhysicalPageSnapshot snap;
  snap.screen = screen;
  if (!overworld.is_loaded()) {
    snap.error = "Overworld is not loaded.";
    return snap;
  }
  const auto* map = sea_zora::internal::ResolvingMap(overworld, screen);
  if (map == nullptr) {
    snap.error = absl::StrFormat(
        "Screen $%02X is outside the loaded overworld.", screen);
    return snap;
  }
  snap.parent_map = map->parent();
  if (options.require_built_maps && !map->is_built()) {
    snap.error = absl::StrFormat(
        "Screen $%02X is not built; build both screens before remapping.",
        screen);
    return snap;
  }
  if (map->current_palette().empty()) {
    snap.error =
        absl::StrFormat("Screen $%02X has no resolved palette.", screen);
    return snap;
  }
  const auto types = overworld.GetTile8CollisionTypes(screen);
  if (!types.ok()) {
    snap.error = absl::StrFormat("Screen $%02X collision table unavailable: %s",
                                 screen, std::string(types.status().message()));
    return snap;
  }

  const sea_zora::PreviewConfigInfo cfg =
      preview_config_path.empty()
          ? sea_zora::PreviewConfigInfo{}
          : formation::internal::ConfigFor(preview_config_path, map->parent(),
                                           config_cache, force_reload);
  const auto defs = overworld.Tiles16ForMap(screen);
  snap.palette = map->current_palette();
  snap.built = true;
  snap.tiles.reserve(defs.size());
  for (int id = 0; id < static_cast<int>(defs.size()); ++id) {
    const bool ext_haz = options.external_hazard_dest_tile16_ids.count(id) > 0;
    auto rec = kit_internal::ExtractPhysicalTileRecord(
        overworld, *map, screen, id, defs[static_cast<size_t>(id)], *types,
        graphics_source, preview_config_path.empty() ? nullptr : &cfg,
        options.require_built_maps, ext_haz, options.collision_rules);
    if (rec.has_value()) {
      snap.tiles.push_back(std::move(*rec));
    }
  }
  return snap;
}

// Live Overworld entry point: extracts only the needed source tiles and
// collision/priority-compatible destination candidates (plus identical IDs and
// referenced variant targets) before running RemapShorelineBrush.
inline ShorelineRemapResult RemapShorelineBrush(
    const zelda3::Overworld& overworld, const zelda3::TileBrush& source_brush,
    int source_screen, int dest_screen,
    const ProjectGraphicsSource* graphics_source = nullptr,
    const std::string& preview_config_path = "",
    const ShorelineRemapOptions& options = {},
    formation::ConfigCache* config_cache = nullptr, bool force_reload = false) {
  ShorelineRemapResult out;
  out.source_screen = source_screen;
  out.dest_screen = dest_screen;

  const auto fail_top = [&](std::string why) {
    out.ok = false;
    out.error = std::move(why);
    out.remapped_brush = zelda3::TileBrush{};
    return out;
  };

  if (options.graphics_dirty ||
      (graphics_source != nullptr && graphics_source->any_dirty())) {
    return fail_top(
        "Project graphics have unsaved edits; save or revert before remapping "
        "a shoreline brush.");
  }
  if (!overworld.is_loaded()) {
    return fail_top("Overworld is not loaded.");
  }
  if (!source_brush.valid()) {
    return fail_top(
        "Source shoreline brush is invalid or has no opaque cells.");
  }
  if (source_screen < 0 || dest_screen < 0) {
    return fail_top("Source or destination physical page is unbound.");
  }

  const auto* src_map =
      sea_zora::internal::ResolvingMap(overworld, source_screen);
  const auto* dst_map =
      sea_zora::internal::ResolvingMap(overworld, dest_screen);
  if (src_map == nullptr || dst_map == nullptr) {
    return fail_top("Source or destination screen is outside the overworld.");
  }
  if (options.require_built_maps &&
      (!src_map->is_built() || !dst_map->is_built())) {
    return fail_top(
        "Build both source and destination screens before remapping.");
  }
  if (src_map->current_palette().empty() ||
      dst_map->current_palette().empty()) {
    return fail_top("Source or destination screen palette is unavailable.");
  }

  const auto src_types = overworld.GetTile8CollisionTypes(source_screen);
  const auto dst_types = overworld.GetTile8CollisionTypes(dest_screen);
  if (!src_types.ok()) {
    return fail_top(absl::StrFormat(
        "Source $%02X collision table unavailable: %s", source_screen,
        std::string(src_types.status().message())));
  }
  if (!dst_types.ok()) {
    return fail_top(absl::StrFormat(
        "Destination $%02X collision table unavailable: %s", dest_screen,
        std::string(dst_types.status().message())));
  }

  const sea_zora::PreviewConfigInfo src_cfg =
      preview_config_path.empty() ? sea_zora::PreviewConfigInfo{}
                                  : formation::internal::ConfigFor(
                                        preview_config_path, src_map->parent(),
                                        config_cache, force_reload);
  const sea_zora::PreviewConfigInfo dst_cfg =
      preview_config_path.empty() ? sea_zora::PreviewConfigInfo{}
                                  : formation::internal::ConfigFor(
                                        preview_config_path, dst_map->parent(),
                                        config_cache, force_reload);

  const auto src_defs = overworld.Tiles16ForMap(source_screen);
  const auto dst_defs = overworld.Tiles16ForMap(dest_screen);

  // Extract only the unique opaque source tiles referenced by source_brush.
  PhysicalPageSnapshot src_snap;
  src_snap.screen = source_screen;
  src_snap.parent_map = src_map->parent();
  src_snap.built = true;
  src_snap.palette = src_map->current_palette();

  using ColPriKey = std::pair<std::array<uint8_t, 4>, std::array<bool, 4>>;
  std::set<int> needed_source_ids;
  std::set<int> force_dest_ids;
  std::set<ColPriKey> needed_keys;

  for (int id : source_brush.tile_ids) {
    if (zelda3::TileBrush::IsTransparent(id))
      continue;
    needed_source_ids.insert(id);
    force_dest_ids.insert(id);
    if (options.variant_table != nullptr) {
      for (const auto* entry :
           options.variant_table->FindMatches(source_screen, dest_screen, id)) {
        if (entry->dest_tile16 >= 0)
          force_dest_ids.insert(entry->dest_tile16);
      }
    }
  }

  for (int id : needed_source_ids) {
    if (id < 0 || id >= static_cast<int>(src_defs.size()))
      continue;
    auto rec = kit_internal::ExtractPhysicalTileRecord(
        overworld, *src_map, source_screen, id,
        src_defs[static_cast<size_t>(id)], *src_types, graphics_source,
        preview_config_path.empty() ? nullptr : &src_cfg,
        options.require_built_maps, /*external_hazard=*/false,
        options.collision_rules);
    if (rec.has_value()) {
      if (rec->resolved && rec->has_collision) {
        needed_keys.emplace(rec->tile_types, rec->PriorityArray());
      }
      src_snap.tiles.push_back(std::move(*rec));
    }
  }

  // Filter destination candidates by O(1) (tile_types, priority) precheck plus
  // explicit identical/variant target IDs before running full ResolveMapTile.
  PhysicalPageSnapshot dst_snap;
  dst_snap.screen = dest_screen;
  dst_snap.parent_map = dst_map->parent();
  dst_snap.built = true;
  dst_snap.palette = dst_map->current_palette();

  const auto& dst_display = dst_map->graphics_display_override().display_words;
  for (int id = 0; id < static_cast<int>(dst_defs.size()); ++id) {
    const gfx::Tile16& def = dst_defs[static_cast<size_t>(id)];
    bool include = force_dest_ids.count(id) > 0;
    if (!include && !needed_keys.empty()) {
      std::array<uint8_t, 4> tt{};
      std::array<bool, 4> pri{};
      const auto ov_it = dst_display.find(static_cast<uint16_t>(id));
      const bool has_ov = ov_it != dst_display.end();
      for (int q = 0; q < 4; ++q) {
        tt[q] = (*dst_types)[def.tiles_info[q].id_ & 0x1FF];
        pri[q] = has_ov ? gfx::WordToTileInfo(ov_it->second[q]).over_
                        : def.tiles_info[q].over_;
      }
      include = needed_keys.count(ColPriKey{tt, pri}) > 0;
    }
    if (!include)
      continue;
    const bool ext_haz = options.external_hazard_dest_tile16_ids.count(id) > 0;
    auto rec = kit_internal::ExtractPhysicalTileRecord(
        overworld, *dst_map, dest_screen, id, def, *dst_types, graphics_source,
        preview_config_path.empty() ? nullptr : &dst_cfg,
        options.require_built_maps, ext_haz, options.collision_rules);
    if (rec.has_value()) {
      dst_snap.tiles.push_back(std::move(*rec));
    }
  }

  return RemapShorelineBrush(src_snap, dst_snap, source_brush, options);
}

// Bridges a ShorelineRemapResult into formation::Check so existing preview
// UI and formation::EvaluatePlacement (via PlacementRequest::check_override)
// can verify and arm remapped destination-local brushes without modifying
// formation_destination_check.h or formation_binding.h.
inline formation::Check ToFormationCheck(const ShorelineRemapResult& remap) {
  formation::Check out;
  out.source_screen = remap.source_screen;
  out.dest_screen = remap.dest_screen;
  out.width = remap.width;
  out.height = remap.height;
  if (remap.cells.empty()) {
    out.ok = false;
    out.error =
        remap.error.empty() ? "Shoreline remap unavailable." : remap.error;
    return out;
  }
  out.ok = true;
  out.first_failure = remap.first_failure;
  out.cells.reserve(remap.cells.size());
  for (const auto& sc : remap.cells) {
    formation::CellCheck cc;
    cc.dx = sc.dx;
    cc.dy = sc.dy;
    cc.quadrant_bad = sc.quadrant_bad;
    cc.has_pixels = sc.has_pixels;
    cc.source_px = sc.source_px;
    cc.dest_px = sc.dest_px;
    cc.dest_signature = sc.dest_signature;
    switch (sc.match_kind) {
      case ShorelineMatchKind::kTransparent:
        cc.tile16 = zelda3::TileBrush::kTransparentTile;
        cc.result = formation::CellResult::kEmpty;
        ++out.empty;
        break;
      case ShorelineMatchKind::kIdenticalId:
      case ShorelineMatchKind::kLocalEquivalent:
      case ShorelineMatchKind::kSemanticVariant:
        cc.tile16 = sc.dest_tile16;
        cc.result = formation::CellResult::kVerified;
        ++out.verified;
        break;
      case ShorelineMatchKind::kBlocked:
        cc.tile16 = sc.source_tile16;
        cc.result = formation::CellResult::kBlocked;
        cc.reason = sc.reason;
        ++out.blocked;
        break;
      case ShorelineMatchKind::kUnresolved:
        cc.tile16 = sc.source_tile16;
        cc.result = formation::CellResult::kUnresolved;
        cc.reason = sc.reason;
        ++out.unresolved;
        break;
    }
    out.cells.push_back(std::move(cc));
  }
  return out;
}

// Paste-time bridge for formation::PlacementRequest::check_override: converts
// a live re-remap into formation::Check and fails closed if the remapped
// destination Tile16 IDs drifted from the armed brush since preview/arming.
inline formation::Check ToVerifiedPlacementCheck(
    const ShorelineRemapResult& live_remap,
    const zelda3::TileBrush& armed_brush) {
  formation::Check out = ToFormationCheck(live_remap);
  if (!out.ok)
    return out;
  if (live_remap.width != armed_brush.width ||
      live_remap.height != armed_brush.height) {
    out.ok = false;
    out.error = absl::StrFormat(
        "Armed shoreline brush dimensions (%dx%d) do not match live remap "
        "(%dx%d); re-check and re-arm.",
        armed_brush.width, armed_brush.height, live_remap.width,
        live_remap.height);
    return out;
  }
  if (live_remap.placeable() &&
      live_remap.remapped_brush.tile_ids != armed_brush.tile_ids) {
    out.ok = false;
    out.error =
        "Armed shoreline brush is stale: destination-local Tile16 remap "
        "changed since arming; re-check and re-arm.";
    return out;
  }
  return out;
}

}  // namespace yaze::editor::lyra_shoreline

#endif  // YAZE_APP_EDITOR_OVERWORLD_LYRA_SHORELINE_KIT_H_
