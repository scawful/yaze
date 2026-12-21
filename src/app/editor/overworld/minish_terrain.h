#ifndef YAZE_APP_EDITOR_OVERWORLD_MINISH_TERRAIN_H_
#define YAZE_APP_EDITOR_OVERWORLD_MINISH_TERRAIN_H_

#include <array>
#include <optional>
#include <span>
#include <string>

#include "app/editor/registry/undo_manager.h"
#include "app/gfx/types/snes_tile.h"
#include "core/project.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/tile_brush.h"

namespace yaze::editor {

// Pages live in the project descriptor, never in the 192-map ROM arrays.
// Native streams can be shared with another page, including area zero.
class MinishTerrain {
 public:
  MinishTerrain() = default;
  // Undo actions point at this document.
  MinishTerrain(const MinishTerrain&) = delete;
  MinishTerrain& operator=(const MinishTerrain&) = delete;
  static constexpr int kSide = 32;
  static constexpr int kCount = zelda3::kMinishAreaCount;
  struct Look {
    std::array<uint8_t, 8> sheets{0x3a, 0x3b, 0x3c, 0xff,
                                  0x53, 0x4d, 0xff, 0x5b};
    uint8_t main_palette = 0;
    uint8_t palette_set = 2;
    uint8_t animated = 0x5b;
    bool dark = false;
    bool operator==(const Look&) const = default;
  };
  struct Page {
    Look look;
    std::array<uint16_t, kSide * kSide> tiles{};
    bool operator==(const Page&) const = default;
  };
  static bool Available(const project::YazeProject* owner, bool native_rows);
  static absl::StatusOr<Page> ReadNative(
      const Rom& rom, const zelda3::MinishArea& area,
      std::span<const gfx::Tile32> definitions);
  absl::Status Load(const std::string& bytes);
  std::string Serialize() const;
  bool dirty() const { return prepared_.has_value() || pages_ != saved_; }
  absl::Status Prepare(project::YazeProject* owner);
  void Committed(const project::YazeProject* owner);
  int index() const { return index_; }
  int map_id() const {
    return (overlay_ ? 0x90 : zelda3::kMinishFirstArea) + index_;
  }
  absl::Status LoadOverlays(const Rom& rom, std::span<const gfx::Tile32> defs,
                            const std::string& draft);
  int Canonical(int slot) const {
    if (slot >= 0 && slot < kCount)
      for (int i = 0; i < kCount; ++i)
        if (aliases_[i] & (1u << slot))
          return i;
    return -1;
  }
  void CreateBlank() {
    Page p;
    if (!overlay_ && index_ == 0)
      p.tiles.fill(0xc82);
    Create(p);
  }
  const Page* page() const {
    return pages_[index_] ? &*pages_[index_] : nullptr;
  }
  bool has(int i) const {
    return i >= 0 && i < kCount && pages_[i].has_value();
  }
  void Select(int index);
  void Create(Page page);
  void SetLook(const Look& look);
  void Paint(int x, int y, const zelda3::TileBrush& brush);
  void Drag(int x, int y, const zelda3::TileBrush& brush);
  void Finish();
  absl::Status Undo();
  absl::Status Redo();
  bool CanUndo() const { return history_.CanUndo() || stroke_.has_value(); }
  bool CanRedo() const { return history_.CanRedo(); }

 private:
  class Change;
  using Slot = std::optional<Page>;
  void Record(Slot before, std::string label);
  std::array<Slot, kCount> pages_{}, saved_{};
  bool overlay_ = false;
  std::array<uint16_t, kCount> aliases_{};
  std::array<Slot, kCount> originals_{};
  std::string baseline_;
  std::optional<std::string> prepared_;
  int index_ = 0;
  Slot stroke_;
  int last_x_ = -1, last_y_ = -1;
  UndoManager history_;
};

}  // namespace yaze::editor
#endif
