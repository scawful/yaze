#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"

#include <algorithm>
#include <vector>

#include "app/gfx/resource/arena.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {
namespace {

constexpr int kSheetWidth = 128;
constexpr size_t kMaxCachedPreviews = 128;

uint64_t CacheId(const OverworldSheetPreviewKey& key) {
  return (static_cast<uint64_t>(key.sheet_id) << 32) ^ key.palette_hash;
}

}  // namespace

int OverworldSlotPreviewRow(int slot) {
  const auto role = gfx::RoleForBlocksetSlot(slot);
  return gfx::DefaultBindingFor(role).cgram_base_row;
}

gfx::SnesPalette OverworldSlotPreviewPalette(
    const gfx::SnesPalette& map_palette, int slot) {
  const size_t base =
      static_cast<size_t>(OverworldSlotPreviewRow(slot)) * 16 +
      (zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot) ? 8 : 0);
  gfx::SnesPalette colors;
  for (int i = 0; i < 8; ++i) {
    if (base + static_cast<size_t>(i) < map_palette.size()) {
      colors.AddColor(map_palette[base + static_cast<size_t>(i)]);
    } else {
      colors.AddColor(gfx::SnesColor(0));
    }
  }
  return colors;
}

uint64_t HashOverworldPreviewPalette(const gfx::SnesPalette& palette) {
  uint64_t hash = 14695981039346656037ull;
  for (size_t i = 0; i < palette.size(); ++i) {
    const uint16_t word = palette[i].snes();
    hash ^= static_cast<uint64_t>(word & 0xFF);
    hash *= 1099511628211ull;
    hash ^= static_cast<uint64_t>(word >> 8);
    hash *= 1099511628211ull;
  }
  return hash;
}

OverworldSheetPreviewKey MakeOverworldSheetPreviewKey(
    uint16_t sheet_id, uint64_t revision,
    const gfx::SnesPalette& slot_palette) {
  return OverworldSheetPreviewKey{sheet_id, revision,
                                  HashOverworldPreviewPalette(slot_palette)};
}

gfx::Bitmap* OverworldSheetPreviewCache::Sync(
    const OverworldSheetPreviewKey& key, absl::Span<const uint8_t> pixels,
    const gfx::SnesPalette& palette) {
  if (pixels.empty() || palette.empty() || pixels.size() % kSheetWidth != 0) {
    return nullptr;
  }
  const uint64_t id = CacheId(key);
  auto found = index_.find(id);
  if (found == index_.end()) {
    if (entries_.size() >= kMaxCachedPreviews) {
      Clear();
    }
    index_.emplace(id, entries_.size());
    entries_.push_back(Entry{key, {}});
    found = index_.find(id);
  }
  auto& entry = entries_[found->second];
  const bool pixels_changed =
      !(entry.key == key) || !entry.bitmap.is_active() ||
      entry.bitmap.vector().size() != pixels.size() ||
      !std::equal(pixels.begin(), pixels.end(), entry.bitmap.vector().begin());
  if (pixels_changed) {
    entry.bitmap.Create(kSheetWidth,
                        static_cast<int>(pixels.size() / kSheetWidth), 8,
                        std::vector<uint8_t>(pixels.begin(), pixels.end()));
  }
  if (pixels_changed || !(entry.bitmap.palette() == palette)) {
    entry.bitmap.SetPalette(palette);
    if (entry.bitmap.texture()) {
      entry.bitmap.UpdateTexture();
    }
  }
  entry.key = key;
  entry.bitmap.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
  if (!entry.bitmap.is_active()) {
    entry.bitmap.set_active(true);
  }
  if (entry.bitmap.texture() == nullptr) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &entry.bitmap);
  }
  return &entry.bitmap;
}

void OverworldSheetPreviewCache::Clear() {
  entries_.clear();
  index_.clear();
}

}  // namespace yaze::editor
