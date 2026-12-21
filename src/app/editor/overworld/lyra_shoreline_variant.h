#ifndef YAZE_APP_EDITOR_OVERWORLD_LYRA_SHORELINE_VARIANT_H_
#define YAZE_APP_EDITOR_OVERWORLD_LYRA_SHORELINE_VARIANT_H_

// Explicit optional per-region semantic variant table for the Lyra common
// shoreline kit.
//
// Allows hand-verified shoreline equivalents across regions that intentionally
// use different colors/palettes while strictly preserving:
//   * directional shoreline role (edge, outer/inner corner, peninsula, etc.),
//   * cliff/bank depth and water depth,
//   * exact 4-quadrant spatial collision types,
//   * exact 4-quadrant display priority (`over_`),
//   * hazard safety (refusing $64 portal, $65 Minish-only, pit, interactive,
//     and externally flagged hazards),
//   * freshness against live source/destination tile fingerprints and optional
//     table/entry revision tags.
//
// Fail-closed: incomplete, unverified, stale, ambiguous, or unsafe variants
// are refused with an explicit reason and never trigger a raw Tile16 fallback.
// No donor screen or Tile16 IDs are hardcoded anywhere in this header.

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "zelda3/overworld/overworld_collision_audit.h"

namespace yaze::editor::lyra_shoreline {

inline constexpr const char* kSemanticVariantTableSchema =
    "yaze.lyra_shoreline_variants.v1";
inline constexpr int kSemanticVariantTableVersion = 1;

// Oracle of Secrets special hazard TileTypes (matching tile16_inventory.cc).
inline constexpr uint8_t kTileTypePortal64 = 0x64;
inline constexpr uint8_t kTileTypeMinish65 = 0x65;

enum class ShorelineDirectionalRole {
  kUnspecified = 0,
  kEdgeNorth,
  kEdgeSouth,
  kEdgeEast,
  kEdgeWest,
  kOuterCornerNW,
  kOuterCornerNE,
  kOuterCornerSW,
  kOuterCornerSE,
  kInnerCornerNW,
  kInnerCornerNE,
  kInnerCornerSW,
  kInnerCornerSE,
  kPeninsulaNorth,
  kPeninsulaSouth,
  kPeninsulaEast,
  kPeninsulaWest,
  kBridgeOrPier,
  kStairOrRamp,
  kInteriorWater,
  kInteriorLand,
};

enum class ShorelineCliffDepth {
  kUnspecified = 0,
  kFlatBeach,  // walkable beach/sand bank without cliff face
  kLowBank,    // 1-tile bank or low coast rim
  kTallCliff,  // multi-tier / tall coast cliff wall
  kOverhang,   // priority overhang / bluff or pier lip
};

enum class ShorelineWaterDepth {
  kUnspecified = 0,
  kDryLand,           // no water quadrants (e.g. cliff cap in a coast kit)
  kShallowWater,      // wadeable shallow water ($09)
  kDeepWater,         // swim deep water ($08, $4B, $80)
  kRoughWater,        // swim-gated rough water ($6C-$6F)
  kMixedShallowDeep,  // transition cell with both shallow and deep quadrants
};

inline const char* ShorelineDirectionalRoleName(ShorelineDirectionalRole role) {
  switch (role) {
    case ShorelineDirectionalRole::kUnspecified:
      return "unspecified";
    case ShorelineDirectionalRole::kEdgeNorth:
      return "edge_north";
    case ShorelineDirectionalRole::kEdgeSouth:
      return "edge_south";
    case ShorelineDirectionalRole::kEdgeEast:
      return "edge_east";
    case ShorelineDirectionalRole::kEdgeWest:
      return "edge_west";
    case ShorelineDirectionalRole::kOuterCornerNW:
      return "outer_corner_nw";
    case ShorelineDirectionalRole::kOuterCornerNE:
      return "outer_corner_ne";
    case ShorelineDirectionalRole::kOuterCornerSW:
      return "outer_corner_sw";
    case ShorelineDirectionalRole::kOuterCornerSE:
      return "outer_corner_se";
    case ShorelineDirectionalRole::kInnerCornerNW:
      return "inner_corner_nw";
    case ShorelineDirectionalRole::kInnerCornerNE:
      return "inner_corner_ne";
    case ShorelineDirectionalRole::kInnerCornerSW:
      return "inner_corner_sw";
    case ShorelineDirectionalRole::kInnerCornerSE:
      return "inner_corner_se";
    case ShorelineDirectionalRole::kPeninsulaNorth:
      return "peninsula_north";
    case ShorelineDirectionalRole::kPeninsulaSouth:
      return "peninsula_south";
    case ShorelineDirectionalRole::kPeninsulaEast:
      return "peninsula_east";
    case ShorelineDirectionalRole::kPeninsulaWest:
      return "peninsula_west";
    case ShorelineDirectionalRole::kBridgeOrPier:
      return "bridge_or_pier";
    case ShorelineDirectionalRole::kStairOrRamp:
      return "stair_or_ramp";
    case ShorelineDirectionalRole::kInteriorWater:
      return "interior_water";
    case ShorelineDirectionalRole::kInteriorLand:
      return "interior_land";
  }
  return "unspecified";
}

inline std::optional<ShorelineDirectionalRole> ParseShorelineDirectionalRole(
    std::string_view text) {
  const std::string key =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(text));
  if (key == "edge_north")
    return ShorelineDirectionalRole::kEdgeNorth;
  if (key == "edge_south")
    return ShorelineDirectionalRole::kEdgeSouth;
  if (key == "edge_east")
    return ShorelineDirectionalRole::kEdgeEast;
  if (key == "edge_west")
    return ShorelineDirectionalRole::kEdgeWest;
  if (key == "outer_corner_nw")
    return ShorelineDirectionalRole::kOuterCornerNW;
  if (key == "outer_corner_ne")
    return ShorelineDirectionalRole::kOuterCornerNE;
  if (key == "outer_corner_sw")
    return ShorelineDirectionalRole::kOuterCornerSW;
  if (key == "outer_corner_se")
    return ShorelineDirectionalRole::kOuterCornerSE;
  if (key == "inner_corner_nw")
    return ShorelineDirectionalRole::kInnerCornerNW;
  if (key == "inner_corner_ne")
    return ShorelineDirectionalRole::kInnerCornerNE;
  if (key == "inner_corner_sw")
    return ShorelineDirectionalRole::kInnerCornerSW;
  if (key == "inner_corner_se")
    return ShorelineDirectionalRole::kInnerCornerSE;
  if (key == "peninsula_north")
    return ShorelineDirectionalRole::kPeninsulaNorth;
  if (key == "peninsula_south")
    return ShorelineDirectionalRole::kPeninsulaSouth;
  if (key == "peninsula_east")
    return ShorelineDirectionalRole::kPeninsulaEast;
  if (key == "peninsula_west")
    return ShorelineDirectionalRole::kPeninsulaWest;
  if (key == "bridge_or_pier")
    return ShorelineDirectionalRole::kBridgeOrPier;
  if (key == "stair_or_ramp")
    return ShorelineDirectionalRole::kStairOrRamp;
  if (key == "interior_water")
    return ShorelineDirectionalRole::kInteriorWater;
  if (key == "interior_land")
    return ShorelineDirectionalRole::kInteriorLand;
  return std::nullopt;
}

inline const char* ShorelineCliffDepthName(ShorelineCliffDepth depth) {
  switch (depth) {
    case ShorelineCliffDepth::kUnspecified:
      return "unspecified";
    case ShorelineCliffDepth::kFlatBeach:
      return "flat_beach";
    case ShorelineCliffDepth::kLowBank:
      return "low_bank";
    case ShorelineCliffDepth::kTallCliff:
      return "tall_cliff";
    case ShorelineCliffDepth::kOverhang:
      return "overhang";
  }
  return "unspecified";
}

inline std::optional<ShorelineCliffDepth> ParseShorelineCliffDepth(
    std::string_view text) {
  const std::string key =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(text));
  if (key == "flat_beach")
    return ShorelineCliffDepth::kFlatBeach;
  if (key == "low_bank")
    return ShorelineCliffDepth::kLowBank;
  if (key == "tall_cliff")
    return ShorelineCliffDepth::kTallCliff;
  if (key == "overhang")
    return ShorelineCliffDepth::kOverhang;
  return std::nullopt;
}

inline const char* ShorelineWaterDepthName(ShorelineWaterDepth depth) {
  switch (depth) {
    case ShorelineWaterDepth::kUnspecified:
      return "unspecified";
    case ShorelineWaterDepth::kDryLand:
      return "dry_land";
    case ShorelineWaterDepth::kShallowWater:
      return "shallow_water";
    case ShorelineWaterDepth::kDeepWater:
      return "deep_water";
    case ShorelineWaterDepth::kRoughWater:
      return "rough_water";
    case ShorelineWaterDepth::kMixedShallowDeep:
      return "mixed_shallow_deep";
  }
  return "unspecified";
}

inline std::optional<ShorelineWaterDepth> ParseShorelineWaterDepth(
    std::string_view text) {
  const std::string key =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(text));
  if (key == "dry_land")
    return ShorelineWaterDepth::kDryLand;
  if (key == "shallow_water")
    return ShorelineWaterDepth::kShallowWater;
  if (key == "deep_water")
    return ShorelineWaterDepth::kDeepWater;
  if (key == "rough_water")
    return ShorelineWaterDepth::kRoughWater;
  if (key == "mixed_shallow_deep")
    return ShorelineWaterDepth::kMixedShallowDeep;
  return std::nullopt;
}

inline zelda3::OverworldCollisionCategory ClassifyTileTypeWithRules(
    uint8_t tile_type,
    const zelda3::OverworldCollisionRuleSet* rules = nullptr) {
  if (rules != nullptr) {
    return rules->Classify(tile_type);
  }
  return zelda3::ClassifyOverworldTileType(tile_type);
}

inline ShorelineWaterDepth DeriveWaterDepthFromTileTypes(
    const std::array<uint8_t, 4>& tile_types,
    const zelda3::OverworldCollisionRuleSet* rules = nullptr) {
  bool has_shallow = false;
  bool has_deep = false;
  bool has_rough = false;
  for (uint8_t tt : tile_types) {
    const auto cat = ClassifyTileTypeWithRules(tt, rules);
    if (cat == zelda3::OverworldCollisionCategory::kRoughWater) {
      has_rough = true;
    } else if (cat == zelda3::OverworldCollisionCategory::kDeepWater) {
      has_deep = true;
    } else if (cat == zelda3::OverworldCollisionCategory::kShallowWater) {
      has_shallow = true;
    }
  }
  if (has_rough)
    return ShorelineWaterDepth::kRoughWater;
  if (has_shallow && has_deep)
    return ShorelineWaterDepth::kMixedShallowDeep;
  if (has_deep)
    return ShorelineWaterDepth::kDeepWater;
  if (has_shallow)
    return ShorelineWaterDepth::kShallowWater;
  return ShorelineWaterDepth::kDryLand;
}

struct TileHazardFlags {
  bool portal_64 = false;
  bool minish_65 = false;
  bool minish_mixed = false;
  bool pit = false;
  bool interactive = false;
  bool rough_water = false;
  bool ledge = false;
  bool external_hazard = false;

  bool operator==(const TileHazardFlags&) const = default;

  // Hazards that must never be introduced onto a shoreline tile via remap or
  // semantic variant.
  bool HasBlockingShorelineHazard() const {
    return portal_64 || minish_65 || pit || interactive || external_hazard;
  }

  bool HasAnyHazard() const {
    return HasBlockingShorelineHazard() || rough_water || ledge;
  }

  std::string Describe() const {
    std::vector<const char*> names;
    if (portal_64)
      names.push_back("portal($64)");
    if (minish_65)
      names.push_back(minish_mixed ? "minish_mixed($65)" : "minish($65)");
    if (pit)
      names.push_back("pit($20)");
    if (interactive)
      names.push_back("interactive($50-$57)");
    if (rough_water)
      names.push_back("rough_water($6C-$6F)");
    if (ledge)
      names.push_back("ledge($28-$2F)");
    if (external_hazard)
      names.push_back("external_hazard/pin");
    if (names.empty())
      return "none";
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
      if (i > 0)
        out += ", ";
      out += names[i];
    }
    return out;
  }
};

inline TileHazardFlags ComputeTileHazardFlags(
    const std::array<uint8_t, 4>& tile_types, bool external_hazard = false,
    const zelda3::OverworldCollisionRuleSet* rules = nullptr) {
  TileHazardFlags flags;
  flags.external_hazard = external_hazard;
  int count_65 = 0;
  for (uint8_t tt : tile_types) {
    if (tt == kTileTypePortal64)
      flags.portal_64 = true;
    if (tt == kTileTypeMinish65) {
      flags.minish_65 = true;
      ++count_65;
    }
    const auto cat = ClassifyTileTypeWithRules(tt, rules);
    if (cat == zelda3::OverworldCollisionCategory::kPit)
      flags.pit = true;
    if (cat == zelda3::OverworldCollisionCategory::kInteractive) {
      flags.interactive = true;
    }
    if (cat == zelda3::OverworldCollisionCategory::kRoughWater) {
      flags.rough_water = true;
    }
    if (cat == zelda3::OverworldCollisionCategory::kLedge)
      flags.ledge = true;
  }
  flags.minish_mixed = (count_65 > 0 && count_65 < 4);
  return flags;
}

struct SemanticVariantEntry {
  std::string variant_id;
  std::string region_id;
  int source_screen = -1;
  int dest_screen = -1;
  int source_tile16 = -1;
  int dest_tile16 = -1;

  bool hand_verified = false;
  std::string verified_by;
  std::string verified_revision;

  ShorelineDirectionalRole source_role = ShorelineDirectionalRole::kUnspecified;
  ShorelineDirectionalRole dest_role = ShorelineDirectionalRole::kUnspecified;
  ShorelineCliffDepth source_cliff_depth = ShorelineCliffDepth::kUnspecified;
  ShorelineCliffDepth dest_cliff_depth = ShorelineCliffDepth::kUnspecified;
  ShorelineWaterDepth source_water_depth = ShorelineWaterDepth::kUnspecified;
  ShorelineWaterDepth dest_water_depth = ShorelineWaterDepth::kUnspecified;

  // Hand-verified 4-quadrant spatial invariants (TL, TR, BL, BR). Both fields
  // are required; omitting either makes the variant incomplete.
  std::optional<std::array<uint8_t, 4>> expected_collision_types;
  std::optional<std::array<bool, 4>> expected_priority;

  // Live tile fingerprints captured when the variant was hand-verified. Zero
  // is rejected as incomplete; mismatch against live pages is rejected as
  // stale.
  uint64_t source_fingerprint = 0;
  uint64_t dest_fingerprint = 0;

  // When true, destination rendered colors may intentionally differ from the
  // donor palette while all semantic, spatial, collision, priority, animation,
  // and hazard invariants still hold.
  bool allow_different_colors = true;
  std::string notes;

  bool operator==(const SemanticVariantEntry&) const = default;
};

enum class VariantRejectionReason {
  kNone = 0,
  kIncomplete,
  kNotHandVerified,
  kStaleRevision,
  kStaleSourceFingerprint,
  kStaleDestFingerprint,
  kRoleMismatch,
  kCliffDepthMismatch,
  kWaterDepthMismatch,
  kCollisionMismatch,
  kPriorityMismatch,
  kHazardUnsafe,
  kAnimationUnsafe,
  kUnresolvedGraphics,
  kAmbiguousDuplicate,
  kColorMismatchWhenDisallowed,
};

inline const char* VariantRejectionReasonName(VariantRejectionReason r) {
  switch (r) {
    case VariantRejectionReason::kNone:
      return "none";
    case VariantRejectionReason::kIncomplete:
      return "incomplete";
    case VariantRejectionReason::kNotHandVerified:
      return "not_hand_verified";
    case VariantRejectionReason::kStaleRevision:
      return "stale_revision";
    case VariantRejectionReason::kStaleSourceFingerprint:
      return "stale_source_fingerprint";
    case VariantRejectionReason::kStaleDestFingerprint:
      return "stale_dest_fingerprint";
    case VariantRejectionReason::kRoleMismatch:
      return "role_mismatch";
    case VariantRejectionReason::kCliffDepthMismatch:
      return "cliff_depth_mismatch";
    case VariantRejectionReason::kWaterDepthMismatch:
      return "water_depth_mismatch";
    case VariantRejectionReason::kCollisionMismatch:
      return "collision_mismatch";
    case VariantRejectionReason::kPriorityMismatch:
      return "priority_mismatch";
    case VariantRejectionReason::kHazardUnsafe:
      return "hazard_unsafe";
    case VariantRejectionReason::kAnimationUnsafe:
      return "animation_unsafe";
    case VariantRejectionReason::kUnresolvedGraphics:
      return "unresolved_graphics";
    case VariantRejectionReason::kAmbiguousDuplicate:
      return "ambiguous_duplicate";
    case VariantRejectionReason::kColorMismatchWhenDisallowed:
      return "color_mismatch";
  }
  return "unknown";
}

struct VariantValidationResult {
  bool accepted = false;
  VariantRejectionReason rejection = VariantRejectionReason::kNone;
  std::string reason;
  std::array<bool, 4> quadrant_bad{};
};

namespace variant_internal {

inline void MixHash(uint64_t* h, uint64_t v) {
  *h ^= v + 0x9e3779b97f4a7c15ULL + (*h << 6) + (*h >> 2);
}

inline void MixString(uint64_t* h, std::string_view s) {
  MixHash(h, s.size());
  for (unsigned char c : s) {
    MixHash(h, c);
  }
}

inline std::optional<int> ParseHexOrInt(const nlohmann::json& val, int min_v,
                                        int max_v) {
  if (val.is_number_integer()) {
    const int64_t n = val.get<int64_t>();
    if (n < min_v || n > max_v)
      return std::nullopt;
    return static_cast<int>(n);
  }
  if (val.is_number_unsigned()) {
    const uint64_t n = val.get<uint64_t>();
    if (n > static_cast<uint64_t>(max_v) || static_cast<int64_t>(n) < min_v) {
      return std::nullopt;
    }
    return static_cast<int>(n);
  }
  if (val.is_string()) {
    std::string s(absl::StripAsciiWhitespace(val.get<std::string>()));
    if (s.empty())
      return std::nullopt;
    int base = 10;
    if (s[0] == '$') {
      base = 16;
      s = s.substr(1);
    } else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
      base = 16;
      s = s.substr(2);
    }
    if (s.empty())
      return std::nullopt;
    try {
      size_t used = 0;
      const long long n = std::stoll(s, &used, base);
      if (used != s.size() || n < min_v || n > max_v)
        return std::nullopt;
      return static_cast<int>(n);
    } catch (...) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

inline std::optional<uint64_t> ParseFingerprintU64(const nlohmann::json& val) {
  if (val.is_number_unsigned()) {
    return val.get<uint64_t>();
  }
  if (val.is_number_integer()) {
    const int64_t n = val.get<int64_t>();
    if (n < 0)
      return std::nullopt;
    return static_cast<uint64_t>(n);
  }
  if (val.is_string()) {
    std::string s(absl::StripAsciiWhitespace(val.get<std::string>()));
    if (s.empty())
      return std::nullopt;
    int base = 16;
    if (s[0] == '$') {
      s = s.substr(1);
    } else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
      s = s.substr(2);
    }
    if (s.empty())
      return std::nullopt;
    try {
      size_t used = 0;
      const unsigned long long n = std::stoull(s, &used, base);
      if (used != s.size())
        return std::nullopt;
      return static_cast<uint64_t>(n);
    } catch (...) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

}  // namespace variant_internal

// Static structural/completeness check for one semantic variant entry before
// comparing against live physical-page state.
inline VariantValidationResult ValidateVariantEntryStructure(
    const SemanticVariantEntry& e) {
  const auto reject = [&](VariantRejectionReason code, std::string why) {
    VariantValidationResult out;
    out.accepted = false;
    out.rejection = code;
    out.reason = std::move(why);
    out.quadrant_bad = {true, true, true, true};
    return out;
  };
  if (absl::StripAsciiWhitespace(e.variant_id).empty()) {
    return reject(VariantRejectionReason::kIncomplete,
                  "semantic variant is missing variant_id");
  }
  if (absl::StripAsciiWhitespace(e.region_id).empty()) {
    return reject(VariantRejectionReason::kIncomplete,
                  absl::StrFormat("semantic variant '%s' is missing region_id",
                                  e.variant_id));
  }
  if (e.source_screen < 0 || e.dest_screen < 0) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat("semantic variant '%s' has invalid source/dest screen",
                        e.variant_id));
  }
  if (e.source_tile16 < 0 || e.source_tile16 > 0xFFFF || e.dest_tile16 < 0 ||
      e.dest_tile16 > 0xFFFF) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat("semantic variant '%s' has out-of-range Tile16 ID",
                        e.variant_id));
  }
  if (!e.hand_verified) {
    return reject(VariantRejectionReason::kNotHandVerified,
                  absl::StrFormat("semantic variant '%s' is not hand_verified",
                                  e.variant_id));
  }
  if (absl::StripAsciiWhitespace(e.verified_by).empty()) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat("semantic variant '%s' is missing verified_by",
                        e.variant_id));
  }
  if (absl::StripAsciiWhitespace(e.verified_revision).empty()) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat("semantic variant '%s' is missing verified_revision",
                        e.variant_id));
  }
  if (e.source_role == ShorelineDirectionalRole::kUnspecified ||
      e.dest_role == ShorelineDirectionalRole::kUnspecified) {
    return reject(VariantRejectionReason::kIncomplete,
                  absl::StrFormat(
                      "semantic variant '%s' has unspecified directional role",
                      e.variant_id));
  }
  if (e.source_role != e.dest_role) {
    return reject(
        VariantRejectionReason::kRoleMismatch,
        absl::StrFormat(
            "semantic variant '%s' changes directional role (%s -> %s)",
            e.variant_id, ShorelineDirectionalRoleName(e.source_role),
            ShorelineDirectionalRoleName(e.dest_role)));
  }
  if (e.source_cliff_depth == ShorelineCliffDepth::kUnspecified ||
      e.dest_cliff_depth == ShorelineCliffDepth::kUnspecified) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat("semantic variant '%s' has unspecified cliff depth",
                        e.variant_id));
  }
  if (e.source_cliff_depth != e.dest_cliff_depth) {
    return reject(
        VariantRejectionReason::kCliffDepthMismatch,
        absl::StrFormat("semantic variant '%s' changes cliff depth (%s -> %s)",
                        e.variant_id,
                        ShorelineCliffDepthName(e.source_cliff_depth),
                        ShorelineCliffDepthName(e.dest_cliff_depth)));
  }
  if (e.source_water_depth == ShorelineWaterDepth::kUnspecified ||
      e.dest_water_depth == ShorelineWaterDepth::kUnspecified) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat("semantic variant '%s' has unspecified water depth",
                        e.variant_id));
  }
  if (e.source_water_depth != e.dest_water_depth) {
    return reject(
        VariantRejectionReason::kWaterDepthMismatch,
        absl::StrFormat("semantic variant '%s' changes water depth (%s -> %s)",
                        e.variant_id,
                        ShorelineWaterDepthName(e.source_water_depth),
                        ShorelineWaterDepthName(e.dest_water_depth)));
  }
  if (!e.expected_collision_types.has_value()) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat(
            "semantic variant '%s' is missing expected_collision_types",
            e.variant_id));
  }
  if (!e.expected_priority.has_value()) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat("semantic variant '%s' is missing expected_priority",
                        e.variant_id));
  }
  if (e.source_fingerprint == 0 || e.dest_fingerprint == 0) {
    return reject(
        VariantRejectionReason::kIncomplete,
        absl::StrFormat(
            "semantic variant '%s' is missing source/dest live fingerprints",
            e.variant_id));
  }

  VariantValidationResult ok;
  ok.accepted = true;
  return ok;
}

struct SemanticVariantTable {
  int schema_version = kSemanticVariantTableVersion;
  std::string revision;
  std::vector<SemanticVariantEntry> entries;

  bool empty() const { return entries.empty(); }

  std::vector<const SemanticVariantEntry*> FindMatches(
      int source_screen, int dest_screen, int source_tile16) const {
    std::vector<const SemanticVariantEntry*> hits;
    for (const auto& entry : entries) {
      if (entry.source_screen == source_screen &&
          entry.dest_screen == dest_screen &&
          entry.source_tile16 == source_tile16) {
        hits.push_back(&entry);
      }
    }
    return hits;
  }

  uint64_t Fingerprint() const {
    uint64_t h = 0xcbf29ce484222325ULL;
    variant_internal::MixHash(&h, static_cast<uint64_t>(schema_version));
    variant_internal::MixString(&h, revision);
    variant_internal::MixHash(&h, entries.size());
    for (const auto& e : entries) {
      variant_internal::MixString(&h, e.variant_id);
      variant_internal::MixString(&h, e.region_id);
      variant_internal::MixHash(&h, static_cast<uint64_t>(e.source_screen));
      variant_internal::MixHash(&h, static_cast<uint64_t>(e.dest_screen));
      variant_internal::MixHash(&h, static_cast<uint64_t>(e.source_tile16));
      variant_internal::MixHash(&h, static_cast<uint64_t>(e.dest_tile16));
      variant_internal::MixHash(&h, e.hand_verified ? 1ULL : 0ULL);
      variant_internal::MixString(&h, e.verified_by);
      variant_internal::MixString(&h, e.verified_revision);
      variant_internal::MixHash(&h, static_cast<uint64_t>(e.source_role));
      variant_internal::MixHash(&h, static_cast<uint64_t>(e.dest_role));
      variant_internal::MixHash(&h,
                                static_cast<uint64_t>(e.source_cliff_depth));
      variant_internal::MixHash(&h, static_cast<uint64_t>(e.dest_cliff_depth));
      variant_internal::MixHash(&h,
                                static_cast<uint64_t>(e.source_water_depth));
      variant_internal::MixHash(&h, static_cast<uint64_t>(e.dest_water_depth));
      variant_internal::MixHash(
          &h, e.expected_collision_types.has_value() ? 1ULL : 0ULL);
      if (e.expected_collision_types.has_value()) {
        for (uint8_t tt : *e.expected_collision_types) {
          variant_internal::MixHash(&h, tt);
        }
      }
      variant_internal::MixHash(&h,
                                e.expected_priority.has_value() ? 1ULL : 0ULL);
      if (e.expected_priority.has_value()) {
        for (bool p : *e.expected_priority) {
          variant_internal::MixHash(&h, p ? 1ULL : 0ULL);
        }
      }
      variant_internal::MixHash(&h, e.source_fingerprint);
      variant_internal::MixHash(&h, e.dest_fingerprint);
      variant_internal::MixHash(&h, e.allow_different_colors ? 1ULL : 0ULL);
    }
    return h;
  }
};

inline std::string SerializeSemanticVariantTableJson(
    const SemanticVariantTable& table) {
  nlohmann::ordered_json root;
  root["schema"] = kSemanticVariantTableSchema;
  root["version"] = table.schema_version;
  root["revision"] = table.revision;
  nlohmann::ordered_json arr = nlohmann::ordered_json::array();
  for (const auto& e : table.entries) {
    nlohmann::ordered_json item;
    item["variant_id"] = e.variant_id;
    item["region_id"] = e.region_id;
    item["source_screen"] = absl::StrFormat("0x%02X", e.source_screen);
    item["dest_screen"] = absl::StrFormat("0x%02X", e.dest_screen);
    item["source_tile16"] = absl::StrFormat("0x%03X", e.source_tile16);
    item["dest_tile16"] = absl::StrFormat("0x%03X", e.dest_tile16);
    item["hand_verified"] = e.hand_verified;
    item["verified_by"] = e.verified_by;
    item["verified_revision"] = e.verified_revision;
    item["source_role"] = ShorelineDirectionalRoleName(e.source_role);
    item["dest_role"] = ShorelineDirectionalRoleName(e.dest_role);
    item["source_cliff_depth"] = ShorelineCliffDepthName(e.source_cliff_depth);
    item["dest_cliff_depth"] = ShorelineCliffDepthName(e.dest_cliff_depth);
    item["source_water_depth"] = ShorelineWaterDepthName(e.source_water_depth);
    item["dest_water_depth"] = ShorelineWaterDepthName(e.dest_water_depth);
    if (e.expected_collision_types.has_value()) {
      nlohmann::ordered_json ct = nlohmann::ordered_json::array();
      for (uint8_t tt : *e.expected_collision_types) {
        ct.push_back(absl::StrFormat("0x%02X", tt));
      }
      item["expected_collision_types"] = std::move(ct);
    }
    if (e.expected_priority.has_value()) {
      nlohmann::ordered_json pr = nlohmann::ordered_json::array();
      for (bool p : *e.expected_priority)
        pr.push_back(p);
      item["expected_priority"] = std::move(pr);
    }
    item["source_fingerprint"] = absl::StrFormat(
        "0x%016llx", static_cast<unsigned long long>(e.source_fingerprint));
    item["dest_fingerprint"] = absl::StrFormat(
        "0x%016llx", static_cast<unsigned long long>(e.dest_fingerprint));
    item["allow_different_colors"] = e.allow_different_colors;
    if (!e.notes.empty())
      item["notes"] = e.notes;
    arr.push_back(std::move(item));
  }
  root["entries"] = std::move(arr);
  return root.dump(2) + "\n";
}

inline absl::StatusOr<SemanticVariantTable> ParseSemanticVariantTableJson(
    std::string_view json_text) {
  nlohmann::json root;
  try {
    root = nlohmann::json::parse(json_text.begin(), json_text.end());
  } catch (const nlohmann::json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid shoreline variant table JSON: %s", e.what()));
  }
  if (!root.is_object()) {
    return absl::InvalidArgumentError(
        "Shoreline variant table JSON root must be an object");
  }
  if (!root.contains("schema") || !root["schema"].is_string() ||
      root["schema"].get<std::string>() != kSemanticVariantTableSchema) {
    return absl::InvalidArgumentError(
        "Unsupported shoreline variant table schema");
  }
  if (!root.contains("version") || !root["version"].is_number_integer() ||
      root["version"].get<int>() != kSemanticVariantTableVersion) {
    return absl::InvalidArgumentError(
        "Unsupported shoreline variant table version");
  }
  if (!root.contains("revision") || !root["revision"].is_string() ||
      absl::StripAsciiWhitespace(root["revision"].get<std::string>()).empty()) {
    return absl::InvalidArgumentError(
        "Shoreline variant table requires a non-empty revision string");
  }
  if (!root.contains("entries") || !root["entries"].is_array()) {
    return absl::InvalidArgumentError(
        "Shoreline variant table requires an entries array");
  }

  SemanticVariantTable table;
  table.schema_version = root["version"].get<int>();
  table.revision = root["revision"].get<std::string>();

  std::set<std::string> seen_ids;
  for (size_t i = 0; i < root["entries"].size(); ++i) {
    const auto& obj = root["entries"][i];
    if (!obj.is_object()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Variant entry %zu must be an object", i));
    }
    SemanticVariantEntry e;
    if (obj.contains("variant_id")) {
      if (!obj["variant_id"].is_string()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu variant_id must be string", i));
      }
      e.variant_id = obj["variant_id"].get<std::string>();
    }
    if (obj.contains("region_id")) {
      if (!obj["region_id"].is_string()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu region_id must be string", i));
      }
      e.region_id = obj["region_id"].get<std::string>();
    }
    if (obj.contains("source_screen")) {
      auto v = variant_internal::ParseHexOrInt(obj["source_screen"], 0, 0xFFF);
      if (!v) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu has invalid source_screen", i));
      }
      e.source_screen = *v;
    }
    if (obj.contains("dest_screen")) {
      auto v = variant_internal::ParseHexOrInt(obj["dest_screen"], 0, 0xFFF);
      if (!v) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu has invalid dest_screen", i));
      }
      e.dest_screen = *v;
    }
    if (obj.contains("source_tile16")) {
      auto v = variant_internal::ParseHexOrInt(obj["source_tile16"], 0, 0xFFFF);
      if (!v) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu has invalid source_tile16", i));
      }
      e.source_tile16 = *v;
    }
    if (obj.contains("dest_tile16")) {
      auto v = variant_internal::ParseHexOrInt(obj["dest_tile16"], 0, 0xFFFF);
      if (!v) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu has invalid dest_tile16", i));
      }
      e.dest_tile16 = *v;
    }
    if (obj.contains("hand_verified")) {
      if (!obj["hand_verified"].is_boolean()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu hand_verified must be bool", i));
      }
      e.hand_verified = obj["hand_verified"].get<bool>();
    }
    if (obj.contains("verified_by")) {
      if (!obj["verified_by"].is_string()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu verified_by must be string", i));
      }
      e.verified_by = obj["verified_by"].get<std::string>();
    }
    if (obj.contains("verified_revision")) {
      if (!obj["verified_revision"].is_string()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu verified_revision must be string", i));
      }
      e.verified_revision = obj["verified_revision"].get<std::string>();
    }
    if (obj.contains("source_role")) {
      if (!obj["source_role"].is_string()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu source_role must be string", i));
      }
      auto r =
          ParseShorelineDirectionalRole(obj["source_role"].get<std::string>());
      if (!r) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu has unknown source_role", i));
      }
      e.source_role = *r;
    }
    if (obj.contains("dest_role")) {
      if (!obj["dest_role"].is_string()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu dest_role must be string", i));
      }
      auto r =
          ParseShorelineDirectionalRole(obj["dest_role"].get<std::string>());
      if (!r) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Variant entry %zu has unknown dest_role", i));
      }
      e.dest_role = *r;
    }
    if (obj.contains("source_cliff_depth")) {
      if (!obj["source_cliff_depth"].is_string()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu source_cliff_depth must be string", i));
      }
      auto d = ParseShorelineCliffDepth(
          obj["source_cliff_depth"].get<std::string>());
      if (!d) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu has unknown source_cliff_depth", i));
      }
      e.source_cliff_depth = *d;
    }
    if (obj.contains("dest_cliff_depth")) {
      if (!obj["dest_cliff_depth"].is_string()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu dest_cliff_depth must be string", i));
      }
      auto d =
          ParseShorelineCliffDepth(obj["dest_cliff_depth"].get<std::string>());
      if (!d) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu has unknown dest_cliff_depth", i));
      }
      e.dest_cliff_depth = *d;
    }
    if (obj.contains("source_water_depth")) {
      if (!obj["source_water_depth"].is_string()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu source_water_depth must be string", i));
      }
      auto d = ParseShorelineWaterDepth(
          obj["source_water_depth"].get<std::string>());
      if (!d) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu has unknown source_water_depth", i));
      }
      e.source_water_depth = *d;
    }
    if (obj.contains("dest_water_depth")) {
      if (!obj["dest_water_depth"].is_string()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu dest_water_depth must be string", i));
      }
      auto d =
          ParseShorelineWaterDepth(obj["dest_water_depth"].get<std::string>());
      if (!d) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu has unknown dest_water_depth", i));
      }
      e.dest_water_depth = *d;
    }
    if (obj.contains("expected_collision_types")) {
      const auto& ct = obj["expected_collision_types"];
      if (!ct.is_array() || ct.size() != 4) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu expected_collision_types must have 4 entries",
            i));
      }
      std::array<uint8_t, 4> parsed{};
      for (size_t q = 0; q < 4; ++q) {
        auto tt = variant_internal::ParseHexOrInt(ct[q], 0, 0xFF);
        if (!tt) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Variant entry %zu has invalid collision type at quadrant %zu", i,
              q));
        }
        parsed[q] = static_cast<uint8_t>(*tt);
      }
      e.expected_collision_types = parsed;
    }
    if (obj.contains("expected_priority")) {
      const auto& pr = obj["expected_priority"];
      if (!pr.is_array() || pr.size() != 4) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu expected_priority must have 4 booleans", i));
      }
      std::array<bool, 4> parsed{};
      for (size_t q = 0; q < 4; ++q) {
        if (!pr[q].is_boolean()) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Variant entry %zu expected_priority[%zu] must be bool", i, q));
        }
        parsed[q] = pr[q].get<bool>();
      }
      e.expected_priority = parsed;
    }
    if (obj.contains("source_fingerprint")) {
      auto fp =
          variant_internal::ParseFingerprintU64(obj["source_fingerprint"]);
      if (!fp) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu has invalid source_fingerprint", i));
      }
      e.source_fingerprint = *fp;
    }
    if (obj.contains("dest_fingerprint")) {
      auto fp = variant_internal::ParseFingerprintU64(obj["dest_fingerprint"]);
      if (!fp) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu has invalid dest_fingerprint", i));
      }
      e.dest_fingerprint = *fp;
    }
    if (obj.contains("allow_different_colors")) {
      if (!obj["allow_different_colors"].is_boolean()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Variant entry %zu allow_different_colors must be bool", i));
      }
      e.allow_different_colors = obj["allow_different_colors"].get<bool>();
    }
    if (obj.contains("notes") && obj["notes"].is_string()) {
      e.notes = obj["notes"].get<std::string>();
    }
    if (!e.variant_id.empty() && !seen_ids.insert(e.variant_id).second) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Duplicate variant_id '%s' in shoreline variant table",
          e.variant_id));
    }
    table.entries.push_back(std::move(e));
  }
  return table;
}

inline absl::StatusOr<SemanticVariantTable> LoadSemanticVariantTableFromFile(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(absl::StrFormat(
        "Shoreline variant table file not found: %s", path.string()));
  }
  const std::string bytes((std::istreambuf_iterator<char>(in)), {});
  return ParseSemanticVariantTableJson(bytes);
}

}  // namespace yaze::editor::lyra_shoreline

#endif  // YAZE_APP_EDITOR_OVERWORLD_LYRA_SHORELINE_VARIANT_H_
