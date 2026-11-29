#ifndef YAZE_APP_GFX_TYPES_SNES_PALETTE_LAYOUT_H_
#define YAZE_APP_GFX_TYPES_SNES_PALETTE_LAYOUT_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/rom_settings.h"

namespace yaze::gfx {

struct PaletteGroup;

namespace palette_group_internal {

enum class OverworldPaletteKind { kMain, kAuxiliary, kAnimated };

// A validated native span in normalized (copier-header-free) ROM coordinates.
// Span/shape validation does not grant storage ownership.
class ResolvedPaletteRecord {
 public:
  uint32_t pc_address() const { return pc_address_; }
  uint32_t snes_address() const { return snes_address_; }
  int color_count() const { return color_count_; }
  size_t byte_size() const { return static_cast<size_t>(color_count_) * 2; }
  absl::StatusOr<uint32_t> ColorAddress(int color_index) const;
  absl::StatusOr<std::pair<uint32_t, uint32_t>> ColorWriteRange(
      int color_index) const;

 private:
  friend class OverworldPaletteLayout;
  friend absl::StatusOr<ResolvedPaletteRecord> ResolvePaletteRecord(
      std::optional<uint32_t>, uint64_t, size_t);
  ResolvedPaletteRecord(uint32_t pc, uint32_t snes, int colors)
      : pc_address_(pc), snes_address_(snes), color_count_(colors) {}
  uint32_t pc_address_;
  uint32_t snes_address_;
  int color_count_;
};

absl::StatusOr<ResolvedPaletteRecord> ResolvePaletteRecord(
    std::optional<uint32_t> snes_address, uint64_t color_count,
    size_t normalized_rom_size);

// Proposed capacity describes unbound slots, never an active native directory.
class OverworldPaletteLayout {
 public:
  static constexpr int kLegacyPaletteSetCount = 0x1F;
  static constexpr int kMaxPaletteSetCount = 0x80;

  static OverworldPaletteLayout Legacy();
  static OverworldPaletteLayout ProposedUnbound();
  // Explicit project binding for the extended overworld palette ABI.
  // Missing keys retain Legacy; incomplete declarations fail closed.
  static absl::StatusOr<OverworldPaletteLayout> FromOverrides(
      const core::RomAddressOverrides& overrides, size_t normalized_rom_size);
  bool has_main_extension() const { return main_extension_pc_.has_value(); }
  bool has_aux_extension() const { return aux_extension_pc_.has_value(); }
  bool has_anim_extension() const { return anim_extension_pc_.has_value(); }
  bool has_palette_set_extension() const {
    return palette_set_extension_pc_.has_value();
  }
  bool has_extension(OverworldPaletteKind kind) const {
    return extension_pc(kind).has_value();
  }
  bool has_any_extension() const {
    return has_main_extension() || has_aux_extension() ||
           has_anim_extension() || has_palette_set_extension();
  }
  std::optional<uint32_t> extension_pc(OverworldPaletteKind kind) const {
    switch (kind) {
      case OverworldPaletteKind::kMain:
        return main_extension_pc_;
      case OverworldPaletteKind::kAuxiliary:
        return aux_extension_pc_;
      case OverworldPaletteKind::kAnimated:
        return anim_extension_pc_;
    }
    return std::nullopt;
  }
  std::optional<uint32_t> palette_set_extension_pc() const {
    return palette_set_extension_pc_;
  }
  uint32_t palette_set_extension_count() const {
    return palette_set_extension_count_;
  }
  int PaletteSetCount() const {
    return kLegacyPaletteSetCount +
           static_cast<int>(palette_set_extension_count_);
  }
  int MaxPaletteSetSelector() const { return PaletteSetCount() - 1; }
  absl::StatusOr<uint32_t> ResolvePaletteSetAddress(
      int selector, uint32_t legacy_table_pc, size_t normalized_rom_size) const;
  // Includes unbound declared slots; Resolve is required before any use.
  int RecordCount(OverworldPaletteKind kind) const;
  absl::StatusOr<ResolvedPaletteRecord> Resolve(
      OverworldPaletteKind kind, int selector,
      size_t normalized_rom_size) const;

 private:
  explicit OverworldPaletteLayout(bool proposed) : proposed_(proposed) {}
  bool proposed_;
  std::optional<uint32_t> main_extension_pc_;
  std::optional<uint32_t> aux_extension_pc_;
  std::optional<uint32_t> anim_extension_pc_;
  std::optional<uint32_t> palette_set_extension_pc_;
  uint32_t palette_set_extension_count_ = 0;
};

absl::StatusOr<uint32_t> ResolvePaletteColorAddress(
    const OverworldPaletteLayout& layout, const std::string& group,
    int palette_index, int color_index, size_t normalized_rom_size);

absl::Status LoadOverworldPaletteRecords(
    OverworldPaletteKind kind, const OverworldPaletteLayout& layout,
    const std::vector<uint8_t>& normalized_rom_data, PaletteGroup& group);

}  // namespace palette_group_internal

}  // namespace yaze::gfx

#endif  // YAZE_APP_GFX_TYPES_SNES_PALETTE_LAYOUT_H_
