#ifndef YAZE_APP_ZELDA3_SPRITE_H
#define YAZE_APP_ZELDA3_SPRITE_H

#include "app/platform/sdl_compat.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "zelda3/common.h"
#include "zelda3/sprite/overlord.h"

namespace yaze {
namespace zelda3 {

struct SpriteOamLayout;

// Sprite names defined in sprite.cc to avoid static initialization order issues
extern const std::string kSpriteDefaultNames[256];
// Expanded names (from hmagic sprname.dat, 0x11c entries). Might differ in
// wording/coverage; consumers can choose which to use.
extern const char* const kSpriteNames[];
extern const size_t kSpriteNameCount;

// Global preference for using hmagic names when available.
void SetPreferHmagicSpriteNames(bool prefer);
bool PreferHmagicSpriteNames();

// Utility to resolve a sprite name; uses hmagic list when enabled and in range,
// otherwise falls back to the 256-entry defaults.
const char* ResolveSpriteName(uint16_t id);

/**
 * @class Sprite
 * @brief A class for managing sprites in the overworld and underworld.
 */
class Sprite : public GameEntity {
 public:
  Sprite() = default;
  Sprite(const std::vector<uint8_t>& src, uint8_t overworld_map_id, uint8_t id,
         uint8_t x, uint8_t y, int map_x, int map_y)
      : map_id_(static_cast<int>(overworld_map_id)),
        id_(id),
        nx_(x),
        ny_(y),
        map_x_(map_x),
        map_y_(map_y),
        current_gfx_(src) {
    entity_type_ = zelda3::GameEntity::EntityType::kSprite;
    entity_id_ = id;
    x_ = map_x_;
    y_ = map_y_;
    overworld_ = true;
    name_ = ResolveSpriteName(id);
    // Defer preview_gfx_ allocation until DrawSpriteTile() is called
  }

  Sprite(uint8_t id, uint8_t x, uint8_t y, uint8_t subtype, uint8_t layer,
         bool resolve_name = true)
      : id_(id), nx_(x), ny_(y), subtype_(subtype), layer_(layer) {
    x_ = x;
    y_ = y;
    overlord_ = (subtype & 0x07) == 0x07 && id > 0 && id <= 0x1A;
    if (resolve_name) {
      name_ = overlord_ ? kOverlordNames[id - 1] : ResolveSpriteName(id);
    }
  }

  void InitSprite(const std::vector<uint8_t>& src, uint8_t overworld_map_id,
                  uint8_t id, uint8_t x, uint8_t y, int map_x, int map_y) {
    placement_id_.reset();
    untracked_insert_ = false;
    current_gfx_ = src;
    overworld_ = true;
    map_id_ = static_cast<int>(overworld_map_id);
    id_ = id;
    entity_type_ = zelda3::GameEntity::EntityType::kSprite;
    entity_id_ = id;
    x_ = map_x_;
    y_ = map_y_;
    nx_ = x;
    ny_ = y;
    name_ = ResolveSpriteName(id);
    map_x_ = map_x;
    map_y_ = map_y;
    // Defer preview_gfx_ allocation until DrawSpriteTile() is called
  }

  void Draw();
  // Optional source-backed static layout; omitted layouts keep vanilla drawing.
  void RenderPreviewGraphics(std::span<const uint8_t> graphics,
                             const SpriteOamLayout* layout_override = nullptr,
                             std::span<const uint8_t> graphics_resource = {});
  void ClearPreviewGraphics();
  void DrawSpriteTile(int x, int y, int srcx, int srcy, int pal,
                      bool mirror_x = false, bool mirror_y = false,
                      int sizex = 2, int sizey = 2);

  void UpdateMapProperties(uint16_t map_id,
                           const void* context = nullptr) override;
  void UpdateCoordinates(int map_x, int map_y);

  auto preview_graphics() const { return &preview_gfx_; }
  // Pixel-buffer extent relative to the sprite's room anchor. External
  // previews may grow beyond the legacy 64x64 extent; use w as the row stride.
  SDL_Rect preview_bounds() const { return preview_bounds_; }
  // True when the last Draw()/RenderPreviewGraphics() had no routine for this
  // id and drew the generic placeholder tile instead of the sprite's art.
  bool preview_is_placeholder() const { return preview_placeholder_; }
  auto id() const { return id_; }
  auto set_id(uint8_t id) { id_ = id; }
  // Optional ROM authoring identity, distinct from runtime code and UI row.
  // Value copies retain it; a new/reinitialized sprite starts unbound.
  std::optional<uint32_t> placement_id() const { return placement_id_; }
  void set_placement_id(std::optional<uint32_t> id) { placement_id_ = id; }
  // Added in this session while the placement table was full. Tells the row
  // apart from an untracked row that was read from the ROM.
  bool untracked_insert() const { return untracked_insert_; }
  void set_untracked_insert(bool value) { untracked_insert_ = value; }
  auto x() const { return x_; }
  auto y() const { return y_; }
  auto nx() const { return nx_; }
  auto ny() const { return ny_; }
  auto map_id() const { return map_id_; }
  // Ownership-only change for a validated overworld geometry transaction.
  // World position, row identity, packed flags and preview buffers stay intact.
  void SetOverworldArea(uint8_t owner, uint8_t x, uint8_t y) {
    map_id_ = owner;
    nx_ = x;
    ny_ = y;
  }

  auto map_x() const { return map_x_; }
  auto map_y() const { return map_y_; }
  // Preserve packed coordinate bits not exposed by the overworld editor.
  uint8_t overworld_x_flags() const { return overworld_x_flags_; }
  uint8_t overworld_y_flags() const { return overworld_y_flags_; }
  void set_overworld_coordinate_flags(uint8_t x, uint8_t y) {
    overworld_x_flags_ = x & 0xC0;
    overworld_y_flags_ = y & 0xC0;
  }
  auto game_state() const { return game_state_; }

  auto layer() const { return layer_; }
  auto subtype() const { return subtype_; }

  auto width() const { return width_; }
  auto height() const { return height_; }
  // By value so `auto n = sprite.name()` stays an owning copy.
  auto name() const { return name_; }
  auto deleted() const { return deleted_; }
  auto set_deleted(bool deleted) { deleted_ = deleted; }
  auto set_key_drop(int key) { key_drop_ = key; }
  auto key_drop() const { return key_drop_; }

  // Check if this sprite is an overlord (special sprite type with different limits)
  bool IsOverlord() const { return overlord_ != 0; }

  // Setters for editable properties
  void set_subtype(int subtype) { subtype_ = subtype; }
  void set_layer(int layer) { layer_ = layer; }

 private:
  std::optional<uint32_t> placement_id_;
  bool untracked_insert_ = false;
  uint8_t overworld_x_flags_ = 0;
  uint8_t overworld_y_flags_ = 0;
  uint8_t map_id_ = 0;
  uint8_t game_state_ = 0;
  uint8_t id_ = 0;
  uint8_t nx_ = 0;
  uint8_t ny_ = 0;
  uint8_t overlord_ = 0;
  uint8_t lower_x_ = 32;
  uint8_t lower_y_ = 32;
  uint8_t higher_x_ = 0;
  uint8_t higher_y_ = 0;

  int width_ = 16;
  int height_ = 16;
  int map_x_ = 0;
  int map_y_ = 0;
  int layer_ = 0;
  int subtype_ = 0;
  int key_drop_ = 0;

  bool deleted_ = false;
  bool overworld_ = false;

  std::string name_;
  static constexpr SDL_Rect kDefaultPreviewBounds = {-16, -16, 64, 64};
  SDL_Rect preview_bounds_ = kDefaultPreviewBounds;
  bool measuring_preview_bounds_ = false;
  bool preview_placeholder_ = false;
  std::vector<uint8_t> preview_gfx_;
  std::vector<uint8_t> current_gfx_;
  const uint8_t* external_gfx_ = nullptr;
  size_t external_gfx_size_ = 0;

  SDL_Rect bounding_box_{};
};

// Copies the art a layout brings with it (`art`, from SpritePreviewResourceCache)
// into `obj_tiles`: 512 OBJ tiles as 8bpp pixels, 16 tiles per row. Returns
// false, changing nothing, when the layout needs art and `art` doesn't hold it.
bool ApplyPreviewArt(const SpriteOamLayout& layout,
                     std::span<const uint8_t> art,
                     std::span<uint8_t> obj_tiles);

}  // namespace zelda3
}  // namespace yaze

#endif
