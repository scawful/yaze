#ifndef YAZE_APP_EDITOR_OVERWORLD_FORMATION_DESTINATION_CHECK_H_
#define YAZE_APP_EDITOR_OVERWORLD_FORMATION_DESTINATION_CHECK_H_

// Read-only check: can a Pattern Book formation captured on a source screen be
// reused on an explicit destination screen exactly as drawn?
//
// Every opaque Tile16 is resolved on BOTH screens with the same resolver the
// source inspector uses (page definitions, display overrides, sheet slots,
// resident transfers, palette halves, flips, animation) and compared per
// quadrant for: graphics source, palette row, flips, effective animation,
// terrain type, and finally the rendered pixels/colors. The first failing
// quadrant explains the block. Nothing is substituted, nothing is partial, and
// nothing is built, written or painted here.
//
// Placement binding (cursor, footprint, one-tile border, page edge, stale
// state) lives in formation_binding.h and wraps this check.

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/sea_zora_source_inspector.h"
#include "zelda3/overworld/tile_brush.h"

namespace yaze::editor::formation {

enum class CellResult {
  kEmpty,       // transparent cell: nothing to place
  kVerified,    // identical source, animation, terrain and pixels
  kBlocked,     // proven different (first_failure explains)
  kUnresolved,  // could not be resolved (not built / out of table)
};

struct CellCheck {
  int dx = 0, dy = 0;
  int tile16 = -1;
  CellResult result = CellResult::kEmpty;
  std::string reason;                  // first failure, empty when verified
  std::array<bool, 4> quadrant_bad{};  // highlights
  bool has_pixels = false;
  std::array<sea_zora::PreviewPixel, 256> source_px{};
  std::array<sea_zora::PreviewPixel, 256> dest_px{};
  std::array<std::string, 4> dest_signature;
};

struct Check {
  bool ok = false;
  std::string error;
  int source_screen = -1;
  int dest_screen = -1;
  int width = 0, height = 0;
  std::vector<CellCheck> cells;
  int first_failure = -1;  // index into cells (row-major) of first non-verified
  int verified = 0, blocked = 0, unresolved = 0, empty = 0;
  bool placeable() const {
    return ok && blocked == 0 && unresolved == 0 && verified > 0;
  }
};

// Optional per-(config, parent) cache so a per-frame cursor check does not
// re-read the JSON from disk every frame. `force_reload` (used at paste time)
// bypasses it so a stale config can never verify a placement.
struct ConfigCache {
  std::map<std::pair<std::string, int>, sea_zora::PreviewConfigInfo> entries;
};

namespace internal {

inline bool ExtractPixels(const zelda3::OverworldMap& map, int tile16,
                          std::array<sea_zora::PreviewPixel, 256>* out) {
  const auto& blockset = map.current_tile16_blockset();
  const auto& palette = map.current_palette();
  const size_t base = static_cast<size_t>(tile16 / 8) * 0x800 +
                      static_cast<size_t>(tile16 % 8) * 0x10;
  if (base + 15 * 0x80 + 16 > blockset.size())
    return false;
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      sea_zora::PreviewPixel px;
      px.index = blockset[base + y * 0x80 + x];
      if (px.index < palette.size()) {
        const auto rgb = palette[px.index].rgb();
        px.r = static_cast<uint8_t>(std::clamp(rgb.x, 0.0f, 255.0f));
        px.g = static_cast<uint8_t>(std::clamp(rgb.y, 0.0f, 255.0f));
        px.b = static_cast<uint8_t>(std::clamp(rgb.z, 0.0f, 255.0f));
      }
      (*out)[y * 16 + x] = px;
    }
  }
  return true;
}

inline sea_zora::PreviewConfigInfo ConfigFor(const std::string& path,
                                             int parent, ConfigCache* cache,
                                             bool force_reload) {
  if (path.empty())
    return {};
  if (cache == nullptr)
    return sea_zora::ReadPreviewConfig(path, parent);
  const auto key = std::make_pair(path, parent);
  auto it = cache->entries.find(key);
  if (force_reload || it == cache->entries.end()) {
    cache->entries[key] = sea_zora::ReadPreviewConfig(path, parent);
    it = cache->entries.find(key);
  }
  return it->second;
}

inline std::string DescribeQuadrant(const sea_zora::QuadrantSource& q) {
  std::string where;
  switch (q.cls) {
    case sea_zora::SourceClass::kNative3bpp:
      where = absl::StrFormat("native sheet $%02X", q.sheet);
      break;
    case sea_zora::SourceClass::kAnimated:
      where = absl::StrFormat("animated sheet $%02X", q.sheet);
      break;
    case sea_zora::SourceClass::kResident4bpp:
      where = q.resident.resolved ? absl::StrFormat("resident %s tile %zu",
                                                    q.resident.resource_id,
                                                    q.resident.resource_tile)
                                  : std::string("resident (origin unresolved)");
      break;
    case sea_zora::SourceClass::kNone:
      where = "no source";
      break;
  }
  return absl::StrFormat("%s, drawn $%03X pal %d%s%s", where, q.drawn_tile8,
                         q.drawn_palette, q.flip_x ? " H" : "",
                         q.flip_y ? " V" : "");
}

inline const char* AnimationText(const sea_zora::EffectiveAnimation& a) {
  switch (a.kind) {
    case sea_zora::AnimationKind::kStatic:
      return "static";
    case sea_zora::AnimationKind::kNativeSheet:
      return "engine animated sheet";
    case sea_zora::AnimationKind::kProjectFrames:
      return a.frames_differ ? "project animation" : "project frames (equal)";
    case sea_zora::AnimationKind::kUnknown:
      return "animation unknown";
  }
  return "?";
}

// Pure per-cell comparison of two resolved Tile16s (donor vs destination):
// source class/sheet/origin, palette/flips, effective animation, terrain. The
// first failing quadrant explains; every bad quadrant is flagged. nullopt
// terrain = table unavailable, which fails closed.
struct QuadrantCompare {
  std::string first;
  std::array<bool, 4> bad{};
};

inline QuadrantCompare CompareResolved(
    const sea_zora::ScreenResolution& a, const sea_zora::ScreenResolution& b,
    const std::array<std::optional<int>, 4>& terrain_a,
    const std::array<std::optional<int>, 4>& terrain_b) {
  static constexpr const char* kCorner[] = {"TL", "TR", "BL", "BR"};
  QuadrantCompare out;
  for (int q = 0; q < 4; ++q) {
    const auto& qa = a.quadrants[q];
    const auto& qb = b.quadrants[q];
    std::string why;
    if (qa.cls == sea_zora::SourceClass::kNone ||
        qb.cls == sea_zora::SourceClass::kNone) {
      why = absl::StrFormat("%s missing graphics source", kCorner[q]);
    } else if (qa.cls != qb.cls || qa.sheet != qb.sheet ||
               qa.drawn_tile8 != qb.drawn_tile8 ||
               qa.resident.resource_id != qb.resident.resource_id ||
               qa.resident.resource_tile != qb.resident.resource_tile ||
               qa.sheet_override != qb.sheet_override) {
      why = absl::StrFormat(
          "%s source differs: donor %s vs destination %s. Different sources "
          "need an explicit reviewed equivalence even if pixels look alike.",
          kCorner[q], DescribeQuadrant(qa), DescribeQuadrant(qb));
    } else if (qa.priority != qb.priority) {
      why = absl::StrFormat(
          "%s priority differs between source and destination", kCorner[q]);
    } else if (qa.drawn_palette != qb.drawn_palette || qa.flip_x != qb.flip_x ||
               qa.flip_y != qb.flip_y ||
               qa.high_palette_half != qb.high_palette_half) {
      why = absl::StrFormat(
          "%s palette/flip differs: donor %s vs destination "
          "%s",
          kCorner[q], DescribeQuadrant(qa), DescribeQuadrant(qb));
    } else if (qa.animation.kind != qb.animation.kind ||
               qa.animation.frame_count != qb.animation.frame_count ||
               qa.animation.frames_differ != qb.animation.frames_differ) {
      why = absl::StrFormat(
          "%s animation differs: donor %s (%d frames) vs destination %s (%d "
          "frames)",
          kCorner[q], AnimationText(qa.animation), qa.animation.frame_count,
          AnimationText(qb.animation), qb.animation.frame_count);
    } else if (qa.animation.kind == sea_zora::AnimationKind::kProjectFrames &&
               (qa.animation.frame_bytes.empty() ||
                qa.animation.frame_bytes != qb.animation.frame_bytes)) {
      why = absl::StrFormat("%s animation frame data missing or different",
                            kCorner[q]);
    } else if (qa.animation.kind == sea_zora::AnimationKind::kUnknown) {
      why = absl::StrFormat(
          "%s animation cannot be verified (preview config unavailable)",
          kCorner[q]);
    } else if (qa.cls == sea_zora::SourceClass::kResident4bpp &&
               (!qa.resident.resolved || !qb.resident.resolved)) {
      why = absl::StrFormat("%s resident origin unresolved: %s", kCorner[q],
                            !qa.resident.resolved
                                ? qa.resident.unresolved_reason
                                : qb.resident.unresolved_reason);
    }
    if (why.empty()) {
      if (!terrain_a[q].has_value() || !terrain_b[q].has_value()) {
        why = absl::StrFormat("%s terrain table unavailable", kCorner[q]);
      } else if (*terrain_a[q] != *terrain_b[q]) {
        why = absl::StrFormat(
            "%s terrain differs: donor type $%02X vs destination $%02X",
            kCorner[q], *terrain_a[q], *terrain_b[q]);
      }
    }
    if (!why.empty()) {
      out.bad[q] = true;
      if (out.first.empty())
        out.first = why;
    }
  }
  return out;
}

}  // namespace internal

// `brush`: row-major Tile16 ids, -1 transparent. Both screens must be built.
inline Check CheckFormation(const zelda3::Overworld& overworld,
                            const zelda3::TileBrush& brush, int source_screen,
                            int dest_screen,
                            const ProjectGraphicsSource* source,
                            const std::string& preview_config_path,
                            ConfigCache* cache = nullptr,
                            bool force_reload = false) {
  Check out;
  out.source_screen = source_screen;
  out.dest_screen = dest_screen;
  if (!overworld.is_loaded()) {
    out.error = "Overworld is not loaded.";
    return out;
  }
  if (!brush.valid()) {
    out.error = "Formation has no opaque Tile16 cells.";
    return out;
  }
  if (source_screen < 0) {
    out.error =
        "The pattern's page has no bound source screen; bind one in Page "
        "settings (preview map) so the donor can be resolved.";
    return out;
  }
  const auto* src_map =
      sea_zora::internal::ResolvingMap(overworld, source_screen);
  const auto* dst_map =
      sea_zora::internal::ResolvingMap(overworld, dest_screen);
  if (src_map == nullptr || dst_map == nullptr) {
    out.error = "Source or destination screen is outside the overworld.";
    return out;
  }
  // Source metadata may come from a parent, but BuildBitmap and painting
  // read the actual screen blockset, including page-local Tile16 graphics.
  const auto* src_pixels = overworld.overworld_map(source_screen);
  const auto* dst_pixels = overworld.overworld_map(dest_screen);
  if (!src_pixels->is_built() || !dst_pixels->is_built()) {
    out.error = "Build both screens before checking formation pixels.";
    return out;
  }
  out.ok = true;
  out.width = brush.width;
  out.height = brush.height;

  const auto cfg_for = [&](const zelda3::OverworldMap* m) {
    return internal::ConfigFor(preview_config_path, m->parent(), cache,
                               force_reload);
  };
  const sea_zora::PreviewConfigInfo src_cfg =
      preview_config_path.empty() ? sea_zora::PreviewConfigInfo{}
                                  : cfg_for(src_map);
  const sea_zora::PreviewConfigInfo dst_cfg =
      preview_config_path.empty() ? sea_zora::PreviewConfigInfo{}
                                  : cfg_for(dst_map);
  const auto src_types = overworld.GetTile8CollisionTypes(source_screen);
  const auto dst_types = overworld.GetTile8CollisionTypes(dest_screen);

  for (int i = 0; i < brush.width * brush.height; ++i) {
    CellCheck cell;
    cell.dx = i % brush.width;
    cell.dy = i / brush.width;
    cell.tile16 = brush.tile_ids[i];
    if (zelda3::TileBrush::IsTransparent(cell.tile16)) {
      cell.result = CellResult::kEmpty;
      ++out.empty;
      out.cells.push_back(std::move(cell));
      continue;
    }
    const auto fail = [&](CellResult r, std::string why) {
      cell.result = r;
      cell.reason = std::move(why);
    };
    const auto a = sea_zora::ResolveScreen(overworld, source_screen,
                                           cell.tile16, source, &src_cfg);
    const auto b = sea_zora::ResolveScreen(overworld, dest_screen, cell.tile16,
                                           source, &dst_cfg);
    if (!a.built) {
      fail(CellResult::kUnresolved,
           absl::StrFormat("Source $%02X: %s", source_screen, a.reason));
    } else if (!b.built) {
      fail(CellResult::kUnresolved,
           absl::StrFormat("Destination $%02X: %s", dest_screen, b.reason));
    } else {
      const auto def_a = sea_zora::internal::DefinitionFor(
          overworld, source_screen, cell.tile16);
      const auto def_b = sea_zora::internal::DefinitionFor(
          overworld, dest_screen, cell.tile16);
      std::array<std::optional<int>, 4> ta{}, tb{};
      if (src_types.ok() && dst_types.ok() && def_a && def_b) {
        for (int q = 0; q < 4; ++q) {
          ta[q] = (*src_types)[def_a->tiles_info[q].id_ & 0x1FF];
          tb[q] = (*dst_types)[def_b->tiles_info[q].id_ & 0x1FF];
        }
      }
      const auto cmp = internal::CompareResolved(a, b, ta, tb);
      cell.dest_signature = b.signature;
      std::string first = cmp.first;
      cell.quadrant_bad = cmp.bad;
      cell.has_pixels =
          internal::ExtractPixels(*src_pixels, cell.tile16, &cell.source_px) &&
          internal::ExtractPixels(*dst_pixels, cell.tile16, &cell.dest_px);
      if (first.empty() && cell.has_pixels) {
        int diff = 0;
        for (int p = 0; p < 256; ++p) {
          const auto& x = cell.source_px[p];
          const auto& y = cell.dest_px[p];
          const bool transparent =
              (x.index & 0x0F) == 0 && (y.index & 0x0F) == 0;
          if (!transparent &&
              (x.index != y.index || x.r != y.r || x.g != y.g || x.b != y.b))
            ++diff;
        }
        if (diff > 0) {
          first = absl::StrFormat(
              "Rendered pixels/colors differ in %d of 256 pixels although "
              "sources match",
              diff);
          for (auto& bad : cell.quadrant_bad)
            bad = true;
        }
      } else if (first.empty()) {
        first = "Rendered preview unavailable; cannot verify pixels.";
      }
      if (first.empty()) {
        cell.result = CellResult::kVerified;
      } else {
        fail(CellResult::kBlocked, first);
      }
    }
    switch (cell.result) {
      case CellResult::kVerified:
        ++out.verified;
        break;
      case CellResult::kBlocked:
        ++out.blocked;
        break;
      case CellResult::kUnresolved:
        ++out.unresolved;
        break;
      case CellResult::kEmpty:
        break;
    }
    if (cell.result != CellResult::kVerified &&
        cell.result != CellResult::kEmpty && out.first_failure < 0)
      out.first_failure = static_cast<int>(out.cells.size());
    out.cells.push_back(std::move(cell));
  }
  return out;
}

// One-line, read-only verdict of an existing Check for always-visible UI. It
// only words the result (placeable() stays the sole gate) and, when the fit
// fails, names the first conflicting cell and the next action.
struct FitSummary {
  bool fits = false;
  std::string text;
};

inline FitSummary SummarizeFit(const Check& c) {
  FitSummary s;
  if (!c.ok) {
    s.text = c.error;
    return s;
  }
  if (c.placeable()) {
    s.fits = true;
    s.text = absl::StrFormat("Fits $%02X: all %d cells verified.",
                             c.dest_screen, c.verified);
    return s;
  }
  if (c.first_failure < 0 ||
      c.first_failure >= static_cast<int>(c.cells.size())) {
    s.text = "Nothing to place: no opaque Tile16 cell was verified.";
    return s;
  }
  const auto& f = c.cells[c.first_failure];
  s.text = absl::StrFormat(
      "Does not fit $%02X: %d blocked, %d unresolved. First: cell (%d,%d) "
      "Tile16 $%03X: %s %s",
      c.dest_screen, c.blocked, c.unresolved, f.dx, f.dy, f.tile16, f.reason,
      c.unresolved > 0
          ? "Use Build donor + destination (Details > Pattern Book)."
          : "Pick another destination or paint it manually.");
  return s;
}

}  // namespace yaze::editor::formation

#endif  // YAZE_APP_EDITOR_OVERWORLD_FORMATION_DESTINATION_CHECK_H_
