#ifndef YAZE_APP_EDITOR_OVERWORLD_SEA_ZORA_SOURCE_INSPECTOR_H_
#define YAZE_APP_EDITOR_OVERWORLD_SEA_ZORA_SOURCE_INSPECTOR_H_

// Read-only model answering "where do the pixels of this clicked Tile16 really
// come from?" for the Sea Zora screens ($90/$98 with controls $91/$99 and
// $A0/$A1). Header-only so it needs no build-graph change; it never builds
// maps, never writes ROM/art, and carries no ImGui state.
//
// Mirrors OverworldMap::BuildTiles16Gfx():
//   * a Tile16 with a display-override word draws that word (tile8, palette,
//     flips) from current_gfx_, which includes the resident 4bpp overlay; the
//     Tile16 operand tile8 is NOT used for pixels;
//   * a Tile16 without one, on a map that has display words, draws its operand
//     from the ordinary slot layout (no resident overlay);
//   * otherwise the operand is drawn from current_gfx_.

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/project_graphics_source.h"
#include "app/editor/overworld/sea_zora_preview_config.h"
#include "app/gfx/types/snes_tile.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor::sea_zora {

inline constexpr std::array<int, 6> kScreens = {0x90, 0x91, 0x98,
                                                0x99, 0xA0, 0xA1};

inline bool IsSeaZoraScreen(int screen) {
  return std::find(kScreens.begin(), kScreens.end(), screen) != kScreens.end();
}

enum class DrawBasis {
  kOperand,          // Tile16 operand tile8 read from current_gfx_
  kDisplayOverride,  // display word read from current_gfx_ (resident overlay)
  kBaseLayout,       // operand read from the plain 3bpp slot layout
};

enum class SourceClass {
  kNative3bpp,    // static 3bpp graphics sheet
  kAnimated,      // animated sheet copied into the top of slot 7
  kResident4bpp,  // project 4bpp graphics-preview overlay character
  kNone,          // no source / out of range
};

inline const char* DrawBasisName(DrawBasis basis) {
  switch (basis) {
    case DrawBasis::kOperand:
      return "operand";
    case DrawBasis::kDisplayOverride:
      return "display override";
    case DrawBasis::kBaseLayout:
      return "base layout (no resident overlay)";
  }
  return "?";
}

inline const char* SourceClassName(SourceClass cls) {
  switch (cls) {
    case SourceClass::kNative3bpp:
      return "native 3bpp sheet";
    case SourceClass::kAnimated:
      return "animated sheet";
    case SourceClass::kResident4bpp:
      return "resident 4bpp";
    case SourceClass::kNone:
      return "none";
  }
  return "?";
}

struct ResidentOrigin {
  bool resolved = false;
  std::string resource_id;
  std::string source_path;
  bool from_preview_config = false;  // resolved without the panel loaded
  size_t resource_tile = 0;
  std::string profile_id;
  std::vector<int> consumer_parent_maps;  // every map sharing the resource
  bool dirty = false;
  std::string unresolved_reason;
};

enum class JumpKind { kNone, kGraphicsSheet, kProjectResource };

enum class AnimationKind {
  kStatic,         // single image
  kNativeSheet,    // engine-driven animated sheet in slot 7 (top)
  kProjectFrames,  // project preview animation; frame 0 is the overlay
  kUnknown,        // preview config unavailable: cannot say
};

struct EffectiveAnimation {
  AnimationKind kind = AnimationKind::kStatic;
  int frame_count = 1;
  bool frames_differ = false;  // false: every project frame has equal pixels
  std::string note;
  std::vector<std::string> frame_bytes;
};

struct QuadrantSource {
  // The number alone cannot distinguish palette, flip or priority edits.
  uint16_t DrawnWord() const {
    return static_cast<uint16_t>(drawn_tile8 | (drawn_palette << 10) |
                                 (priority ? 0x2000 : 0) |
                                 (flip_x ? 0x4000 : 0) | (flip_y ? 0x8000 : 0));
  }
  bool ReplacesOperand() const {
    return basis == DrawBasis::kDisplayOverride && operand_word != DrawnWord();
  }
  uint16_t operand_word = 0;
  int operand_tile8 = 0;
  int drawn_tile8 = 0;
  int drawn_palette = 0;
  bool flip_x = false;
  bool flip_y = false;
  bool priority = false;
  DrawBasis basis = DrawBasis::kOperand;
  SourceClass cls = SourceClass::kNone;
  int slot = 0;                 // drawn_tile8 / 64
  int slot_character = 0;       // drawn_tile8 % 64
  int sheet = -1;               // graphics sheet id (native / animated)
  bool sheet_override = false;  // unsaved sheet edit shadows ROM bytes
  bool high_palette_half = false;
  ResidentOrigin resident;
  EffectiveAnimation animation;
  JumpKind jump = JumpKind::kNone;
  std::string jump_reason;  // why the jump is unavailable (empty if it works)
  int sharing_tile16_count = 0;  // other Tile16s drawing the same tile8
};

struct ScreenResolution {
  int screen = 0;
  bool built = false;
  int resolving_map = 0;
  int transfer_parent = -1;
  int area_graphics = 0;
  int area_palette = 0;
  int main_palette = 0;
  std::string reason;  // set when !built
  std::array<QuadrantSource, 4> quadrants;
  // Identity of the drawn pixels' origin, used for the sharing comparison.
  std::array<std::string, 4> signature;
};

struct SlotBank {
  bool available = false;
  int slot = 0;
  int main_group_id = 0;
  int main_sheet = 0;
  int effective_sheet = 0;
  zelda3::OverworldMainSlotSource source =
      zelda3::OverworldMainSlotSource::kIndependentRomGroup;
  bool bottom_half_only = false;
};

struct PreviewPixel {
  uint8_t index = 0;  // 0-255 palette index (sub-palette * 16 + color)
  uint8_t r = 0, g = 0, b = 0;
};

struct SourceState {
  int parent = -1;
  std::string profile;
  std::vector<std::pair<std::string, bool>> resources;
  bool operator==(const SourceState&) const = default;
};

inline SourceState CurrentSourceState(const ProjectGraphicsSource* source) {
  SourceState state;
  if (source && source->loaded()) {
    state.parent = source->parent_map();
    state.profile = source->profile_id();
    for (const auto& resource : source->resources())
      state.resources.emplace_back(resource.id, resource.dirty());
  }
  return state;
}

// Only the read-only inspector shares parsed metadata across selections.
// Placement and Save checks must continue using their own fresh inputs.
struct InspectorConfigs {
  std::map<int, PreviewConfigInfo> entries;
  std::map<std::filesystem::path, std::filesystem::file_time_type> times;
  bool reusable = true;

  void Remember(const std::filesystem::path& file) {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(file, ec);
    if (ec)
      reusable = false;
    else
      times.emplace(file, time);
  }

  bool Matches(const std::string& config) const {
    if (!reusable || config.empty() || !times.contains(config))
      return false;
    for (const auto& [file, time] : times) {
      std::error_code ec;
      if (std::filesystem::last_write_time(file, ec) != time || ec)
        return false;
    }
    return true;
  }
};

struct Inspection {
  InspectorConfigs configs;
  SourceState source_state;
  bool ok = false;
  std::string error;
  int screen = 0;
  int tile16 = 0;
  bool page_override = false;  // page-specific Tile16 definition in use
  ScreenResolution clicked;
  std::array<SlotBank, 4> banks;
  std::array<PreviewPixel, 16 * 16> preview{};
  bool preview_valid = false;
  std::array<std::vector<PreviewPixel>, 4> quadrant_preview;  // 8x8 crops
  std::array<std::array<PreviewPixel, 16>, 4> subpalette{};   // per quadrant
  // The six Sea Zora screens resolved for the same Tile16 id.
  std::vector<ScreenResolution> siblings;
  std::vector<bool> sibling_same;  // parallel to siblings
};

namespace internal {

inline const zelda3::OverworldMap* ResolvingMap(
    const zelda3::Overworld& overworld, int screen) {
  // SyncAreaProperties already inherits area settings on the physical page.
  // Keep that page's display words and blockset even with inherited graphics.
  // In particular, $A1 shares transfers with $A0 but has its own Tile16s.
  // ResolveMapTile rejects an unbuilt page instead of borrowing stale pixels.
  return overworld.overworld_map(screen);
}

inline std::optional<gfx::Tile16> DefinitionFor(
    const zelda3::Overworld& overworld, int screen, int tile16) {
  if (auto page = overworld.FindPageTile16Definition(
          screen, static_cast<uint16_t>(tile16))) {
    return page;
  }
  const auto& base = overworld.tiles16_for_map_base(screen);
  if (tile16 < 0 || tile16 >= static_cast<int>(base.size()))
    return std::nullopt;
  return base[tile16];
}

inline ResidentOrigin ResolveResidentFromConfig(const PreviewConfigInfo& cfg,
                                                int character) {
  ResidentOrigin out;
  for (const auto& t : cfg.transfers) {
    const int count = static_cast<int>(t.byte_count / 32);
    if (character < t.first_character || character >= t.first_character + count)
      continue;
    out.resolved = true;
    out.from_preview_config = true;
    out.resource_id = t.path;
    out.source_path = t.path;
    out.resource_tile = t.source_offset / 32 +
                        static_cast<size_t>(character - t.first_character);
    out.profile_id = "(preview config)";
    return out;
  }
  out.unresolved_reason = absl::StrFormat(
      "Preview config has no transfer covering resident character $%03X.",
      character);
  return out;
}

inline ResidentOrigin ResolveResident(
    const ProjectGraphicsSource* source, int parent_map, int character,
    const PreviewConfigInfo* config = nullptr) {
  ResidentOrigin out;
  // Closing the graphics popup retains its document across map changes.
  // A clean document for another parent must not hide this map's transfer.
  if (config && config->loaded && config->parent_map == parent_map &&
      (!source || !source->loaded() ||
       (source->parent_map() != parent_map && !source->any_dirty()))) {
    return ResolveResidentFromConfig(*config, character);
  }
  if (source == nullptr || !source->loaded()) {
    out.unresolved_reason =
        "Project graphics source is not loaded; open it to see the pack "
        "resource behind this resident tile.";
    return out;
  }
  if (source->parent_map() != parent_map) {
    out.unresolved_reason = absl::StrFormat(
        "Project graphics source is loaded for map $%02X, not $%02X.",
        source->parent_map(), parent_map);
    return out;
  }
  for (const auto& resource : source->resources()) {
    for (const auto& slice : resource.slices) {
      if (std::find(slice.parent_maps.begin(), slice.parent_maps.end(),
                    parent_map) == slice.parent_maps.end())
        continue;
      const int first = slice.first_character();
      const int count = static_cast<int>(slice.byte_count / 32);
      if (character < first || character >= first + count)
        continue;
      out.resolved = true;
      out.resource_id = resource.id;
      out.source_path = resource.source_path;
      out.resource_tile =
          slice.first_resource_tile() + static_cast<size_t>(character - first);
      out.profile_id = slice.profile_id;
      out.consumer_parent_maps = resource.parent_maps;
      out.dirty = resource.dirty();
      return out;
    }
  }
  out.unresolved_reason = absl::StrFormat(
      "No loaded resource slice covers resident character $%03X.", character);
  return out;
}

inline std::string Signature(const QuadrantSource& q) {
  auto signature = absl::StrFormat(
      "%s|w%04X|%s|s%d|r%d|ov%d|an%d/%d/%d", SourceClassName(q.cls),
      q.DrawnWord(), q.resident.resolved ? q.resident.resource_id.c_str() : "-",
      q.sheet, static_cast<int>(q.resident.resource_tile),
      q.sheet_override ? 1 : 0, static_cast<int>(q.animation.kind),
      q.animation.frame_count, q.animation.frames_differ ? 1 : 0);
  for (const auto& frame : q.animation.frame_bytes)
    signature += "|" + frame;
  return signature;
}

}  // namespace internal

inline auto CharacterSource(const zelda3::OverworldMap& map, DrawBasis basis,
                            int character) {
  return basis == DrawBasis::kBaseLayout
             ? map.BaseGraphicsSourceForCharacter(character)
             : map.GraphicsSourceForCharacter(character);
}

inline bool SourceMatches(const QuadrantSource& old,
                          const zelda3::OverworldMap& map) {
  using Kind = zelda3::OverworldMap::GraphicsCharacterSource::Kind;
  const auto src = CharacterSource(map, old.basis, old.drawn_tile8);
  if (src.sheet_override != old.sheet_override ||
      src.high_palette_half != old.high_palette_half || src.sheet != old.sheet)
    return false;
  switch (src.kind) {
    case Kind::kNone:
      return old.cls == SourceClass::kNone;
    case Kind::kSheet:
      return old.cls == SourceClass::kNative3bpp;
    case Kind::kAnimatedSheet:
      return old.cls == SourceClass::kAnimated;
    case Kind::kGraphicsPreview:
      return old.cls == SourceClass::kResident4bpp;
  }
  return false;
}

// Resolve one built map's view of a Tile16 definition. Pure function of the
// map's own state (display words, slots, overlay); never builds anything.
inline ScreenResolution ResolveMapTile(
    const zelda3::OverworldMap& map, const gfx::Tile16& def, int tile16,
    const ProjectGraphicsSource* source, bool require_built = true,
    const PreviewConfigInfo* config = nullptr) {
  using Kind = zelda3::OverworldMap::GraphicsCharacterSource::Kind;
  ScreenResolution out;
  out.screen = map.index();
  out.resolving_map = map.index();
  // A map with pending edits (built_ cleared) would show stale pixels, so the
  // editor path insists on is_built(). Unit tests that only run
  // LoadAreaGraphics()/BuildTileset() pass require_built = false.
  if ((require_built && !map.is_built()) || map.game_data() == nullptr) {
    out.reason = "Screen is not built; no pixels resolved (nothing guessed).";
    return out;
  }
  out.built = true;
  out.area_graphics = map.area_graphics();
  out.area_palette = map.area_palette();
  out.main_palette = map.main_palette();

  const auto& display = map.graphics_display_override();
  const auto override_it =
      display.display_words.find(static_cast<uint16_t>(tile16));
  const bool has_override = override_it != display.display_words.end();
  const bool base_layout = !has_override && !display.display_words.empty();
  const int parent_map = map.parent();
  out.transfer_parent = parent_map;

  for (int q = 0; q < 4; ++q) {
    QuadrantSource& qs = out.quadrants[q];
    const gfx::TileInfo operand = def.tiles_info[q];
    qs.operand_word = gfx::TileInfoToWord(operand);
    qs.operand_tile8 = operand.id_;
    const gfx::TileInfo drawn =
        has_override ? gfx::WordToTileInfo(override_it->second[q]) : operand;
    qs.basis = has_override ? DrawBasis::kDisplayOverride
                            : (base_layout ? DrawBasis::kBaseLayout
                                           : DrawBasis::kOperand);
    qs.drawn_tile8 = drawn.id_;
    qs.drawn_palette = drawn.palette_;
    qs.flip_x = drawn.horizontal_mirror_;
    qs.flip_y = drawn.vertical_mirror_;
    qs.priority = drawn.over_;
    qs.slot = drawn.id_ / 64;
    qs.slot_character = drawn.id_ % 64;

    const auto src = CharacterSource(map, qs.basis, drawn.id_);
    qs.sheet_override = src.sheet_override;
    qs.high_palette_half = src.high_palette_half;
    switch (src.kind) {
      case Kind::kSheet:
        qs.cls = SourceClass::kNative3bpp;
        qs.sheet = src.sheet;
        qs.jump = JumpKind::kGraphicsSheet;
        break;
      case Kind::kAnimatedSheet:
        qs.cls = SourceClass::kAnimated;
        qs.sheet = src.sheet;
        qs.jump = JumpKind::kGraphicsSheet;
        break;
      case Kind::kGraphicsPreview:
        qs.cls = SourceClass::kResident4bpp;
        qs.resident =
            internal::ResolveResident(source, parent_map, drawn.id_, config);
        if (qs.resident.from_preview_config) {
          // A transfer path identifies bytes for display. Only a loaded
          // project document supplies a selectable Resource::id.
          qs.jump_reason =
              "Read-only preview. No editable resource is bound to this map.";
        } else if (qs.resident.resolved) {
          qs.jump = JumpKind::kProjectResource;
        } else {
          qs.jump_reason = qs.resident.unresolved_reason;
        }
        break;
      case Kind::kNone:
        qs.cls = SourceClass::kNone;
        qs.jump_reason =
            drawn.id_ >= 0x400
                ? "Tile8 is outside the 0-$3FF character range."
                : "No graphics source feeds this character (empty slot).";
        break;
    }
    // Only the overlay uses project frames. Base-layout sheet characters
    // can share their numbers without consuming the overlay.
    qs.animation = EffectiveAnimation{};
    const bool bound =
        config && config->loaded && config->parent_map == parent_map;
    if (!bound) {
      if (qs.cls == SourceClass::kResident4bpp) {
        qs.animation.kind = AnimationKind::kUnknown;
        qs.animation.note =
            "Preview config unavailable; project animation cannot be ruled "
            "out for a resident tile.";
      }
    }
    if (qs.cls == SourceClass::kResident4bpp && bound) {
      const auto it =
          config->animation.characters.find(static_cast<uint16_t>(drawn.id_));
      if (it != config->animation.characters.end()) {
        const auto& anim = config->animation;
        const auto slot = anim.slot_index.find(it->first);
        const auto frames = anim.frame_bytes.find(it->first);
        if (slot == anim.slot_index.end() || frames == anim.frame_bytes.end() ||
            anim.metadata_path.empty() || anim.frame_count <= 0 ||
            frames->second.size() != static_cast<size_t>(anim.frame_count)) {
          qs.animation.kind = AnimationKind::kUnknown;
          qs.jump = JumpKind::kNone;
          qs.jump_reason = "Incomplete project animation metadata.";
          out.signature[q] = internal::Signature(qs);
          continue;
        }
        qs.resident = ResidentOrigin{};
        qs.resident.resolved = true;
        qs.resident.from_preview_config = true;
        qs.resident.source_path = anim.metadata_path;
        qs.resident.resource_id = anim.metadata_path + "#animation";
        qs.resident.resource_tile = slot->second;
        qs.resident.profile_id = "(project animation)";
        qs.jump = JumpKind::kNone;
        qs.jump_reason = "Animation frames are read-only metadata.";
        qs.animation.frame_bytes = frames->second;
        qs.animation.kind = AnimationKind::kProjectFrames;
        qs.animation.frame_count = config->animation.frame_count;
        qs.animation.frames_differ = it->second;
        qs.animation.note =
            it->second
                ? "Project animation: frames differ for this character."
                : "Listed as a project animation slot but every frame is "
                  "identical for this character.";
      }
    }
    if (qs.animation.kind == AnimationKind::kStatic &&
        qs.cls == SourceClass::kAnimated) {
      qs.animation.kind = AnimationKind::kNativeSheet;
      qs.animation.note = "Engine-driven animated sheet (slot 7 top).";
    }
    out.signature[q] = internal::Signature(qs);
  }
  return out;
}

// Resolve one screen's view of `tile16`. Never builds a map.
inline ScreenResolution ResolveScreen(
    const zelda3::Overworld& overworld, int screen, int tile16,
    const ProjectGraphicsSource* source,
    const PreviewConfigInfo* config = nullptr) {
  const auto* map = internal::ResolvingMap(overworld, screen);
  if (map == nullptr) {
    ScreenResolution out;
    out.screen = screen;
    out.reason = "Screen is outside the loaded overworld.";
    return out;
  }
  const auto def = internal::DefinitionFor(overworld, screen, tile16);
  if (!def) {
    ScreenResolution out;
    out.screen = screen;
    out.resolving_map = map->index();
    out.reason = "Tile16 id is outside the definition table.";
    return out;
  }
  ScreenResolution out =
      ResolveMapTile(*map, *def, tile16, source, true, config);
  out.screen = screen;
  return out;
}

// Count definitions once, even when a character repeats in multiple corners.
// Base-layout tiles bypass the overlay, so matching numbers can refer to
// different sources on the same map.
inline int CountSharing(const zelda3::OverworldMap& map,
                        const std::vector<gfx::Tile16>& tiles, int tile16,
                        const QuadrantSource& source) {
  using Kind = zelda3::OverworldMap::GraphicsCharacterSource::Kind;
  const auto& words = map.graphics_display_override().display_words;
  const bool split = !words.empty() &&
                     map.GraphicsSourceForCharacter(source.drawn_tile8).kind ==
                         Kind::kGraphicsPreview;
  int count = 0;
  for (int t = 0; t < static_cast<int>(tiles.size()); ++t) {
    if (t == tile16)
      continue;
    const auto it = words.find(static_cast<uint16_t>(t));
    const bool overridden = it != words.end();
    if (split && overridden != (source.cls == SourceClass::kResident4bpp))
      continue;
    for (int k = 0; k < 4; ++k) {
      const int id = overridden ? gfx::WordToTileInfo(it->second[k]).id_
                                : tiles[t].tiles_info[k].id_;
      if (id == source.drawn_tile8) {
        ++count;
        break;
      }
    }
  }
  return count;
}

// Keep the pinned preview tied to the current blockset. This small read avoids
// rescanning every Tile16 and reopening source files for each animation frame.
inline void RefreshPixels(Inspection& out, const std::vector<uint8_t>& blockset,
                          const gfx::SnesPalette& palette) {
  const int tile16 = out.tile16;
  out.preview_valid = false;
  for (auto& crop : out.quadrant_preview)
    crop.clear();
  out.preview.fill({});
  out.subpalette = {};
  if (!out.ok || tile16 < 0 || tile16 > 0xffff)
    return;
  const size_t base = static_cast<size_t>(tile16 / 8) * 0x800 +
                      static_cast<size_t>(tile16 % 8) * 0x10;
  if (base + 15 * 0x80 + 16 <= blockset.size()) {
    out.preview_valid = true;
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        PreviewPixel px;
        px.index = blockset[base + y * 0x80 + x];
        if (px.index < palette.size()) {
          const auto rgb = palette[px.index].rgb();
          px.r = static_cast<uint8_t>(std::clamp(rgb.x, 0.0f, 255.0f));
          px.g = static_cast<uint8_t>(std::clamp(rgb.y, 0.0f, 255.0f));
          px.b = static_cast<uint8_t>(std::clamp(rgb.z, 0.0f, 255.0f));
        }
        out.preview[y * 16 + x] = px;
      }
    }
    for (int q = 0; q < 4; ++q) {
      auto& crop = out.quadrant_preview[q];
      crop.resize(64);
      const int ox = (q & 1) * 8, oy = (q >> 1) * 8;
      for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
          crop[y * 8 + x] = out.preview[(oy + y) * 16 + ox + x];
      const int pal = out.clicked.quadrants[q].drawn_palette;
      for (int c = 0; c < 16; ++c) {
        PreviewPixel sw;
        sw.index = static_cast<uint8_t>(pal * 16 + c);
        if (sw.index < palette.size()) {
          const auto rgb = palette[sw.index].rgb();
          sw.r = static_cast<uint8_t>(std::clamp(rgb.x, 0.0f, 255.0f));
          sw.g = static_cast<uint8_t>(std::clamp(rgb.y, 0.0f, 255.0f));
          sw.b = static_cast<uint8_t>(std::clamp(rgb.z, 0.0f, 255.0f));
        }
        out.subpalette[q][c] = sw;
      }
    }
  }
}

inline bool BuildStateChanged(const zelda3::Overworld& overworld,
                              const Inspection& in,
                              const ProjectGraphicsSource* source = nullptr) {
  if (!overworld.is_loaded())
    return in.ok;
  if (in.source_state != CurrentSourceState(source))
    return true;
  if (!in.ok) {
    const auto* map = internal::ResolvingMap(overworld, in.screen);
    return map && map->is_built() && map->game_data() &&
           internal::DefinitionFor(overworld, in.screen, in.tile16).has_value();
  }
  if (overworld.HasPageTile16Override(in.screen, in.tile16) != in.page_override)
    return true;
  for (const auto& prev : in.siblings) {
    const auto* map = internal::ResolvingMap(overworld, prev.screen);
    auto def = internal::DefinitionFor(overworld, prev.screen, in.tile16);
    const bool ready = map && map->is_built() && map->game_data() && def;
    if (ready != prev.built)
      return true;
    if (!ready)
      continue;
    if (map->index() != prev.resolving_map ||
        map->parent() != prev.transfer_parent ||
        map->area_graphics() != prev.area_graphics ||
        map->area_palette() != prev.area_palette ||
        map->main_palette() != prev.main_palette)
      return true;
    const auto& words = map->graphics_display_override().display_words;
    const auto it = words.find(in.tile16);
    const auto basis = it != words.end() ? DrawBasis::kDisplayOverride
                       : words.empty()   ? DrawBasis::kOperand
                                         : DrawBasis::kBaseLayout;
    for (int i = 0; i < 4; ++i) {
      const auto& old = prev.quadrants[i];
      const auto& op = def->tiles_info[i];
      const auto drawn =
          it != words.end() ? gfx::WordToTileInfo(it->second[i]) : op;
      if (gfx::TileInfoToWord(op) != old.operand_word || basis != old.basis ||
          drawn.id_ != old.drawn_tile8 || drawn.palette_ != old.drawn_palette ||
          drawn.horizontal_mirror_ != old.flip_x ||
          drawn.vertical_mirror_ != old.flip_y || drawn.over_ != old.priority)
        return true;
      if (!SourceMatches(old, *map))
        return true;
    }
  }
  return false;
}

inline Inspection Inspect(const zelda3::Overworld& overworld, int screen,
                          int tile16, const ProjectGraphicsSource* source,
                          const std::string& preview_config_path = "",
                          InspectorConfigs configs = {}) {
  // One config read per parent map (siblings may have different parents).
  if (!configs.Matches(preview_config_path))
    configs = {};
  if (!preview_config_path.empty() && configs.times.empty())
    configs.Remember(preview_config_path);
  auto config_for = [&](int scr) -> const PreviewConfigInfo* {
    if (preview_config_path.empty())
      return nullptr;
    const auto* m = internal::ResolvingMap(overworld, scr);
    if (m == nullptr)
      return nullptr;
    const int parent = m->parent();
    auto it = configs.entries.find(parent);
    if (it == configs.entries.end()) {
      it = configs.entries
               .emplace(parent, ReadPreviewConfig(preview_config_path, parent))
               .first;
      if (!it->second.loaded)
        configs.reusable = false;
      if (!it->second.metadata_file.empty())
        configs.Remember(it->second.metadata_file);
    }
    return &it->second;
  };
  Inspection out;
  out.source_state = CurrentSourceState(source);
  out.screen = screen;
  out.tile16 = tile16;
  if (!IsSeaZoraScreen(screen)) {
    out.error = absl::StrFormat(
        "Screen $%02X is not a Sea Zora screen ($90/$91/$98/$99/$A0/$A1).",
        screen);
    return out;
  }
  if (!overworld.is_loaded()) {
    out.error = "Overworld is not loaded.";
    return out;
  }
  out.page_override =
      overworld.HasPageTile16Override(screen, static_cast<uint16_t>(tile16));
  out.clicked =
      ResolveScreen(overworld, screen, tile16, source, config_for(screen));
  if (!out.clicked.built) {
    out.error = out.clicked.reason;
    return out;
  }
  out.ok = true;
  const auto* map = internal::ResolvingMap(overworld, screen);

  for (int q = 0; q < 4; ++q) {
    SlotBank& bank = out.banks[q];
    const auto& qs = out.clicked.quadrants[q];
    if (qs.slot >= 0 && qs.slot < 8) {
      const auto prov = map->MainSlotProvenance(qs.slot);
      bank.available = true;
      bank.slot = qs.slot;
      bank.main_group_id = prov.main_group_id;
      bank.main_sheet = prov.main_sheet;
      bank.effective_sheet = prov.effective_sheet;
      bank.source = prov.source;
      bank.bottom_half_only = prov.bottom_half_only;
    }
  }

  RefreshPixels(out, map->current_tile16_blockset(), map->current_palette());

  // Sharing: other Tile16s drawing the same tile8 on the clicked screen.
  const auto tiles = overworld.Tiles16ForMap(screen);
  for (auto& qs : out.clicked.quadrants)
    qs.sharing_tile16_count = CountSharing(*map, tiles, tile16, qs);

  // Control screens: same Tile16 id resolved on every Sea Zora screen.
  for (int s : kScreens) {
    out.siblings.push_back(
        ResolveScreen(overworld, s, tile16, source, config_for(s)));
    out.sibling_same.push_back(out.siblings.back().built &&
                               out.siblings.back().signature ==
                                   out.clicked.signature);
  }
  out.configs = std::move(configs);
  return out;
}

}  // namespace yaze::editor::sea_zora

#endif  // YAZE_APP_EDITOR_OVERWORLD_SEA_ZORA_SOURCE_INSPECTOR_H_
