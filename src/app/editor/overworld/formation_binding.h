#ifndef YAZE_APP_EDITOR_OVERWORLD_FORMATION_BINDING_H_
#define YAZE_APP_EDITOR_OVERWORLD_FORMATION_BINDING_H_

// Binds a formation destination check to the ACTUAL placement: the cursor
// anchor, the whole footprint, the one-tile border ring and the page edge.
//
// A "verified" brush is only ever pasted if, at the moment of the paste, this
// evaluator (re-run live, config re-read from disk, nothing cached) says:
//   * the brush is pasted 1:1 (no tiling, stride repeat or fill);
//   * project graphics are not dirty (unsaved sheet/palette edits);
//   * every opaque footprint cell lies on the ONE bound destination screen;
//   * the one-tile border ring lies on that same screen (a footprint that
//     touches a page edge needs an adjacent-page join, which is unsupported
//     and therefore blocked) and every ring cell resolves on the destination;
//   * every opaque cell passes CheckFormation (source class, sheet, palette,
//     animation, terrain, rendered pixels);
//   * the verdict equals the one that was previewed at this cursor (same
//     fingerprint over footprint pixels, ring ids, brush and graphics state),
//     so a changed border or edited graphics between preview and click fails.
// Anything the evaluator cannot prove fails closed with the first blocked cell.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/formation_destination_check.h"
#include "zelda3/overworld/overworld_collision_audit.h"
#include "zelda3/overworld/tile_brush.h"

namespace yaze::editor::formation {

enum class PlacementCellState {
  kSkip,          // transparent footprint cell, never written
  kOk,            // verified footprint cell
  kBlocked,       // footprint cell that blocks the placement
  kBorderOk,      // one-tile border cell that checks out
  kBorderBlocked  // border cell that blocks (off page, unresolved, ...)
};

struct PlacementCell {
  int dx = 0, dy = 0;  // relative to the anchor; border is -1..w / -1..h
  PlacementCellState state = PlacementCellState::kSkip;
  std::string reason;
};

struct PlacementVerdict {
  bool allowed = false;
  std::string headline;       // one line for the cursor tooltip / sidebar
  std::string first_failure;  // first blocked cell, empty when allowed
  int first_dx = 0, first_dy = 0;
  bool has_first = false;
  std::vector<PlacementCell> cells;  // footprint then border
  uint64_t fingerprint = 0;
  int anchor_x = 0, anchor_y = 0, width = 0, height = 0;
};

// Keep both the stored Tile8 word and the collision type, even when a
// display override supplies every visible pixel of this quadrant.
struct Contact {
  uint16_t word = 0;
  uint8_t type = 0;
};
using Contacts = std::array<Contact, 4>;

namespace internal {
// The Shrine beach uses a contact one tile above its registration. Match
// only the known door record. Read the return separately from the live exit.
struct ShrineBeach {
  bool door = false;
  int return_x = -1, return_y = -1;

  const char* At(int x, int y) const {
    if (door && x == 13 && y == 12)
      return "Shrine stair approach";
    if (door && x == 13 && y == 13)
      return "Shrine entrance $81";
    if (return_x >= 0 && return_y >= 0 && x * 16 < return_x + 16 &&
        (x + 1) * 16 > return_x && y * 16 < return_y + 16 &&
        (y + 1) * 16 > return_y)
      return "Shrine return from room $0CA";
    return nullptr;
  }
};

inline ShrineBeach ReadShrineBeach(const zelda3::Overworld* overworld,
                                   int screen, bool oracle) {
  ShrineBeach result;
  if (!oracle || screen != 0x91 || !overworld)
    return result;
  for (const auto& e : overworld->entrances()) {
    if (!e.deleted && !e.is_hole_ && e.map_id_ == 0x91 &&
        e.entrance_id_ == 0x81 && e.map_pos_ == 0x069A) {
      result.door = true;
      break;
    }
  }
  // OOSX scans from the highest row down. Preserve its room precedence.
  const auto& exits = *overworld->exits();
  for (auto it = exits.rbegin(); it != exits.rend(); ++it) {
    if (it->deleted_ || it->room_id_ != 0xCA)
      continue;
    if (it->map_id_ == 0x91) {
      result.return_x = static_cast<int>(it->x_player_) - 0x200;
      result.return_y = static_cast<int>(it->y_player_) - 0x400 + 8;
    }
    break;
  }
  return result;
}

}  // namespace internal

struct PlacementRequest {
  const zelda3::Overworld* overworld = nullptr;
  const ProjectGraphicsSource* graphics_source = nullptr;
  std::string preview_config_path;
  int source_screen = -1;
  int dest_screen = -1;
  const zelda3::TileBrush* brush = nullptr;
  int anchor_x = 0, anchor_y = 0;  // world-grid Tile16 coordinates
  int width = 0, height = 0;       // requested paste size (must equal brush)
  // Map id owning world-grid tile (gx, gy); nullopt = outside the canvas.
  std::function<std::optional<int>(int gx, int gy)> screen_of;
  // Current Tile16 id at (gx, gy); nullopt = unreadable.
  std::function<std::optional<int>(int gx, int gy)> tile_at;
  bool graphics_dirty = false;
  bool oracle_contacts = false;
  std::function<std::optional<Contacts>(int)> contacts_override;
  ConfigCache* config_cache = nullptr;
  bool fresh = false;  // paste time: bypass every cache
  // Test seam: supplies the per-cell destination check instead of resolving it
  // from the Overworld. Production leaves this empty.
  std::function<Check(bool fresh)> check_override;
  const zelda3::OverworldCollisionRuleSet* collision_rules = nullptr;
};

namespace internal {
inline void Mix(uint64_t* h, uint64_t v) {
  *h ^= v + 0x9e3779b97f4a7c15ULL + (*h << 6) + (*h >> 2);
}

using PlacementPixels = std::array<sea_zora::PreviewPixel, 256>;

inline void MixPixels(uint64_t* fp, const PlacementPixels& pixels) {
  for (const auto& px : pixels) {
    Mix(fp, (static_cast<uint64_t>(px.index) << 24) |
                (static_cast<uint64_t>(px.r) << 16) |
                (static_cast<uint64_t>(px.g) << 8) | px.b);
  }
}

// Directions with two consecutive matching 8px pairs on one straight edge.
// This describes static terrain only. An isolated island is a valid stamp.
template <typename Read>
std::string TerrainEdges(int width, int height, Read read, uint64_t* fp) {
  using Category = zelda3::OverworldCollisionCategory;
  std::string land, deep, stairs;
  for (int side = 0; side < 4; ++side) {
    const int dx = (side == 1) - (side == 3);
    const int dy = (side == 2) - (side == 0);
    int ground_run = 0, water_run = 0, stair_run = 0;
    for (int i = 0; i < (dx ? height : width); ++i) {
      const int x = dx ? (dx > 0 ? width - 1 : 0) : i;
      const int y = dy ? (dy > 0 ? height - 1 : 0) : i;
      const auto a = read(x, y);
      const auto b = read(x + dx, y + dy);
      if (a == Category::kUnknown || b == Category::kUnknown)
        return "Edges unknown";
      Mix(fp, static_cast<uint64_t>(a) * 256 + static_cast<uint64_t>(b));
      ground_run = a == Category::kWalkable && b == a ? ground_run + 1 : 0;
      water_run = a == Category::kDeepWater && b == a ? water_run + 1 : 0;
      const bool stair_pair =
          (a == Category::kStairs && b == Category::kWalkable) ||
          (a == Category::kWalkable && b == Category::kStairs) ||
          (a == Category::kStairs && b == Category::kStairs);
      stair_run = stair_pair ? stair_run + 1 : 0;
      const char label = "NESW"[side];
      if (ground_run == 2 && (land.empty() || land.back() != label))
        land += label;
      if (water_run == 2 && (deep.empty() || deep.back() != label))
        deep += label;
      if (stair_run == 2 && (stairs.empty() || stairs.back() != label))
        stairs += label;
    }
  }
  std::string text =
      absl::StrFormat("16px ground %s  deep %s", land.empty() ? "-" : land,
                      deep.empty() ? "-" : deep);
  if (!stairs.empty())
    text += "  stairs " + stairs;
  return text;
}

inline std::string PlacementEdges(const PlacementRequest& req, uint64_t* fp) {
  using Category = zelda3::OverworldCollisionCategory;
  const auto& brush = *req.brush;
  const auto types = req.overworld->GetTile8CollisionTypes(req.dest_screen);
  if (!types.ok())
    return "Edges unknown";
  const auto read = [&](int x, int y) {
    // Floor division also maps the north/west -1 sample to tile -1.
    const int tx = x < 0 ? -1 : x / 2;
    const int ty = y < 0 ? -1 : y / 2;
    const bool inside =
        tx >= 0 && ty >= 0 && tx < brush.width && ty < brush.height;
    const int id =
        inside ? brush.tile_ids[ty * brush.width + tx]
               : req.tile_at(req.anchor_x + tx, req.anchor_y + ty).value_or(-1);
    if (id < 0 || zelda3::TileBrush::IsTransparent(id))
      return Category::kUnknown;
    const auto def =
        sea_zora::internal::DefinitionFor(*req.overworld, req.dest_screen, id);
    if (!def)
      return Category::kUnknown;
    const int q = (x - 2 * tx) + 2 * (y - 2 * ty);
    const auto type = (*types)[def->tiles_info[q].id_ & 0x1FF];
    return req.collision_rules ? req.collision_rules->tile_type_table[type]
                               : zelda3::ClassifyOverworldTileType(type);
  };
  return TerrainEdges(2 * brush.width, 2 * brush.height, read, fp);
}
}  // namespace internal

inline PlacementVerdict EvaluatePlacement(const PlacementRequest& req) {
  PlacementVerdict v;
  v.anchor_x = req.anchor_x;
  v.anchor_y = req.anchor_y;
  v.width = req.width;
  v.height = req.height;
  const auto deny = [&](std::string why) {
    v.allowed = false;
    if (v.first_failure.empty())
      v.first_failure = why;
    v.headline = "Blocked: " + why;
    return v;
  };
  if ((req.overworld == nullptr && !req.check_override) ||
      req.brush == nullptr || !req.brush->valid() || !req.screen_of ||
      !req.tile_at) {
    return deny("verified placement is unavailable (no brush or canvas).");
  }
  const zelda3::TileBrush& brush = *req.brush;
  if (req.width != brush.width || req.height != brush.height) {
    return deny(absl::StrFormat(
        "paste %dx%d is not the verified %dx%d footprint (tiling, stride "
        "repeat and fill are not verified).",
        req.width, req.height, brush.width, brush.height));
  }
  if (req.graphics_dirty ||
      (req.graphics_source && req.graphics_source->any_dirty())) {
    return deny(
        "project graphics have unsaved edits; the check would not describe "
        "what the ROM/project will contain. Save or revert, then re-check.");
  }
  if (req.dest_screen < 0 || req.source_screen < 0) {
    return deny("no bound donor/destination screen.");
  }

  // Footprint + border geometry.
  const int w = brush.width, h = brush.height;
  uint64_t fp = 0xcbf29ce484222325ULL;
  internal::Mix(&fp, static_cast<uint64_t>(req.dest_screen));
  internal::Mix(&fp, static_cast<uint64_t>(req.source_screen));
  internal::Mix(&fp, static_cast<uint64_t>(req.anchor_x * 4099 + req.anchor_y));
  internal::Mix(&fp, static_cast<uint64_t>(w * 257 + h));

  const Check check =
      req.check_override
          ? req.check_override(req.fresh)
          : CheckFormation(*req.overworld, brush, req.source_screen,
                           req.dest_screen, req.graphics_source,
                           req.preview_config_path, req.config_cache,
                           /*force_reload=*/req.fresh);

  std::optional<std::pair<int, int>> first;
  const auto note_first = [&](int dx, int dy, const std::string& why) {
    if (!first.has_value()) {
      first = std::make_pair(dx, dy);
      v.first_failure = absl::StrFormat("cell (%d,%d): %s", dx, dy, why);
      v.first_dx = dx;
      v.first_dy = dy;
      v.has_first = true;
    }
  };

  bool all_ok = check.ok;
  if (!check.ok) {
    return deny(check.error.empty() ? "formation check unavailable."
                                    : check.error);
  }

  // A remap or a deferred result must still describe this exact paste.
  // Validate the row-major shape before indexing cells or first_failure.
  if (check.source_screen != req.source_screen ||
      check.dest_screen != req.dest_screen || check.width != w ||
      check.height != h || check.cells.size() != brush.tile_ids.size() ||
      check.first_failure < -1 || check.first_failure >= w * h) {
    return deny("Formation check no longer matches these pages or dimensions.");
  }
  for (int i = 0; i < w * h; ++i) {
    const auto& cell = check.cells[i];
    const int id = brush.tile_ids[i];
    if (cell.dx != i % w || cell.dy != i / w ||
        (cell.result == CellResult::kEmpty) !=
            zelda3::TileBrush::IsTransparent(id) ||
        (cell.result == CellResult::kVerified && cell.tile16 != id)) {
      return deny("The checked formation changed. Preview the brush again.");
    }
  }

  const auto shrine = internal::ReadShrineBeach(req.overworld, req.dest_screen,
                                                req.oracle_contacts);
  auto contacts = req.contacts_override;
  if (req.overworld && !contacts) {
    auto types = req.overworld->GetTile8CollisionTypes(req.dest_screen);
    if (!types.ok())
      return deny("Destination terrain is unavailable.");
    contacts = [&, table = *types](int id) -> std::optional<Contacts> {
      const auto def = sea_zora::internal::DefinitionFor(*req.overworld,
                                                         req.dest_screen, id);
      if (!def)
        return std::nullopt;
      Contacts result{};
      for (int q = 0; q < 4; ++q) {
        const auto& tile = def->tiles_info[q];
        result[q] = {gfx::TileInfoToWord(tile), table[tile.id_ & 0x1FF]};
      }
      return result;
    };
  }
  const auto remember = [&](const Contacts& data) {
    for (const auto& c : data)
      internal::Mix(&fp, (static_cast<uint64_t>(c.word) << 8) | c.type);
  };

  for (int dy = 0; dy < h; ++dy) {
    for (int dx = 0; dx < w; ++dx) {
      PlacementCell pc;
      pc.dx = dx;
      pc.dy = dy;
      const int id = brush.tile_ids[dy * w + dx];
      internal::Mix(&fp, static_cast<uint64_t>(id + 2));
      if (zelda3::TileBrush::IsTransparent(id)) {
        pc.state = PlacementCellState::kSkip;
        v.cells.push_back(pc);
        continue;
      }
      const auto screen = req.screen_of(req.anchor_x + dx, req.anchor_y + dy);
      // Include the existing Tile16 under every cell that would be replaced.
      // A newer edit inside the footprint can leave the border unchanged.
      const auto existing =
          screen == req.dest_screen
              ? req.tile_at(req.anchor_x + dx, req.anchor_y + dy)
              : std::nullopt;
      if (existing)
        internal::Mix(&fp, static_cast<uint64_t>(*existing));
      const auto& cc = check.cells[dy * w + dx];
      if (!screen.has_value()) {
        pc.state = PlacementCellState::kBlocked;
        pc.reason = "falls outside the canvas";
      } else if (*screen != req.dest_screen) {
        pc.state = PlacementCellState::kBlocked;
        pc.reason = absl::StrFormat(
            "lands on $%02X but the check is bound to destination $%02X",
            *screen, req.dest_screen);
      } else if (!existing) {
        pc.state = PlacementCellState::kBlocked;
        pc.reason = "destination tile is unreadable";
      } else if (cc.result != CellResult::kVerified) {
        pc.state = PlacementCellState::kBlocked;
        pc.reason = cc.reason.empty() ? "not verified" : cc.reason;
      } else if (contacts) {
        const auto before = contacts(*existing);
        const auto after = contacts(id);
        if (!before || !after) {
          pc.state = PlacementCellState::kBlocked;
          pc.reason = "Tile16 terrain is unreadable";
        } else {
          remember(*before);
          remember(*after);
          pc.state = PlacementCellState::kOk;
          if (req.oracle_contacts && *existing != id) {
            if (const auto* site = shrine.At((req.anchor_x + dx) % 32,
                                             (req.anchor_y + dy) % 32)) {
              pc.state = PlacementCellState::kBlocked;
              pc.reason = std::string(site) + " would change. Review manually.";
            }
            for (int q = 0; q < 4; ++q) {
              const auto special = [](uint8_t t) {
                return t == 0x64 || t == 0x65;
              };
              const auto old_type = (*before)[q].type;
              const auto new_type = (*after)[q].type;
              if (!special(old_type) && !special(new_type))
                continue;
              pc.state = PlacementCellState::kBlocked;
              pc.reason = absl::StrFormat(
                  "%s Minish tile type $%02X. Review this cell in manual mode.",
                  special(old_type) ? "Would replace" : "Would add",
                  special(old_type) ? old_type : new_type);
              break;
            }
          }
        }
      } else {
        pc.state = PlacementCellState::kOk;
      }
      for (const auto& signature : cc.dest_signature) {
        internal::Mix(&fp, signature.size());
        for (unsigned char c : signature)
          internal::Mix(&fp, c);
      }
      internal::MixPixels(&fp, cc.dest_px);
      if (pc.state == PlacementCellState::kBlocked) {
        all_ok = false;
        note_first(dx, dy, pc.reason);
      }
      v.cells.push_back(std::move(pc));
    }
  }

  // One-tile border ring (page edge / adjacent-page joins / changed ring).
  const zelda3::OverworldMap* dst_map =
      req.overworld != nullptr
          ? sea_zora::internal::ResolvingMap(*req.overworld, req.dest_screen)
          : nullptr;
  if (req.overworld != nullptr && dst_map == nullptr) {
    return deny("destination screen is outside the overworld.");
  }
  const sea_zora::PreviewConfigInfo cfg =
      dst_map != nullptr
          ? internal::ConfigFor(req.preview_config_path, dst_map->parent(),
                                req.config_cache, req.fresh)
          : sea_zora::PreviewConfigInfo{};
  for (int dy = -1; dy <= h; ++dy) {
    for (int dx = -1; dx <= w; ++dx) {
      if (dx >= 0 && dx < w && dy >= 0 && dy < h)
        continue;
      PlacementCell pc;
      pc.dx = dx;
      pc.dy = dy;
      const int gx = req.anchor_x + dx, gy = req.anchor_y + dy;
      const auto screen = req.screen_of(gx, gy);
      if (!screen.has_value()) {
        pc.state = PlacementCellState::kBorderBlocked;
        pc.reason = "border leaves the canvas (edge of the world)";
      } else if (*screen != req.dest_screen) {
        pc.state = PlacementCellState::kBorderBlocked;
        pc.reason = absl::StrFormat(
            "border is on adjacent page $%02X; the page join is not "
            "verified, keep one tile of margin inside $%02X",
            *screen, req.dest_screen);
      } else {
        const auto tile = req.tile_at(gx, gy);
        if (!tile.has_value()) {
          pc.state = PlacementCellState::kBorderBlocked;
          pc.reason = "border tile is unreadable";
        } else {
          internal::Mix(&fp, static_cast<uint64_t>(*tile) + 0x10000);
          bool bad = false;
          std::string why;
          sea_zora::ScreenResolution res;
          if (contacts) {
            if (const auto data = contacts(*tile)) {
              remember(*data);
            } else {
              bad = true;
              why = "terrain is unreadable";
            }
          }
          if (!bad && req.overworld != nullptr) {
            res = sea_zora::ResolveScreen(*req.overworld, req.dest_screen,
                                          *tile, req.graphics_source, &cfg);
            bad = !res.built;
            why = res.reason;
            // A palette or sheet edit can change a join without changing
            // the Tile16 ID, source address or terrain on either side.
            if (!bad) {
              internal::PlacementPixels pixels;
              const auto* page = req.overworld->overworld_map(req.dest_screen);
              if (!page || !page->is_built() ||
                  !internal::ExtractPixels(*page, *tile, &pixels)) {
                bad = true;
                why = "border pixels are unavailable";
              } else {
                internal::MixPixels(&fp, pixels);
              }
            }
          }
          if (!bad && req.overworld != nullptr) {
            for (const auto& signature : res.signature) {
              internal::Mix(&fp, signature.size());
              for (unsigned char c : signature)
                internal::Mix(&fp, c);
            }
            for (const auto& q : res.quadrants) {
              if (q.cls == sea_zora::SourceClass::kNone ||
                  q.animation.kind == sea_zora::AnimationKind::kUnknown ||
                  (q.cls == sea_zora::SourceClass::kResident4bpp &&
                   !q.resident.resolved)) {
                bad = true;
                why = "a border quadrant has no resolvable graphics source";
                break;
              }
            }
          }
          if (bad) {
            pc.state = PlacementCellState::kBorderBlocked;
            pc.reason = absl::StrFormat("border Tile16 $%03X: %s", *tile, why);
          } else {
            pc.state = PlacementCellState::kBorderOk;
          }
        }
      }
      if (pc.state == PlacementCellState::kBorderBlocked) {
        all_ok = false;
        note_first(dx, dy, pc.reason);
      }
      v.cells.push_back(std::move(pc));
    }
  }

  v.allowed = all_ok && check.placeable();
  if (v.allowed) {
    const auto edges = req.overworld ? internal::PlacementEdges(req, &fp)
                                     : std::string("Edges unknown");
    v.headline = absl::StrFormat("%s  $%02X (%d,%d)", edges, req.dest_screen,
                                 req.anchor_x, req.anchor_y);
  } else {
    if (!first.has_value() && check.first_failure >= 0) {
      const auto& c = check.cells[check.first_failure];
      note_first(c.dx, c.dy, c.reason);
    }
    v.headline = "Blocked at " + v.first_failure;
  }
  v.fingerprint = fp;
  return v;
}

}  // namespace yaze::editor::formation

#endif  // YAZE_APP_EDITOR_OVERWORLD_FORMATION_BINDING_H_
