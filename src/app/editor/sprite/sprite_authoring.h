#ifndef YAZE_APP_EDITOR_SPRITE_SPRITE_AUTHORING_H_
#define YAZE_APP_EDITOR_SPRITE_SPRITE_AUTHORING_H_

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"

#include "app/editor/sprite/zsprite.h"
#include "app/gfx/types/snes_palette.h"
#include "core/sprite_asset.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::editor::sprite_authoring {
inline absl::StatusOr<gfx::PaletteGroup> BindPaletteRows(
    const project::SpriteAssetBinding& binding,
    const gfx::PaletteGroup& defaults, const gfx::PaletteGroup& global,
    const gfx::PaletteGroup& aux1, const gfx::PaletteGroup& aux2,
    const gfx::PaletteGroup& aux3) {
  gfx::PaletteGroup result;
  for (size_t i = 0; i < 8; ++i) {
    const auto& row = binding.palette_rows[i];
    const gfx::PaletteGroup* group = nullptr;
    int index = row.index;
    if (row.group == "auto") {
      group = &defaults;
      index = i;
    } else if (row.group == "global_sprites")
      group = &global;
    else if (row.group == "sprites_aux1")
      group = &aux1;
    else if (row.group == "sprites_aux2")
      group = &aux2;
    else if (row.group == "sprites_aux3")
      group = &aux3;
    if (!group || index < 0 || static_cast<size_t>(index) >= group->size())
      return absl::OutOfRangeError(
          "Sprite palette binding unavailable in loaded ROM");
    const auto& source = group->palette_ref(index);
    if (row.group != "auto" && (source.size() == 7 || source.size() == 60)) {
      // Bind a packed ROM row into the selected OAM row. Seven-color
      // bindings retain the independent right half (environment/equipment).
      gfx::SnesPalette bound;
      if (i < defaults.size())
        bound = defaults.palette_ref(i);
      while (bound.size() < 16)
        bound.AddColor(gfx::SnesColor(uint16_t{0}));
      bound[0].set_transparent(true);
      const int first = source.size() == 60 && i >= 1 && i <= 4
                            ? static_cast<int>(i - 1) * 15
                            : 0;
      const int count = source.size() == 60 ? 15 : 7;
      for (int c = 0; c < count; ++c) {
        bound[c + 1] = source[first + c];
        bound[c + 1].set_transparent(false);
      }
      result.AddPalette(bound);
    } else {
      result.AddPalette(source);
    }
  }
  return result;
}

inline absl::Status ValidateDrawAdapter(const zsprite::ZSprite& sprite,
                                        const std::string& adapter) {
  if (adapter == "literal_v1")
    return absl::OkStatus();
  if (adapter != "oracle_maple_v1")
    return absl::InvalidArgumentError("Unsupported draw adapter");
  for (const auto& frame : sprite.editor.Frames)
    for (const auto& tile : frame.Tiles)
      if (tile.x != 128 || !tile.size)
        return absl::FailedPreconditionError(
            "Maple's current driver requires X offset 0 and 16x16 tiles");
  return absl::OkStatus();
}

// ZSpriteMaker GetASM subtracts these canvas coordinates from stored bytes.
constexpr int kOriginX = 128;
constexpr int kOriginY = 112;
constexpr size_t kMaxFrames = 256;  // Animation endpoints are bytes.

inline int OffsetX(const zsprite::OamTile& tile) {
  return int(tile.x) - kOriginX;
}
inline int OffsetY(const zsprite::OamTile& tile) {
  return int(tile.y) - kOriginY;
}

struct OamBounds {
  int min_x = 0;
  int min_y = 0;
  int max_x = 0;
  int max_y = 0;
  bool valid = false;

  int width() const { return valid ? (max_x - min_x) : 0; }
  int height() const { return valid ? (max_y - min_y) : 0; }
};

inline OamBounds ComputeFrameBounds(const zsprite::Frame& frame) {
  if (frame.Tiles.empty()) {
    return OamBounds{};
  }
  OamBounds bounds;
  bounds.valid = true;
  bounds.min_x = 32767;
  bounds.min_y = 32767;
  bounds.max_x = -32768;
  bounds.max_y = -32768;
  for (const auto& tile : frame.Tiles) {
    const int x0 = OffsetX(tile);
    const int y0 = OffsetY(tile);
    const int size = tile.size ? 16 : 8;
    bounds.min_x = std::min(bounds.min_x, x0);
    bounds.min_y = std::min(bounds.min_y, y0);
    bounds.max_x = std::max(bounds.max_x, x0 + size);
    bounds.max_y = std::max(bounds.max_y, y0 + size);
  }
  return bounds;
}

// Hit-test OAM tiles in topmost draw order (index 0 is drawn last/topmost).
// `bitmap_x`/`bitmap_y` are in 256x256 composite bitmap coordinates where the
// sprite origin sits at (origin_x, origin_y) = (128, 128).
inline int HitTestOamTile(const zsprite::Frame& frame, int bitmap_x,
                          int bitmap_y, int origin_x = 128,
                          int origin_y = 128) {
  for (size_t i = 0; i < frame.Tiles.size(); ++i) {
    const auto& tile = frame.Tiles[i];
    const int x0 = origin_x + OffsetX(tile);
    const int y0 = origin_y + OffsetY(tile);
    const int sz = tile.size ? 16 : 8;
    if (bitmap_x >= x0 && bitmap_x < x0 + sz && bitmap_y >= y0 &&
        bitmap_y < y0 + sz) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

inline std::pair<uint8_t, uint8_t> MoveOamTileWithSnap(uint8_t start_x,
                                                       uint8_t start_y,
                                                       int delta_x, int delta_y,
                                                       bool snap_8px) {
  int nx = std::clamp(static_cast<int>(start_x) + delta_x, 0, 255);
  int ny = std::clamp(static_cast<int>(start_y) + delta_y, 0, 255);
  if (snap_8px) {
    auto snap_coord = [](int v, int origin) -> int {
      const int snapped =
          origin +
          static_cast<int>(std::lround(static_cast<double>(v - origin) / 8.0)) *
              8;
      if (snapped < 0) {
        return 0;
      }
      if (snapped > 248) {
        return 248;
      }
      return snapped;
    };
    nx = snap_coord(nx, kOriginX);
    ny = snap_coord(ny, kOriginY);
  }
  return {static_cast<uint8_t>(nx), static_cast<uint8_t>(ny)};
}

enum class FootprintPreset {
  k16x16 = 0,
  k16x24Npc = 1,
  k16x32Tall = 2,
  k32x32Boss = 3
};

inline size_t FootprintTileCount(FootprintPreset preset) {
  switch (preset) {
    case FootprintPreset::k16x16:
      return 1;
    case FootprintPreset::k16x24Npc:
      return 3;
    case FootprintPreset::k16x32Tall:
      return 2;
    case FootprintPreset::k32x32Boss:
      return 4;
  }
  return 0;
}

inline absl::StatusOr<size_t> StampFootprint(zsprite::Frame& frame,
                                             FootprintPreset preset,
                                             uint16_t base_tile_id = 0,
                                             uint8_t palette = 0) {
  const size_t needed = FootprintTileCount(preset);
  if (needed == 0) {
    return absl::InvalidArgumentError("Unknown footprint preset");
  }
  if (frame.Tiles.size() + needed > 128) {
    return absl::ResourceExhaustedError("Frame cannot exceed 128 OAM tiles");
  }
  const uint16_t base = static_cast<uint16_t>(base_tile_id & 0x1FFu);
  const uint8_t pal = static_cast<uint8_t>(palette & 0x07u);
  auto next_chr = [&](uint16_t offset) -> uint16_t {
    return static_cast<uint16_t>((base + offset) & 0x1FFu);
  };

  switch (preset) {
    case FootprintPreset::k16x16:
      frame.Tiles.emplace_back(120, 104, false, false, next_chr(0), pal, true,
                               3);
      break;
    case FootprintPreset::k16x24Npc:
      frame.Tiles.emplace_back(120, 104, false, false, next_chr(0), pal, true,
                               3);
      frame.Tiles.emplace_back(120, 120, false, false, next_chr(0x20), pal,
                               false, 3);
      frame.Tiles.emplace_back(128, 120, false, false, next_chr(0x21), pal,
                               false, 3);
      break;
    case FootprintPreset::k16x32Tall:
      frame.Tiles.emplace_back(120, 96, false, false, next_chr(0), pal, true,
                               3);
      frame.Tiles.emplace_back(120, 112, false, false, next_chr(0x20), pal,
                               true, 3);
      break;
    case FootprintPreset::k32x32Boss:
      frame.Tiles.emplace_back(112, 96, false, false, next_chr(0), pal, true,
                               3);
      frame.Tiles.emplace_back(128, 96, false, false, next_chr(2), pal, true,
                               3);
      frame.Tiles.emplace_back(112, 112, false, false, next_chr(0x20), pal,
                               true, 3);
      frame.Tiles.emplace_back(128, 112, false, false, next_chr(0x22), pal,
                               true, 3);
      break;
  }
  return needed;
}

// Vanilla ALTTP 32-entry Sprite_SetupHitBox ($06:F72F) relative to sprite origin.
struct SpriteHitboxRect {
  int8_t offset_x;
  int8_t offset_y;
  uint8_t width;
  uint8_t height;
};

inline const std::array<SpriteHitboxRect, 32>& VanillaSpriteHitboxes() {
  static constexpr std::array<SpriteHitboxRect, 32> kTable = {{
      {2, 0, 12, 14},      // 0x00
      {3, 3, 1, 1},        // 0x01
      {0, 4, 16, 16},      // 0x02
      {-3, -4, 20, 21},    // 0x03
      {-6, -8, 20, 24},    // 0x04
      {0, 2, 8, 4},        // 0x05
      {2, 0, 4, 8},        // 0x06
      {-8, -16, 32, 40},   // 0x07
      {0, 12, 48, 20},     // 0x08
      {-4, -4, 24, 24},    // 0x09
      {-8, -8, 32, 40},    // 0x0A
      {0, 0, 32, 29},      // 0x0B
      {-8, -10, 32, 36},   // 0x0C
      {-16, -16, 48, 48},  // 0x0D
      {2, 2, 12, 60},      // 0x0E
      {2, 2, 12, 124},     // 0x0F
      {2, 2, 60, 12},      // 0x10
      {2, 2, 124, 12},     // 0x11
      {2, -3, 12, 17},     // 0x12
      {-8, -12, 32, 28},   // 0x13
      {2, 2, 4, 4},        // 0x14
      {2, 10, 12, 2},      // 0x15
      {-16, 0, 48, 28},    // 0x16
      {-8, -12, 32, 20},   // 0x17
      {-12, 16, 40, 10},   // 0x18
      {4, 4, 8, 4},        // 0x19
      {-4, -4, 24, 24},    // 0x1A
      {-12, -12, 24, 16},  // 0x1B
      {5, 3, 5, 5},        // 0x1C
      {-32, -16, 80, 48},  // 0x1D
      {-2, -8, 4, 8},      // 0x1E
      {4, 10, 8, 12},      // 0x1F
  }};
  return kTable;
}

inline std::vector<std::string> ScanDirectoryForZsmFiles(
    const std::filesystem::path& root, size_t max_results = 500,
    int max_depth = 4) {
  std::vector<std::string> results;
  std::error_code ec;
  if (root.empty() || !std::filesystem::exists(root, ec) ||
      !std::filesystem::is_directory(root, ec)) {
    return results;
  }

  auto it = std::filesystem::recursive_directory_iterator(
      root, std::filesystem::directory_options::skip_permission_denied, ec);
  auto end = std::filesystem::recursive_directory_iterator();
  while (it != end && !ec) {
    if (it.depth() > max_depth) {
      it.disable_recursion_pending();
      it.increment(ec);
      continue;
    }
    if (it->is_regular_file(ec)) {
      std::string ext = it->path().extension().string();
      std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
      });
      if (ext == ".zsm") {
        results.push_back(it->path().lexically_normal().string());
        if (results.size() >= max_results) {
          break;
        }
      }
    }
    it.increment(ec);
  }
  std::sort(results.begin(), results.end());
  return results;
}

inline std::string SanitizeAsmLabel(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  bool prev_underscore = false;
  for (unsigned char ch : raw) {
    if (std::isalnum(ch)) {
      out.push_back(static_cast<char>(ch));
      prev_underscore = false;
    } else if (!out.empty() && !prev_underscore) {
      out.push_back('_');
      prev_underscore = true;
    }
  }
  while (!out.empty() && out.back() == '_') {
    out.pop_back();
  }
  if (out.empty()) {
    return "CustomSprite";
  }
  return out;
}

inline zsprite::Frame CopyVanillaLayout(const zelda3::SpriteOamLayout& layout) {
  zsprite::Frame frame;
  // Registry entries have paint order; ZSM renders index zero last.
  for (auto it = layout.tiles.rbegin(); it != layout.tiles.rend(); ++it) {
    const auto& tile = *it;
    frame.Tiles.emplace_back(tile.x_offset + kOriginX, tile.y_offset + kOriginY,
                             tile.flip_x, tile.flip_y, tile.tile_id,
                             tile.palette, tile.size_16x16, 3);
  }
  return frame;
}

inline bool AppendFrame(zsprite::ZSprite& sprite, int copy_from = -1) {
  auto& frames = sprite.editor.Frames;
  if (frames.size() >= kMaxFrames || copy_from < -1 ||
      copy_from >= static_cast<int>(frames.size()))
    return false;
  // Copy before vector growth to avoid a reference into reallocated storage.
  auto frame = copy_from < 0 ? zsprite::Frame{} : frames[copy_from];
  frames.push_back(std::move(frame));
  return true;
}

inline bool DeleteFrame(zsprite::ZSprite& sprite, int index) {
  auto& frames = sprite.editor.Frames;
  if (frames.size() <= 1 || index < 0 ||
      index >= static_cast<int>(frames.size()))
    return false;
  frames.erase(frames.begin() + index);
  const int last = std::min(255, static_cast<int>(frames.size()) - 1);
  for (auto& animation : sprite.animations) {
    auto remap = [=](int endpoint) {
      return std::clamp(endpoint - (endpoint > index ? 1 : 0), 0, last);
    };
    animation.frame_start = remap(animation.frame_start);
    animation.frame_end =
        std::max<int>(animation.frame_start, remap(animation.frame_end));
  }
  return true;
}

// The inherited draw loop uses byte indices. Export only table data; dispatch,
// bank placement, OAM allocation and behavior remain owned by the ASM family.
inline absl::StatusOr<std::string> ExportDrawTables(
    const zsprite::ZSprite& sprite) {
  if (sprite.editor.Frames.empty() || sprite.editor.Frames.size() > kMaxFrames)
    return absl::InvalidArgumentError("Draw export needs 1 to 256 frames");
  std::ostringstream starts, counts, xs, ys, chars, properties, sizes;
  size_t total = 0;
  for (size_t i = 0; i < sprite.editor.Frames.size(); ++i) {
    const auto& frame = sprite.editor.Frames[i];
    if (frame.Tiles.empty() || total + frame.Tiles.size() > 128)
      return absl::InvalidArgumentError(
          "Draw export needs nonempty frames and at most 128 total tiles (word "
          "offset indexing)");
    if (i) {
      starts << ", ";
      counts << ", ";
    }
    starts << total;
    counts << frame.Tiles.size() - 1;
    for (const auto& tile : frame.Tiles) {
      if (tile.id > 511 || tile.palette > 7 || tile.priority > 3 || tile.z != 0)
        return absl::InvalidArgumentError(
            "Draw export requires tile 0..511, palette 0..7, priority 0..3 and "
            "Z=0");
      if (total++) {
        xs << ", ";
        ys << ", ";
        chars << ", ";
        properties << ", ";
        sizes << ", ";
      }
      xs << OffsetX(tile);
      ys << OffsetY(tile);
      chars << (tile.id & 255);
      properties << ((tile.mirror_y ? 128 : 0) | (tile.mirror_x ? 64 : 0) |
                     (tile.priority << 4) | (tile.palette << 1) |
                     (tile.id >> 8));
      sizes << (tile.size ? 2 : 0);
    }
  }
  return std::string(
             "; Yaze draw-table candidate. Review driver, bank and OAM "
             "allocation.\n") +
         ".start_index\n  db " + starts.str() + "\n.nbr_of_tiles\n  db " +
         counts.str() + "\n.x_offsets\n  dw " + xs.str() +
         "\n.y_offsets\n  dw " + ys.str() + "\n.chr\n  db " + chars.str() +
         "\n.properties\n  db " + properties.str() + "\n.sizes\n  db " +
         sizes.str() + "\n";
}

// Full Zarby ZSpriteMaker ASM generator wrapping ExportDrawTables plus all
// 20 boolean defines, stats, Prep/Long/Main/Draw routines, and userRoutines.
inline absl::StatusOr<std::string> ExportZSpriteMakerAsm(
    const zsprite::ZSprite& sprite) {
  auto draw_tables = ExportDrawTables(sprite);
  if (!draw_tables.ok()) {
    return draw_tables.status();
  }

  auto parse_stat = [](const std::string& text, int fallback = 0) -> int {
    if (text.empty()) {
      return fallback;
    }
    char* end = nullptr;
    long v = std::strtol(text.c_str(), &end, 0);
    if (end == text.c_str()) {
      return fallback;
    }
    return std::clamp(static_cast<int>(v), 0, 255);
  };

  size_t max_frame_tiles = 1;
  for (const auto& f : sprite.editor.Frames) {
    max_frame_tiles = std::max(max_frame_tiles, f.Tiles.size());
  }

  const std::string label = SanitizeAsmLabel(sprite.sprName);
  const std::string sprid = sprite.property_sprid.Text.empty()
                                ? ("Sprite_" + label)
                                : sprite.property_sprid.Text;
  const int nbr_tiles = sprite.property_oamnbr.Text.empty()
                            ? static_cast<int>(max_frame_tiles)
                            : parse_stat(sprite.property_oamnbr.Text);
  const int health = parse_stat(sprite.property_health.Text);
  const int damage = parse_stat(sprite.property_damage.Text);
  const int palette = parse_stat(sprite.property_palette.Text);
  const int hitbox = parse_stat(sprite.property_hitbox.Text);
  const int prize = parse_stat(sprite.property_prize.Text);

  auto flag = [](const zsprite::SpriteProperty& prop) -> const char* {
    return prop.IsChecked ? "01" : "00";
  };

  std::ostringstream asm_out;
  asm_out
      << "; =========================================================\n"
      << "; Generated by Yaze ZSpriteMaker ASM Exporter\n"
      << "; Sprite: " << (sprite.sprName.empty() ? label : sprite.sprName)
      << "\n\n"
      << "!SPRID              = " << sprid << "\n"
      << absl::StrFormat("!NbrTiles           = %02X\n", nbr_tiles)
      << "!Harmless           = " << flag(sprite.property_harmless) << "\n"
      << "!HVelocity          = " << flag(sprite.property_fast) << "\n"
      << absl::StrFormat("!Health             = $%02X\n", health)
      << absl::StrFormat("!Damage             = $%02X\n", damage)
      << "!DeathAnimation     = " << flag(sprite.property_customdeath) << "\n"
      << "!ImperviousAll      = " << flag(sprite.property_impervious) << "\n"
      << "!SmallShadow        = " << flag(sprite.property_smallshadow) << "\n"
      << "!Shadow             = " << flag(sprite.property_shadow) << "\n"
      << absl::StrFormat("!Palette            = $%02X\n", palette)
      << absl::StrFormat("!Hitbox             = $%02X\n", hitbox)
      << "!Persist            = " << flag(sprite.property_persist) << "\n"
      << "!Statis             = " << flag(sprite.property_statis) << "\n"
      << "!CollisionLayer     = " << flag(sprite.property_collisionlayer)
      << "\n"
      << "!CanFall            = " << flag(sprite.property_canfall) << "\n"
      << "!DeflectArrow       = " << flag(sprite.property_deflectarrows) << "\n"
      << "!WaterSprite        = " << flag(sprite.property_watersprite) << "\n"
      << "!Blockable          = " << flag(sprite.property_blockable) << "\n"
      << absl::StrFormat("!Prize              = $%02X\n", prize)
      << "!Sound              = " << flag(sprite.property_damagesound) << "\n"
      << "!Interaction        = " << flag(sprite.property_interaction) << "\n"
      << "!Statue             = " << flag(sprite.property_statue) << "\n"
      << "!DeflectProjectiles = " << flag(sprite.property_deflectprojectiles)
      << "\n"
      << "!ImperviousArrow    = " << flag(sprite.property_imperviousarrow)
      << "\n"
      << "!ImpervSwordHammer  = " << flag(sprite.property_imperviousmelee)
      << "\n"
      << "!Boss               = " << flag(sprite.property_isboss) << "\n\n"
      << "%Set_Sprite_Properties(Sprite_" << label << "_Prep, Sprite_" << label
      << "_Long)\n\n"
      << "Sprite_" << label << "_Long:\n"
      << "{\n"
      << "  PHB : PHK : PLB\n"
      << "  JSR Sprite_" << label << "_Draw\n"
      << "  JSL Sprite_CheckActive : BCC .SpriteIsNotActive\n"
      << "    JSR Sprite_" << label << "_Main\n"
      << "  .SpriteIsNotActive\n"
      << "  PLB\n"
      << "  RTL\n"
      << "}\n\n"
      << "Sprite_" << label << "_Prep:\n"
      << "{\n"
      << "  PHB : PHK : PLB\n"
      << "  PLB\n"
      << "  RTL\n"
      << "}\n\n"
      << "Sprite_" << label << "_Main:\n"
      << "{\n";

  if (!sprite.animations.empty()) {
    asm_out << "  ; Animations (" << sprite.animations.size() << "):\n";
    for (const auto& anim : sprite.animations) {
      asm_out << "  ;   " << anim.frame_name << ": frames "
              << static_cast<int>(anim.frame_start) << ".."
              << static_cast<int>(anim.frame_end) << " (speed "
              << static_cast<int>(anim.frame_speed) << ")\n";
    }
  }
  asm_out << "  LDA.w SprAction, X\n"
          << "  JSL JumpTableLocal\n"
          << "  RTS\n"
          << "}\n\n"
          << "Sprite_" << label << "_Draw:\n"
          << "{\n"
          << "  JSL Sprite_PrepOamCoord : BCC .on_screen\n"
          << "    SEC\n"
          << "    RTS\n"
          << "  .on_screen\n"
          << "  LDA.b #!NbrTiles\n"
          << "  JSL Sprite_OAM_AllocateDeferToPlayer\n"
          << "  LDA.w SprFrame, X : TAY\n"
          << "  LDA .start_index, Y : STA $06\n"
          << "  LDA.w SprFlash, X : ASL A : AND.b #$0E : STA $08\n"
          << "  PHX\n"
          << "  LDX .nbr_of_tiles, Y\n"
          << "  LDY.b #$00\n"
          << "  .nextTile\n"
          << "  PHX\n"
          << "  TXA : CLC : ADC $06\n"
          << "  PHA : ASL A : TAX\n"
          << "  REP #$20\n"
          << "  LDA $00 : CLC : ADC .x_offsets, X : STA ($90), Y\n"
          << "  AND.w #$0100 : STA $0E\n"
          << "  INY\n"
          << "  LDA $02 : CLC : ADC .y_offsets, X : STA ($90), Y\n"
          << "  CLC : ADC #$0010 : CMP.w #$0100\n"
          << "  SEP #$20\n"
          << "  BCC .on_screen_y\n"
          << "    LDA.b #$F0 : STA ($90), Y\n"
          << "    STA $0E\n"
          << "  .on_screen_y\n"
          << "  PLX : INY\n"
          << "  LDA .chr, X : STA ($90), Y\n"
          << "  INY\n"
          << "  LDA .properties, X : EOR $08 : STA ($90), Y\n"
          << "  PHY : TYA : LSR #2 : TAY\n"
          << "  LDA .sizes, X : ORA $0F : STA ($92), Y\n"
          << "  PLY : INY\n"
          << "  PLX : DEX : BPL .nextTile\n"
          << "  PLX\n"
          << "  CLC\n"
          << "  RTS\n\n"
          << *draw_tables << "}\n";

  if (!sprite.userRoutines.empty()) {
    asm_out << "\n; =========================================================\n"
            << "; User Routines\n";
    for (const auto& routine : sprite.userRoutines) {
      asm_out << "\n; Routine: " << routine.name << "\n";
      if (!routine.code.empty()) {
        asm_out << routine.code;
        if (routine.code.back() != '\n') {
          asm_out << "\n";
        }
      }
    }
  }

  return asm_out.str();
}

// Keep elapsed remainder and advance multiple frames when rendering is slow.
// Invalid imported ranges are bounded for playback without rewriting the file.
inline bool Advance(const zsprite::AnimationGroup& animation,
                    size_t frame_count, float delta, int& frame,
                    float& remainder) {
  if (!frame_count || !std::isfinite(delta) || delta < 0)
    return false;
  const int last = std::min<size_t>(255, frame_count - 1);
  const int start = std::min<int>(animation.frame_start, last);
  const int end = std::clamp<int>(animation.frame_end, start, last);
  const int before = frame;
  frame = std::clamp(frame, start, end);
  const double duration = std::max<int>(1, animation.frame_speed) / 60.0;
  const double elapsed =
      delta +
      (std::isfinite(remainder) && remainder > 0 ? double(remainder) : 0.0);
  const double steps = std::floor(elapsed / duration);
  const int length = end - start + 1;
  frame = start +
          (frame - start + static_cast<int>(std::fmod(steps, length))) % length;
  remainder = static_cast<float>(std::fmod(elapsed, duration));
  return frame != before;
}
}  // namespace yaze::editor::sprite_authoring
#endif
