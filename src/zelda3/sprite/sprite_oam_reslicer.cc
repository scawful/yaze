#include "zelda3/sprite/sprite_oam_reslicer.h"

#include <algorithm>
#include <map>
#include <sstream>
#include <utility>

#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3 {
namespace {

std::string SanitizeAsmPrefix(std::string_view prefix) {
  std::string out;
  out.reserve(prefix.size());
  for (unsigned char ch : prefix) {
    if (std::isalnum(ch) || ch == '_') {
      out.push_back(static_cast<char>(ch));
    } else if (ch == ' ' || ch == '-') {
      out.push_back('_');
    }
  }
  if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front()))) {
    out.insert(out.begin(), 'S');
  }
  return out;
}

uint8_t AdvanceChrTile(uint8_t base_tile, int col8, int row8) {
  // Standard SNES 4bpp OBJ sheet grid is 16 8x8 tiles per row.
  const int col = ((base_tile & 0x0F) + col8) & 0x0F;
  const int row = (((base_tile >> 4) & 0x0F) + row8) & 0x0F;
  return static_cast<uint8_t>((row << 4) | col);
}

}  // namespace

const char* OamAnchorModeName(OamAnchorMode mode) {
  switch (mode) {
    case OamAnchorMode::kBottomCenter:
      return "Bottom-Center";
    case OamAnchorMode::kTopLeft:
      return "Top-Left";
    case OamAnchorMode::kCenter:
      return "Center";
  }
  return "Bottom-Center";
}

uint8_t OamSlicedEntry::OamFlagsByte() const {
  return static_cast<uint8_t>(
      (vflip ? 0x80u : 0u) | (hflip ? 0x40u : 0u) | ((priority & 0x03u) << 4) |
      ((palette & 0x07u) << 1) | (name_table_page1 ? 0x01u : 0u));
}

int OamFootprintPlan::Count16x16() const {
  return static_cast<int>(
      std::count_if(entries.begin(), entries.end(),
                    [](const OamSlicedEntry& e) { return e.size == 0x02; }));
}

int OamFootprintPlan::Count8x8() const {
  return static_cast<int>(
      std::count_if(entries.begin(), entries.end(),
                    [](const OamSlicedEntry& e) { return e.size == 0x00; }));
}

int NormalizeOamDimensionPx(int value) {
  const int clamped = std::clamp(value, 8, 64);
  return ((clamped + 4) / 8) * 8;
}

OamFootprintPlan BuildOamFootprintPlan(const OamSliceSpec& input_spec) {
  OamFootprintPlan plan;
  plan.spec = input_spec;
  plan.spec.width_px = NormalizeOamDimensionPx(input_spec.width_px);
  plan.spec.height_px = NormalizeOamDimensionPx(input_spec.height_px);
  plan.spec.palette =
      static_cast<uint8_t>(std::clamp<int>(input_spec.palette, 0, 7));
  plan.spec.priority =
      static_cast<uint8_t>(std::clamp<int>(input_spec.priority, 0, 3));

  const int cols = plan.spec.width_px / 8;
  const int rows = plan.spec.height_px / 8;
  int origin_x = 0;
  int origin_y = 0;
  switch (plan.spec.anchor) {
    case OamAnchorMode::kBottomCenter:
      origin_x = plan.spec.width_px / 2;
      origin_y = plan.spec.height_px;
      break;
    case OamAnchorMode::kTopLeft:
      origin_x = 0;
      origin_y = 0;
      break;
    case OamAnchorMode::kCenter:
      origin_x = plan.spec.width_px / 2;
      origin_y = plan.spec.height_px / 2;
      break;
  }

  std::vector<std::vector<bool>> covered(
      static_cast<size_t>(rows),
      std::vector<bool>(static_cast<size_t>(cols), false));
  // Maps (row, col, size) -> emitted tile ID for symmetric H-flip mirroring.
  struct CellKey {
    int r;
    int c;
    uint8_t size;
    bool operator<(const CellKey& other) const {
      if (r != other.r)
        return r < other.r;
      if (c != other.c)
        return c < other.c;
      return size < other.size;
    }
  };
  std::map<CellKey, uint8_t> emitted_tiles;

  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols; ++c) {
      if (covered[r][c]) {
        continue;
      }
      const bool can_16 = (c + 1 < cols) && (r + 1 < rows) &&
                          !covered[r][c + 1] && !covered[r + 1][c] &&
                          !covered[r + 1][c + 1];
      const int span = can_16 ? 2 : 1;
      for (int dr = 0; dr < span; ++dr) {
        for (int dc = 0; dc < span; ++dc) {
          covered[r + dr][c + dc] = true;
        }
      }

      OamSlicedEntry entry;
      entry.dx = c * 8 - origin_x;
      entry.dy = r * 8 - origin_y;
      entry.size = can_16 ? 0x02 : 0x00;
      entry.palette = plan.spec.palette;
      entry.priority = plan.spec.priority;
      entry.name_table_page1 = plan.spec.name_table_page1;

      bool mirrored = false;
      if (plan.spec.hflip_mirror) {
        const int mirror_c = cols - c - span;
        if (mirror_c >= 0 && mirror_c < c) {
          auto found = emitted_tiles.find({r, mirror_c, entry.size});
          if (found != emitted_tiles.end()) {
            entry.tile = found->second;
            entry.hflip = true;
            mirrored = true;
          }
        }
      }
      if (!mirrored) {
        entry.tile = AdvanceChrTile(plan.spec.base_tile, c, r);
        entry.hflip = false;
      }
      emitted_tiles[{r, c, entry.size}] = entry.tile;
      plan.entries.push_back(entry);
    }
  }

  return plan;
}

std::string ExportOamDrawMultipleAsm(const OamFootprintPlan& plan,
                                     std::string_view label_prefix) {
  const std::string safe_prefix = SanitizeAsmPrefix(label_prefix);
  std::ostringstream out;
  out << "; OAM Footprint: " << plan.spec.width_px << "x" << plan.spec.height_px
      << " (" << plan.entries.size() << " entries, "
      << OamAnchorModeName(plan.spec.anchor) << " anchor)\n"
      << "; Sprite_DrawMultiple entry format: dw dx, dy : db tile, flags, $00, "
         "size\n"
      << safe_prefix << "_OamTileCount = " << plan.entries.size() << "\n"
      << safe_prefix << "_OamTable:\n";
  for (size_t i = 0; i < plan.entries.size(); ++i) {
    const auto& e = plan.entries[i];
    out << absl::StrFormat(
        "  dw %3d, %3d : db $%02X, $%02X, $00, $%02X  ; #%zu %dx%d "
        "pal=%u%s%s\n",
        e.dx, e.dy, e.tile, e.OamFlagsByte(), e.size, i, e.PixelSize(),
        e.PixelSize(), e.palette, e.hflip ? " H" : "", e.vflip ? " V" : "");
  }
  return out.str();
}

std::string ExportOamJsonManifest(const OamFootprintPlan& plan) {
  nlohmann::ordered_json root;
  root["width_px"] = plan.spec.width_px;
  root["height_px"] = plan.spec.height_px;
  root["anchor"] = OamAnchorModeName(plan.spec.anchor);
  root["oam_slots"] = plan.entries.size();
  root["size_px"] = {plan.spec.width_px, plan.spec.height_px};
  root["entries"] = nlohmann::ordered_json::array();
  for (const auto& e : plan.entries) {
    nlohmann::ordered_json item;
    item["dx"] = e.dx;
    item["dy"] = e.dy;
    item["tile"] = absl::StrFormat("$%02X", e.tile);
    item["size"] = absl::StrFormat("$%02X", e.size);
    item["size_px"] = e.PixelSize();
    item["palette"] = e.palette;
    item["hflip"] = e.hflip;
    item["vflip"] = e.vflip;
    item["flags"] = absl::StrFormat("$%02X", e.OamFlagsByte());
    root["entries"].push_back(std::move(item));
  }
  return root.dump(2) + "\n";
}

}  // namespace yaze::zelda3
