#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_SPRITE_PLACEMENT_FLAG_CACHE_H_
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_SPRITE_PLACEMENT_FLAG_CACHE_H_

// ImGui-free, header-only cache behind the on-canvas "sheet not loaded"
// outline (OverworldEditor::IsSpritePlacementInvalid). The evaluation itself
// stays in EntityMutationService::EvaluateSpritePlacement; this only decides
// when a previous answer is still valid.
//
// An answer depends on: the sprite occurrence (id, map, deleted), the phase,
// the parent area and the parent's sprite graphics set for that phase, and the
// live (non-deleted) sprite ids on the sprite's map. Each cached entry stores
// exactly those inputs and is reused only when all still match, so:
//  - changing a parent's sprite graphics or the drawn phase misses the cache;
//  - a reused/shifted Sprite address (vector erase/insert/realloc) misses;
//  - adding/removing/replacing a sprite on a map misses for that map only.
// The roster is hashed once per Refresh (O(n)) into a per-map signature, so a
// draw of n sprites costs O(n) total instead of O(n^2).
//
// The ROM sprite-blockset row is part of the inputs (blockset_sig), so editing
// the graphics set behind an unchanged index also misses. Not covered (call
// Clear()): changes to the project requirements catalog file.

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "zelda3/sprite/sprite.h"

namespace yaze::editor {

// Parent area and graphics set a sprite is evaluated against.
struct SpriteParentContext {
  bool valid = false;
  int parent_id = 0;
  uint8_t spr_gfx = 0;
  // Packed bytes of the ROM sprite-blockset row for `spr_gfx` (0 if unread).
  // Catches a changed graphics set whose index did not change.
  uint32_t blockset_sig = 0;
};

// Staleness keys for the picker's per-sprite-id thumbnails. A thumbnail is
// drawn from the target map's graphics and the palette, so it is stale when
// either (or the map) changes; the 64KB graphics hash is taken once per
// (frame, map), not per row.
class SpriteThumbnailKeys {
 public:
  // `palette_words()` returns the palette as std::vector<uint16_t>; it is only
  // called when the (frame, map) memo misses.
  template <typename PaletteWords>
  uint64_t ContextKey(int map_id, uint64_t frame,
                      const std::vector<uint8_t>& graphics,
                      PaletteWords&& palette_words) {
    if (memo_valid_ && memo_map_ == map_id && memo_frame_ == frame) {
      return memo_key_;
    }
    uint64_t h = 1469598103934665603ULL ^ static_cast<uint64_t>(map_id);
    const auto fold = [&h](uint64_t v) {
      h = (h ^ v) * 1099511628211ULL;
    };
    fold(graphics.size());
    for (uint8_t b : graphics) {
      fold(b);
    }
    const std::vector<uint16_t> palette = palette_words();
    fold(palette.size());
    for (uint16_t c : palette) {
      fold(c);
    }
    memo_valid_ = true;
    memo_map_ = map_id;
    memo_frame_ = frame;
    memo_key_ = h;
    return h;
  }

  bool IsCurrent(int sprite_id, uint64_t key) const {
    return sprite_id >= 0 && sprite_id < 256 && valid_[sprite_id] &&
           keys_[sprite_id] == key;
  }
  void Mark(int sprite_id, uint64_t key) {
    if (sprite_id >= 0 && sprite_id < 256) {
      valid_[sprite_id] = true;
      keys_[sprite_id] = key;
    }
  }
  void Reset() { *this = SpriteThumbnailKeys{}; }

 private:
  std::array<uint64_t, 256> keys_{};
  std::array<bool, 256> valid_{};
  bool memo_valid_ = false;
  int memo_map_ = 0;
  uint64_t memo_frame_ = 0;
  uint64_t memo_key_ = 0;
};

class SpritePlacementFlagCache {
 public:
  static constexpr int kPhaseCount = 3;

  // Refreshes the per-map roster signatures for `phase`. Cheap no-op when the
  // same `epoch` (e.g. UI frame) sees the same vector storage and size.
  // Storage or size changes drop that phase's entries (bounds memory and
  // kills pointer reuse); in-place edits are caught by per-entry validation.
  void Refresh(int phase, const std::vector<zelda3::Sprite>& roster,
               uint64_t epoch) {
    if (phase < 0 || phase >= kPhaseCount) {
      return;
    }
    PhaseState& state = phases_[phase];
    const bool storage_changed =
        state.data != roster.data() || state.size != roster.size();
    if (state.fresh && !storage_changed && state.epoch == epoch) {
      return;
    }
    if (storage_changed) {
      state.entries.clear();
    }
    state.fresh = true;
    state.epoch = epoch;
    state.data = roster.data();
    state.size = roster.size();
    state.map_signature.clear();
    for (const auto& sprite : roster) {
      if (!sprite.deleted()) {
        state.map_signature[sprite.map_id()] += Mix(sprite.id());
      }
    }
    ++refresh_count_;
  }

  // Signature of the live sprite ids on `map_id` (order independent).
  uint64_t MapSignature(int phase, int map_id) const {
    if (phase < 0 || phase >= kPhaseCount) {
      return 0;
    }
    const auto& sigs = phases_[phase].map_signature;
    const auto it = sigs.find(map_id);
    return it == sigs.end() ? 0 : it->second;
  }

  // `resolve(map_id, phase)` -> SpriteParentContext (cheap; O(1)).
  // `evaluate(sprite)` -> bool "incompatible" (the expensive evaluation).
  // `sprite` should be an element of the roster passed to Refresh for `phase`;
  // otherwise the answer is computed but not cached.
  template <typename Resolve, typename Evaluate>
  bool Flag(int phase, const zelda3::Sprite& sprite, Resolve&& resolve,
            Evaluate&& evaluate) {
    if (sprite.deleted() || phase < 0 || phase >= kPhaseCount) {
      return false;
    }
    PhaseState& state = phases_[phase];
    const SpriteParentContext parent = resolve(sprite.map_id(), phase);
    if (!parent.valid) {
      return false;  // Not evaluable -> classified Unknown, never flagged.
    }
    Entry fresh;
    fresh.id = sprite.id();
    fresh.map_id = sprite.map_id();
    fresh.parent_id = parent.parent_id;
    fresh.spr_gfx = parent.spr_gfx;
    fresh.blockset_sig = parent.blockset_sig;
    fresh.map_signature = MapSignature(phase, sprite.map_id());

    const bool in_roster = state.data != nullptr && &sprite >= state.data &&
                           &sprite < state.data + state.size;
    if (in_roster) {
      const auto it = state.entries.find(&sprite);
      if (it != state.entries.end() && it->second.SameInputs(fresh)) {
        return it->second.invalid;
      }
    }
    fresh.invalid = evaluate(sprite);
    ++evaluation_count_;
    if (in_roster) {
      state.entries[&sprite] = fresh;
    }
    return fresh.invalid;
  }

  void Clear() {
    for (auto& state : phases_) {
      state = PhaseState{};
    }
  }

  // Test hooks: how many roster hashes / evaluations have actually run.
  size_t refresh_count() const { return refresh_count_; }
  size_t evaluation_count() const { return evaluation_count_; }

 private:
  struct Entry {
    uint8_t id = 0;
    uint8_t map_id = 0;
    int parent_id = 0;
    uint8_t spr_gfx = 0;
    uint32_t blockset_sig = 0;
    uint64_t map_signature = 0;
    bool invalid = false;

    bool SameInputs(const Entry& o) const {
      return id == o.id && map_id == o.map_id && parent_id == o.parent_id &&
             spr_gfx == o.spr_gfx && blockset_sig == o.blockset_sig &&
             map_signature == o.map_signature;
    }
  };

  struct PhaseState {
    bool fresh = false;
    uint64_t epoch = 0;
    const zelda3::Sprite* data = nullptr;
    size_t size = 0;
    std::unordered_map<int, uint64_t> map_signature;
    std::unordered_map<const zelda3::Sprite*, Entry> entries;
  };

  // splitmix64 so sums of ids do not collide on simple permutations.
  static uint64_t Mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
  }

  std::array<PhaseState, kPhaseCount> phases_;
  size_t refresh_count_ = 0;
  size_t evaluation_count_ = 0;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_SPRITE_PLACEMENT_FLAG_CACHE_H_
