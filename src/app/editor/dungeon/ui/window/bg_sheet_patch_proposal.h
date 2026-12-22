#ifndef YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_BG_SHEET_PATCH_PROPOSAL_H_
#define YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_BG_SHEET_PATCH_PROPOSAL_H_

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_edit_context.h"

namespace yaze::editor {

struct BgSheetPatchProposalResult {
  std::string json_text;
  int changed_tile_count = 0;
  std::vector<uint16_t> affected_sheets;
  std::vector<std::string> conflicts;
  bool ok_to_install() const {
    return changed_tile_count > 0 && conflicts.empty();
  }
};

// Exports only the unique 8x8 tiles modified in a composite object pixel
// proposal as Oracle `Data/graphics/dungeon_bg_sheets.json` `tile_8x8` patch
// entries. Mirrored or shared cell coordinates are un-flipped back to source
// tile space; any disagreement on the same (sheet, tile, src_x, src_y) is
// reported in `conflicts` instead of silently picking one side.
inline BgSheetPatchProposalResult BuildBgSheetPatchProposal(
    const GraphicsEditContext& ctx, const std::vector<uint8_t>& proposed_pixels,
    const uint8_t* room_gfx, std::span<const uint8_t> room_blocks, int room_id,
    int object_id) {
  BgSheetPatchProposalResult result;
  const int w = ctx.pattern_width;
  const int h = ctx.pattern_height;
  if (!room_gfx || w <= 0 || h <= 0 ||
      proposed_pixels.size() != static_cast<size_t>(w * h)) {
    return result;
  }

  auto find_slot = [&](uint16_t sheet_id) -> int {
    const int limit = static_cast<int>(std::min<size_t>(room_blocks.size(), 8));
    for (int slot = 0; slot < limit; ++slot) {
      if (room_blocks[slot] == sheet_id) {
        return slot;
      }
    }
    return -1;
  };

  struct TileAccum {
    std::array<uint8_t, 64> expected{};
    std::array<uint8_t, 64> proposed{};
    std::array<bool, 64> has_proposed{};
    std::array<bool, 64> conflicted{};
  };

  std::map<std::pair<uint16_t, uint16_t>, TileAccum> tiles;
  for (size_t i = 0; i < ctx.pattern_cells.size(); ++i) {
    const auto& cell = ctx.pattern_cells[i];
    if (cell.target >= ctx.targets.size()) {
      continue;
    }
    const auto& target = ctx.targets[cell.target];
    if (target.tile_index >= 64) {
      continue;
    }
    const int slot = find_slot(target.sheet_id);
    if (slot < 0) {
      continue;
    }
    const auto key = std::make_pair(target.sheet_id, target.tile_index);
    auto [it, inserted] = tiles.try_emplace(key);
    auto& acc = it->second;
    const int base_tx = static_cast<int>(target.tile_index % 16) * 8;
    const int base_ty = static_cast<int>(target.tile_index / 16) * 8;
    if (inserted) {
      for (int sy = 0; sy < 8; ++sy) {
        for (int sx = 0; sx < 8; ++sx) {
          const int sheet_offset = (base_ty + sy) * 128 + (base_tx + sx);
          acc.expected[sy * 8 + sx] =
              room_gfx[slot * 4096 + sheet_offset] & 0x07;
        }
      }
      acc.proposed = acc.expected;
    }

    for (int ly = 0; ly < 8; ++ly) {
      const int py = cell.y * 8 + ly;
      if (py < 0 || py >= h) {
        continue;
      }
      for (int lx = 0; lx < 8; ++lx) {
        const int px = cell.x * 8 + lx;
        if (px < 0 || px >= w) {
          continue;
        }
        const int sx = cell.hflip ? (7 - lx) : lx;
        const int sy = cell.vflip ? (7 - ly) : ly;
        const size_t tidx = static_cast<size_t>(sy * 8 + sx);
        const uint8_t value = proposed_pixels[py * w + px] & 0x07;
        if (acc.has_proposed[tidx] && acc.proposed[tidx] != value) {
          if (!acc.conflicted[tidx]) {
            acc.conflicted[tidx] = true;
            result.conflicts.push_back(
                absl::StrFormat("sheet $%02X tile $%02X (%d,%d)", key.first,
                                key.second, sx, sy));
          }
          continue;
        }
        acc.has_proposed[tidx] = true;
        acc.proposed[tidx] = value;
      }
    }
  }

  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string entries;
  for (const auto& [key, acc] : tiles) {
    if (acc.proposed == acc.expected) {
      continue;
    }
    ++result.changed_tile_count;
    if (result.affected_sheets.empty() ||
        result.affected_sheets.back() != key.first) {
      bool seen = false;
      for (uint16_t s : result.affected_sheets) {
        if (s == key.first) {
          seen = true;
          break;
        }
      }
      if (!seen) {
        result.affected_sheets.push_back(key.first);
      }
    }
    if (!entries.empty()) {
      entries += ",\n";
    }
    auto format_rows = [&](const std::array<uint8_t, 64>& data) {
      std::string out;
      for (int y = 0; y < 8; ++y) {
        out += "      \"";
        for (int x = 0; x < 8; ++x) {
          out += kHex[data[y * 8 + x] & 0x07];
        }
        out += (y < 7) ? "\",\n" : "\"\n";
      }
      return out;
    };
    entries += absl::StrFormat(
        "  {\n"
        "    \"name\": \"room_%03x_obj_%03x_s%02x_t%02x\",\n"
        "    \"kind\": \"tile_8x8\",\n"
        "    \"sheet\": \"0x%02X\",\n"
        "    \"tile\": \"0x%02X\",\n"
        "    \"expected_rows\": [\n%s    ],\n"
        "    \"rows\": [\n%s    ]\n"
        "  }",
        room_id, object_id, key.first, key.second, key.first, key.second,
        format_rows(acc.expected), format_rows(acc.proposed));
  }

  if (result.changed_tile_count > 0) {
    result.json_text = "[\n" + entries + "\n]\n";
  }
  return result;
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_UI_WINDOW_BG_SHEET_PATCH_PROPOSAL_H_
