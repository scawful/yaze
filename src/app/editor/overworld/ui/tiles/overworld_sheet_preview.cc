#include "app/editor/overworld/ui/tiles/overworld_sheet_preview.h"

#include <algorithm>
#include <vector>

#include "app/gfx/resource/arena.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {
namespace {

constexpr int kSheetWidth = 128;
constexpr size_t kSlotBytes = 0x1000;  // 128 x 32 pixels per sheet slot.
constexpr size_t kMaxCachedPreviews = 128;

uint64_t MixHash(uint64_t hash, uint64_t value) {
  constexpr uint64_t kFnvPrime = 1099511628211ull;
  hash ^= value;
  hash *= kFnvPrime;
  return hash;
}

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

std::vector<uint8_t> BuildRemappedTile8AreaGraphics(
    absl::Span<const uint8_t> current_graphics) {
  if (current_graphics.empty()) {
    return {};
  }
  std::vector<uint8_t> remapped(current_graphics.size(), 0);
  const size_t slot_count =
      (current_graphics.size() + kSlotBytes - 1) / kSlotBytes;
  for (size_t s = 0; s < slot_count; ++s) {
    const int slot = static_cast<int>(s);
    int row = 0;
    int half = 0;
    if (slot < 8) {
      row = OverworldSlotPreviewRow(slot);
      half = zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot) ? 8 : 0;
    } else if (slot <= 11) {
      // Global sprite sheets (0x73, 0x74, 0x79, 0x7A) map to CGRAM row 9.
      row = 9;
    } else if (slot <= 13) {
      // Area sprite palette 1 (row 13).
      row = 13;
    } else {
      // Area sprite palette 2 (row 14).
      row = 14;
    }
    const size_t start = s * kSlotBytes;
    const size_t end = std::min(current_graphics.size(), start + kSlotBytes);
    for (size_t i = start; i < end; ++i) {
      const uint8_t raw = current_graphics[i];
      if ((raw & 0x80) != 0) {
        // OverworldMap::ProcessGraphicsBuffer adds 0x88 to high-half slots.
        const uint8_t px = raw & 0x07;
        remapped[i] = px == 0 ? 0 : static_cast<uint8_t>(row * 16 + half + px);
      } else if (raw == 0) {
        remapped[i] = 0;
      } else if (raw < 8) {
        remapped[i] = static_cast<uint8_t>(row * 16 + half + raw);
      } else if (raw < 16) {
        // 4BPP DMA preview pixels 8..15 already target the row's high half.
        remapped[i] = static_cast<uint8_t>(row * 16 + raw);
      } else {
        const uint8_t px = raw & 0x07;
        remapped[i] = px == 0 ? 0 : static_cast<uint8_t>(row * 16 + half + px);
      }
    }
  }
  return remapped;
}

uint64_t HashOverworldTile8AreaGraphics(absl::Span<const uint8_t> pixels,
                                        const gfx::SnesPalette& palette,
                                        uint64_t sheet_revisions_hash) {
  uint64_t hash = 14695981039346656037ull;
  hash = MixHash(hash, HashOverworldPreviewPalette(palette));
  hash = MixHash(hash, sheet_revisions_hash);
  hash = MixHash(hash, static_cast<uint64_t>(pixels.size()));
  for (uint8_t px : pixels) {
    hash = MixHash(hash, px);
  }
  return hash;
}

uint64_t ComputeOverworldMapSheetRevisionsHash(
    const zelda3::OverworldMap& map, const zelda3::GameData* game_data) {
  uint64_t hash = 14695981039346656037ull;
  const auto window_world =
      game_data != nullptr ? game_data->OverworldMapWindowWorld(map.index())
                           : zelda3::WindowWorldForOverworldMap(map.index());
  for (int slot = 0; slot < 16; ++slot) {
    const uint16_t sheet = map.static_graphics(slot);
    hash = MixHash(hash, sheet);
    if (game_data != nullptr) {
      hash =
          MixHash(hash, game_data->GraphicsSheetRevision(sheet, window_world));
    }
  }
  const uint16_t anim_sheet = map.animated_sheet();
  hash = MixHash(hash, anim_sheet);
  if (game_data != nullptr && anim_sheet != 0) {
    hash = MixHash(hash,
                   game_data->GraphicsSheetRevision(anim_sheet, window_world));
  }
  return hash;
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
