#ifndef YAZE_APP_EDITOR_DUNGEON_SPRITE_KEY_PIXELS_H_
#define YAZE_APP_EDITOR_DUNGEON_SPRITE_KEY_PIXELS_H_

#include <span>

#include "app/editor/dungeon/dungeon_selection_edit.h"

namespace yaze::editor {

// Mirror Room's object BG1 pass. The canvas draws the actors separately.
// Compare keys in draw order, including a removed key or a changed carrier.
inline bool SpriteKeyPixelsChanged(std::span<const DungeonSpriteSnapshot> saved,
                                   std::span<const zelda3::Sprite> live) {
  auto it = saved.begin();
  for (const auto& sprite : live) {
    if (sprite.key_drop() <= 0)
      continue;
    while (it != saved.end() && it->key_drop <= 0)
      ++it;
    if (it == saved.end() || it->key_drop != sprite.key_drop() ||
        it->x != sprite.x() || it->y != sprite.y())
      return true;
    ++it;
  }
  while (it != saved.end() && it->key_drop <= 0)
    ++it;
  return it != saved.end();
}

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_DUNGEON_SPRITE_KEY_PIXELS_H_
