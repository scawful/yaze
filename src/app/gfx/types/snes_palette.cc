#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_palette_layout.h"

#include "app/platform/sdl_compat.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_color.h"
#include "imgui/imgui.h"
#include "rom/snes.h"
#include "util/macro.h"
#include "zelda3/palette_constants.h"

namespace yaze::gfx {

SnesPalette::SnesPalette(char* data) {
  assert((sizeof(data) % 4 == 0) && (sizeof(data) <= 32));
  for (unsigned i = 0; i < sizeof(data); i += 2) {
    SnesColor col;
    col.set_snes(static_cast<uint8_t>(data[i + 1]) << 8);
    col.set_snes(col.snes() | static_cast<uint8_t>(data[i]));
    colors_[size_++] = col;
  }
}

SnesPalette::SnesPalette(const unsigned char* snes_pal) {
  assert((sizeof(snes_pal) % 4 == 0) && (sizeof(snes_pal) <= 32));
  for (unsigned i = 0; i < sizeof(snes_pal); i += 2) {
    SnesColor col;
    col.set_snes(snes_pal[i + 1] << (uint16_t)8);
    col.set_snes(col.snes() | snes_pal[i]);
    colors_[size_++] = col;
  }
}

SnesPalette::SnesPalette(const char* data, size_t length) : size_(0) {
  for (size_t i = 0; i < length && size_ < kMaxColors; i += 2) {
    uint16_t color = (static_cast<uint8_t>(data[i + 1]) << 8) |
                     static_cast<uint8_t>(data[i]);
    colors_[size_++] = SnesColor(color);
  }
}

SnesPalette::SnesPalette(const std::vector<uint16_t>& colors) : size_(0) {
  for (const auto& color : colors) {
    if (size_ < kMaxColors) {
      colors_[size_++] = SnesColor(color);
    }
  }
}

SnesPalette::SnesPalette(const std::vector<SnesColor>& colors) : size_(0) {
  for (const auto& color : colors) {
    if (size_ < kMaxColors) {
      colors_[size_++] = color;
    }
  }
}

SnesPalette::SnesPalette(const std::vector<ImVec4>& colors) : size_(0) {
  for (const auto& color : colors) {
    if (size_ < kMaxColors) {
      colors_[size_++] = SnesColor(color);
    }
  }
}

/**
 * @namespace yaze::gfx::palette_group_internal
 * @brief Internal functions for loading palettes by group.
 */
namespace palette_group_internal {
absl::StatusOr<ResolvedPaletteRecord> ResolvePaletteRecord(
    std::optional<uint32_t> snes_address, uint64_t color_count,
    size_t normalized_rom_size) {
  if (!snes_address.has_value()) {
    return absl::FailedPreconditionError("Palette record storage is unbound");
  }
  if (color_count > std::numeric_limits<uint32_t>::max() / 2u) {
    return absl::OutOfRangeError("Palette record byte size overflows");
  }
  if (color_count != 35 && color_count != 21 && color_count != 7) {
    return absl::InvalidArgumentError(
        "Native palette records require 35, 21, or 7 colors");
  }
  const uint32_t address = *snes_address;
  if (address > 0xFFFFFFu || (address & 0x8000u) == 0) {
    return absl::InvalidArgumentError("Palette address is not mapped LoROM");
  }
  if (((address >> 16) & 0x7Fu) != 0x1Bu) {
    return absl::FailedPreconditionError(
        "Palette bank ABI is bound only to bank 1B");
  }
  const size_t bytes = static_cast<size_t>(color_count) * 2;
  if (bytes > 0x10000u - (address & 0xFFFFu)) {
    return absl::OutOfRangeError("Palette record crosses its native bank");
  }
  const uint32_t pc = yaze::SnesToPc(address);
  if (yaze::PcToSnes(pc) != (address & 0x7FFFFFu)) {
    return absl::InvalidArgumentError("Palette address does not round trip");
  }
  if (pc > normalized_rom_size || bytes > normalized_rom_size - pc) {
    return absl::OutOfRangeError("Palette record exceeds normalized ROM body");
  }
  return ResolvedPaletteRecord(pc, yaze::PcToSnes(pc),
                               static_cast<int>(color_count));
}

absl::StatusOr<uint32_t> ResolvedPaletteRecord::ColorAddress(
    int color_index) const {
  if (color_index < 0 || color_index >= color_count_) {
    return absl::OutOfRangeError(
        "Palette color selector is outside its record");
  }
  return pc_address_ + static_cast<uint32_t>(color_index) * 2u;
}

absl::StatusOr<std::pair<uint32_t, uint32_t>>
ResolvedPaletteRecord::ColorWriteRange(int color_index) const {
  const auto address = ColorAddress(color_index);
  if (!address.ok()) {
    return address.status();
  }
  return std::make_pair(*address, *address + 2u);
}

namespace {
struct PaletteExtensionSpec {
  OverworldPaletteKind kind;
  const char* label;
  const char* pc_key;
  const char* count_key;
  const char* abi_key;
  uint32_t expected_count;
  uint32_t colors_per_record;
};

constexpr PaletteExtensionSpec kPaletteExtensionSpecs[] = {
    {OverworldPaletteKind::kMain, "Main",
     core::RomAddressKey::kOverworldMainPaletteExtensionPc,
     core::RomAddressKey::kOverworldMainPaletteExtensionCount,
     core::RomAddressKey::kOverworldMainPaletteExtensionAbi, 16, 35},
    {OverworldPaletteKind::kAuxiliary, "Auxiliary",
     core::RomAddressKey::kOverworldAuxPaletteExtensionPc,
     core::RomAddressKey::kOverworldAuxPaletteExtensionCount,
     core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 32, 21},
    {OverworldPaletteKind::kAnimated, "Animated",
     core::RomAddressKey::kOverworldAnimPaletteExtensionPc,
     core::RomAddressKey::kOverworldAnimPaletteExtensionCount,
     core::RomAddressKey::kOverworldAnimPaletteExtensionAbi, 16, 7},
};

const zelda3::PaletteGroupMetadata* OverworldMetadata(
    OverworldPaletteKind kind) {
  switch (kind) {
    case OverworldPaletteKind::kMain:
      return &zelda3::PaletteMetadata::kOverworldMain;
    case OverworldPaletteKind::kAuxiliary:
      return &zelda3::PaletteMetadata::kOverworldAux;
    case OverworldPaletteKind::kAnimated:
      return &zelda3::PaletteMetadata::kOverworldAnimated;
  }
  return nullptr;
}

const PaletteExtensionSpec* FindExtensionSpec(OverworldPaletteKind kind) {
  for (const auto& spec : kPaletteExtensionSpecs) {
    if (spec.kind == kind) {
      return &spec;
    }
  }
  return nullptr;
}
}  // namespace

OverworldPaletteLayout OverworldPaletteLayout::Legacy() {
  return OverworldPaletteLayout(false);
}

OverworldPaletteLayout OverworldPaletteLayout::ProposedUnbound() {
  return OverworldPaletteLayout(true);
}

absl::StatusOr<OverworldPaletteLayout> OverworldPaletteLayout::FromOverrides(
    const core::RomAddressOverrides& overrides, size_t normalized_rom_size) {
  using namespace core::RomAddressKey;
  // These are byte extents, not selector counts. Check the project's existing
  // relocated dictionaries and tables before admitting writable palette data.
  const std::pair<const char*, uint32_t> relocated_spans[] = {
      {kOverworldMap16Expanded, 4096 * 8},
      {kOverworldMap32TrExpanded, 0x67E0},
      {kOverworldMap32BlExpanded, 0x67E0},
      {kOverworldMap32BrExpanded, 0x67E0},
      {kOverworldExpandedPtrHigh, 192 * 3},
      {kOverworldExpandedPtrLow, 192 * 3},
      {kOverworldExpandedPtrMarker, 1},
      {kOverworldEntranceMapExpanded, 256 * 2},
      {kOverworldEntrancePosExpanded, 256 * 2},
      {kOverworldEntranceIdExpanded, 256},
      {kOverworldEntranceFlagExpanded, 1},
      {kOverworldMessagesExpanded, 160 * 2},
      {kOverworldMapParentExpanded, 160},
      {kOverworldTransitionPosXExpanded, 160 * 2},
      {kOverworldTransitionPosYExpanded, 160 * 2},
      {kOverworldScreenChange1Expanded, 160 * 2},
      {kOverworldScreenChange2Expanded, 160 * 2},
      {kOverworldScreenChange3Expanded, 160 * 2},
      {kOverworldScreenChange4Expanded, 160 * 2},
      {kOverworldGfxPtr1, 256},
      {kOverworldGfxPtr2, 256},
      {kOverworldGfxPtr3, 256}};

  struct BoundSpan {
    const char* label;
    uint32_t pc;
    uint64_t end;
  };
  std::vector<BoundSpan> bound_spans;
  auto layout = Legacy();

  for (const auto& spec : kPaletteExtensionSpecs) {
    const auto pc = overrides.GetAddress(spec.pc_key);
    const auto count = overrides.GetAddress(spec.count_key);
    const auto abi = overrides.GetAddress(spec.abi_key);
    if (!pc && !count && !abi) {
      continue;
    }
    if (!pc || !count || !abi || *abi != 1 || *count != spec.expected_count) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "%s palette extension requires PC, count %u and ABI 1", spec.label,
          spec.expected_count));
    }
    const uint32_t ext_bytes =
        spec.expected_count * spec.colors_per_record * 2u;
    // ABI 1 binds an upper LoROM ROM bank, never a legacy table or WRAM bank.
    if (*pc < 0x200000u || *pc >= 0x3F0000u ||
        (*pc & 0x7FFFu) + ext_bytes > 0x8000u || *pc > normalized_rom_size ||
        ext_bytes > normalized_rom_size - *pc) {
      return absl::OutOfRangeError(absl::StrFormat(
          "%s palette extension exceeds its ROM bank or body", spec.label));
    }
    const uint64_t end = static_cast<uint64_t>(*pc) + ext_bytes;
    for (const auto& [key, bytes] : relocated_spans) {
      const auto other = overrides.GetAddress(key);
      if (other && *pc < static_cast<uint64_t>(*other) + bytes &&
          *other < end) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "%s palette storage overlaps '%s'", spec.label, key));
      }
    }
    for (const auto& prev : bound_spans) {
      if (*pc < prev.end && prev.pc < end) {
        return absl::FailedPreconditionError(
            absl::StrFormat("%s palette storage overlaps %s palette storage",
                            spec.label, prev.label));
      }
    }
    bound_spans.push_back({spec.label, *pc, end});
    switch (spec.kind) {
      case OverworldPaletteKind::kMain:
        layout.main_extension_pc_ = *pc;
        break;
      case OverworldPaletteKind::kAuxiliary:
        layout.aux_extension_pc_ = *pc;
        break;
      case OverworldPaletteKind::kAnimated:
        layout.anim_extension_pc_ = *pc;
        break;
    }
  }

  const auto pset_pc = overrides.GetAddress(kOverworldPaletteSetExtensionPc);
  const auto pset_count =
      overrides.GetAddress(kOverworldPaletteSetExtensionCount);
  const auto pset_abi = overrides.GetAddress(kOverworldPaletteSetExtensionAbi);
  if (pset_pc || pset_count || pset_abi) {
    constexpr uint32_t kMaxExtensionCount =
        static_cast<uint32_t>(kMaxPaletteSetCount - kLegacyPaletteSetCount);
    if (!pset_pc || !pset_count || !pset_abi || *pset_abi != 1 ||
        *pset_count == 0 || *pset_count > kMaxExtensionCount) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "PaletteSet palette extension requires PC, count 1..%u and ABI 1",
          kMaxExtensionCount));
    }
    const uint32_t ext_bytes = *pset_count * 4u;
    if (*pset_pc < 0x200000u || *pset_pc >= 0x3F0000u ||
        (*pset_pc & 0x7FFFu) + ext_bytes > 0x8000u ||
        *pset_pc > normalized_rom_size ||
        ext_bytes > normalized_rom_size - *pset_pc) {
      return absl::OutOfRangeError(
          "PaletteSet palette extension exceeds its ROM bank or body");
    }
    const uint64_t end = static_cast<uint64_t>(*pset_pc) + ext_bytes;
    for (const auto& [key, bytes] : relocated_spans) {
      const auto other = overrides.GetAddress(key);
      if (other && *pset_pc < static_cast<uint64_t>(*other) + bytes &&
          *other < end) {
        return absl::FailedPreconditionError(
            absl::StrFormat("PaletteSet palette storage overlaps '%s'", key));
      }
    }
    for (const auto& prev : bound_spans) {
      if (*pset_pc < prev.end && prev.pc < end) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "PaletteSet palette storage overlaps %s palette storage",
            prev.label));
      }
    }
    bound_spans.push_back({"PaletteSet", *pset_pc, end});
    layout.palette_set_extension_pc_ = *pset_pc;
    layout.palette_set_extension_count_ = *pset_count;
  }
  return layout;
}

absl::StatusOr<uint32_t> OverworldPaletteLayout::ResolvePaletteSetAddress(
    int selector, uint32_t legacy_table_pc, size_t normalized_rom_size) const {
  if (selector < 0 || selector >= PaletteSetCount()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Overworld palette set must be in 00–%02X", MaxPaletteSetSelector()));
  }
  uint32_t pc = 0;
  if (selector < kLegacyPaletteSetCount) {
    pc = legacy_table_pc + static_cast<uint32_t>(selector) * 4u;
  } else {
    if (!palette_set_extension_pc_.has_value()) {
      return absl::OutOfRangeError("Palette set extension is not bound");
    }
    const uint32_t ext_bytes = palette_set_extension_count_ * 4u;
    if (*palette_set_extension_pc_ > normalized_rom_size ||
        ext_bytes > normalized_rom_size - *palette_set_extension_pc_) {
      return absl::OutOfRangeError(
          "PaletteSet palette extension was truncated");
    }
    pc = *palette_set_extension_pc_ +
         static_cast<uint32_t>(selector - kLegacyPaletteSetCount) * 4u;
  }
  if (pc > normalized_rom_size || 4u > normalized_rom_size - pc) {
    return absl::OutOfRangeError("Palette set entry exceeds ROM body");
  }
  return pc;
}

int OverworldPaletteLayout::RecordCount(OverworldPaletteKind kind) const {
  const auto* metadata = OverworldMetadata(kind);
  if (!metadata) {
    return 0;
  }
  const auto* spec = FindExtensionSpec(kind);
  const int ext_count = (spec && extension_pc(kind).has_value())
                            ? static_cast<int>(spec->expected_count)
                            : 0;
  return metadata->palette_count +
         (proposed_ ? (kind == OverworldPaletteKind::kAuxiliary ? 2 : 1) : 0) +
         ext_count;
}

absl::StatusOr<ResolvedPaletteRecord> OverworldPaletteLayout::Resolve(
    OverworldPaletteKind kind, int selector, size_t normalized_rom_size) const {
  const auto* metadata = OverworldMetadata(kind);
  if (!metadata) {
    return absl::InvalidArgumentError("Unknown overworld palette kind");
  }
  if (selector < 0 || selector >= RecordCount(kind)) {
    return absl::OutOfRangeError(
        "Palette record selector is outside its layout");
  }
  if (selector >= metadata->palette_count) {
    const auto ext_pc = extension_pc(kind);
    const auto* spec = FindExtensionSpec(kind);
    if (ext_pc && spec) {
      const uint32_t record_bytes = spec->colors_per_record * 2u;
      // Revalidate the whole binding against the current body on every use.
      const uint32_t ext_bytes = spec->expected_count * record_bytes;
      if (*ext_pc > normalized_rom_size ||
          ext_bytes > normalized_rom_size - *ext_pc) {
        return absl::OutOfRangeError(
            absl::StrFormat("%s palette extension was truncated", spec->label));
      }
      const uint32_t pc =
          *ext_pc + static_cast<uint32_t>(selector - metadata->palette_count) *
                        record_bytes;
      return ResolvedPaletteRecord(pc, yaze::PcToSnes(pc),
                                   static_cast<int>(spec->colors_per_record));
    }
    return ResolvePaletteRecord(std::nullopt, metadata->colors_per_palette,
                                normalized_rom_size);
  }
  const uint64_t pc =
      metadata->base_address +
      static_cast<uint64_t>(selector) * metadata->colors_per_palette * 2u;
  if (pc > std::numeric_limits<uint32_t>::max()) {
    return absl::OutOfRangeError("Palette record address overflows");
  }
  return ResolvePaletteRecord(yaze::PcToSnes(static_cast<uint32_t>(pc)),
                              metadata->colors_per_palette,
                              normalized_rom_size);
}

absl::StatusOr<uint32_t> ResolvePaletteColorAddress(
    const OverworldPaletteLayout& layout, const std::string& group,
    int palette_index, int color_index, size_t normalized_rom_size) {
  if (palette_index < 0 || color_index < 0) {
    return absl::OutOfRangeError("Negative palette selector");
  }
  if (group == "ow_main" || group == "ow_aux" || group == "ow_animated") {
    OverworldPaletteKind kind = OverworldPaletteKind::kMain;
    if (group == "ow_aux") {
      kind = OverworldPaletteKind::kAuxiliary;
    } else if (group == "ow_animated") {
      kind = OverworldPaletteKind::kAnimated;
    }
    const auto record =
        layout.Resolve(kind, palette_index, normalized_rom_size);
    if (!record.ok())
      return record.status();
    return record->ColorAddress(color_index);
  }
  uint32_t pc;
  try {
    pc = GetPaletteAddress(group, palette_index, color_index);
  } catch (const std::out_of_range& e) {
    return absl::InvalidArgumentError(e.what());
  }
  if (pc > normalized_rom_size || normalized_rom_size - pc < 2) {
    return absl::OutOfRangeError("Palette color exceeds ROM body");
  }
  return pc;
}

absl::Status LoadOverworldPaletteRecords(
    OverworldPaletteKind kind, const OverworldPaletteLayout& layout,
    const std::vector<uint8_t>& normalized_rom_data, PaletteGroup& group) {
  const int count = layout.RecordCount(kind);
  if (count <= 0) {
    return absl::InvalidArgumentError("Unknown overworld palette kind");
  }
  std::vector<ResolvedPaletteRecord> records;
  records.reserve(count);
  for (int selector = 0; selector < count; ++selector) {
    auto record = layout.Resolve(kind, selector, normalized_rom_data.size());
    if (!record.ok()) {
      return record.status();
    }
    records.push_back(*record);
  }
  // Complete preflight before appending any colors or changing group state.
  for (const auto& record : records) {
    group.AddPalette(ReadPaletteFromRom(
        record.pc_address(), record.color_count(), normalized_rom_data.data()));
  }
  return absl::OkStatus();
}

absl::Status LoadOverworldMainPalettes(const std::vector<uint8_t>& rom_data,
                                       gfx::PaletteGroupMap& palette_groups) {
  return LoadOverworldPaletteRecords(OverworldPaletteKind::kMain,
                                     OverworldPaletteLayout::Legacy(), rom_data,
                                     palette_groups.overworld_main);
}

absl::Status LoadOverworldAuxiliaryPalettes(
    const std::vector<uint8_t>& rom_data,
    gfx::PaletteGroupMap& palette_groups) {
  return LoadOverworldPaletteRecords(OverworldPaletteKind::kAuxiliary,
                                     OverworldPaletteLayout::Legacy(), rom_data,
                                     palette_groups.overworld_aux);
}

absl::Status LoadOverworldAnimatedPalettes(
    const std::vector<uint8_t>& rom_data,
    gfx::PaletteGroupMap& palette_groups) {
  return LoadOverworldPaletteRecords(OverworldPaletteKind::kAnimated,
                                     OverworldPaletteLayout::Legacy(), rom_data,
                                     palette_groups.overworld_animated);
}

absl::Status LoadHUDPalettes(const std::vector<uint8_t>& rom_data,
                             gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 2; i++) {
    int offset = kHudPalettes + (i * 64);
    int num_colors = 32;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(
          absl::StrFormat("HUD palette %d out of bounds: offset %d, size %zu",
                          i, offset, rom_size));
    }
    palette_groups.hud.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}

absl::Status LoadGlobalSpritePalettes(const std::vector<uint8_t>& rom_data,
                                      gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();

  // Check first palette
  int offset1 = kGlobalSpritesLW;
  int num_colors1 = 60;
  if (offset1 < 0 || offset1 + (num_colors1 * 2) > static_cast<int>(rom_size)) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Global sprite LW palette out of bounds: offset %d, size %zu", offset1,
        rom_size));
  }
  palette_groups.global_sprites.AddPalette(
      gfx::ReadPaletteFromRom(offset1, num_colors1, data));

  // Check second palette
  int offset2 = kGlobalSpritePalettesDW;
  int num_colors2 = 60;
  if (offset2 < 0 || offset2 + (num_colors2 * 2) > static_cast<int>(rom_size)) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Global sprite DW palette out of bounds: offset %d, size %zu", offset2,
        rom_size));
  }
  palette_groups.global_sprites.AddPalette(
      gfx::ReadPaletteFromRom(offset2, num_colors2, data));
  return absl::OkStatus();
}

absl::Status LoadArmorPalettes(const std::vector<uint8_t>& rom_data,
                               gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 5; i++) {
    int offset = kArmorPalettes + (i * 30);
    int num_colors = 15;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(
          absl::StrFormat("Armor palette %d out of bounds: offset %d, size %zu",
                          i, offset, rom_size));
    }
    palette_groups.armors.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}

absl::Status LoadSwordPalettes(const std::vector<uint8_t>& rom_data,
                               gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 4; i++) {
    int offset = kSwordPalettes + (i * 6);
    int num_colors = 3;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(
          absl::StrFormat("Sword palette %d out of bounds: offset %d, size %zu",
                          i, offset, rom_size));
    }
    palette_groups.swords.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}

absl::Status LoadShieldPalettes(const std::vector<uint8_t>& rom_data,
                                gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 3; i++) {
    int offset = kShieldPalettes + (i * 8);
    int num_colors = 4;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Shield palette %d out of bounds: offset %d, size %zu", i, offset,
          rom_size));
    }
    palette_groups.shields.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}

absl::Status LoadSpriteAux1Palettes(const std::vector<uint8_t>& rom_data,
                                    gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 12; i++) {
    int offset = kSpritesPalettesAux1 + (i * 14);
    int num_colors = 7;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Sprite aux1 palette %d out of bounds: offset %d, size %zu", i,
          offset, rom_size));
    }
    palette_groups.sprites_aux1.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}

absl::Status LoadSpriteAux2Palettes(const std::vector<uint8_t>& rom_data,
                                    gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 11; i++) {
    int offset = kSpritesPalettesAux2 + (i * 14);
    int num_colors = 7;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Sprite aux2 palette %d out of bounds: offset %d, size %zu", i,
          offset, rom_size));
    }
    palette_groups.sprites_aux2.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}

absl::Status LoadSpriteAux3Palettes(const std::vector<uint8_t>& rom_data,
                                    gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 24; i++) {
    int offset = kSpritesPalettesAux3 + (i * 14);
    int num_colors = 7;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Sprite aux3 palette %d out of bounds: offset %d, size %zu", i,
          offset, rom_size));
    }
    palette_groups.sprites_aux3.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}

absl::Status LoadDungeonMainPalettes(const std::vector<uint8_t>& rom_data,
                                     gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 20; i++) {
    int offset = kDungeonMainPalettes + (i * 180);
    int num_colors = 90;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Dungeon main palette %d out of bounds: offset %d, size %zu", i,
          offset, rom_size));
    }
    palette_groups.dungeon_main.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}

absl::Status LoadGrassColors(const std::vector<uint8_t>& rom_data,
                             gfx::PaletteGroupMap& palette_groups) {
  size_t rom_size = rom_data.size();

  // Each color is 2 bytes
  if (kHardcodedGrassLW < 0 ||
      kHardcodedGrassLW + 2 > static_cast<int>(rom_size)) {
    return absl::OutOfRangeError(
        absl::StrFormat("Grass LW color out of bounds: offset %d, size %zu",
                        kHardcodedGrassLW, rom_size));
  }
  palette_groups.grass.AddColor(
      gfx::ReadColorFromRom(kHardcodedGrassLW, rom_data.data()));

  if (kHardcodedGrassDW < 0 ||
      kHardcodedGrassDW + 2 > static_cast<int>(rom_size)) {
    return absl::OutOfRangeError(
        absl::StrFormat("Grass DW color out of bounds: offset %d, size %zu",
                        kHardcodedGrassDW, rom_size));
  }
  palette_groups.grass.AddColor(
      gfx::ReadColorFromRom(kHardcodedGrassDW, rom_data.data()));

  if (kHardcodedGrassSpecial < 0 ||
      kHardcodedGrassSpecial + 2 > static_cast<int>(rom_size)) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Grass special color out of bounds: offset %d, size %zu",
        kHardcodedGrassSpecial, rom_size));
  }
  palette_groups.grass.AddColor(
      gfx::ReadColorFromRom(kHardcodedGrassSpecial, rom_data.data()));
  return absl::OkStatus();
}

absl::Status Load3DObjectPalettes(const std::vector<uint8_t>& rom_data,
                                  gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();

  int offset1 = kTriforcePalette;
  int num_colors1 = 8;
  if (offset1 < 0 || offset1 + (num_colors1 * 2) > static_cast<int>(rom_size)) {
    return absl::OutOfRangeError(
        absl::StrFormat("Triforce palette out of bounds: offset %d, size %zu",
                        offset1, rom_size));
  }
  palette_groups.object_3d.AddPalette(
      gfx::ReadPaletteFromRom(offset1, num_colors1, data));

  int offset2 = kCrystalPalette;
  int num_colors2 = 8;
  if (offset2 < 0 || offset2 + (num_colors2 * 2) > static_cast<int>(rom_size)) {
    return absl::OutOfRangeError(
        absl::StrFormat("Crystal palette out of bounds: offset %d, size %zu",
                        offset2, rom_size));
  }
  palette_groups.object_3d.AddPalette(
      gfx::ReadPaletteFromRom(offset2, num_colors2, data));
  return absl::OkStatus();
}

absl::Status LoadOverworldMiniMapPalettes(
    const std::vector<uint8_t>& rom_data,
    gfx::PaletteGroupMap& palette_groups) {
  auto data = rom_data.data();
  size_t rom_size = rom_data.size();
  for (int i = 0; i < 2; i++) {
    int offset = kOverworldMiniMapPalettes + (i * 256);
    int num_colors = 128;
    if (offset < 0 || offset + (num_colors * 2) > static_cast<int>(rom_size)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Overworld minimap palette %d out of bounds: offset %d, size %zu", i,
          offset, rom_size));
    }
    palette_groups.overworld_mini_map.AddPalette(
        gfx::ReadPaletteFromRom(offset, num_colors, data));
  }
  return absl::OkStatus();
}
}  // namespace palette_group_internal

constexpr std::array<std::pair<absl::string_view, uint32_t>, 15>
    kPaletteGroupAddressMap = {{
        {"ow_main", kOverworldPaletteMain},
        {"ow_aux", kOverworldPaletteAux},
        {"ow_animated", kOverworldPaletteAnimated},
        {"hud", kHudPalettes},
        {"global_sprites", kGlobalSpritesLW},
        {"armors", kArmorPalettes},
        {"swords", kSwordPalettes},
        {"shields", kShieldPalettes},
        {"sprites_aux1", kSpritesPalettesAux1},
        {"sprites_aux2", kSpritesPalettesAux2},
        {"sprites_aux3", kSpritesPalettesAux3},
        {"dungeon_main", kDungeonMainPalettes},
        {"grass", kHardcodedGrassLW},
        {"3d_object", kTriforcePalette},
        {"ow_mini_map", kOverworldMiniMapPalettes},
    }};

constexpr std::array<std::pair<absl::string_view, uint32_t>, 15>
    kPaletteGroupColorCounts = {{
        {"ow_main", 35},
        {"ow_aux", 21},
        {"ow_animated", 7},
        {"hud", 32},
        {"global_sprites", 60},
        {"armors", 15},
        {"swords", 3},
        {"shields", 4},
        {"sprites_aux1", 7},
        {"sprites_aux2", 7},
        {"sprites_aux3", 7},
        {"dungeon_main", 90},
        {"grass", 1},
        {"3d_object", 8},
        {"ow_mini_map", 128},
    }};

template <size_t N>
uint32_t LookupPaletteGroupValue(
    absl::string_view group_name,
    const std::array<std::pair<absl::string_view, uint32_t>, N>& table) {
  for (const auto& [name, value] : table) {
    if (name == group_name) {
      return value;
    }
  }
  throw std::out_of_range(
      absl::StrFormat("Unknown palette group: %s", group_name));
}

uint32_t GetPaletteAddress(const std::string& group_name, size_t palette_index,
                           size_t color_index) {
  // Retrieve the base address and palette width for the palette group.
  const uint32_t base_address =
      LookupPaletteGroupValue(group_name, kPaletteGroupAddressMap);
  const uint32_t colors_per_palette =
      LookupPaletteGroupValue(group_name, kPaletteGroupColorCounts);

  // Calculate the address for thes specified color in the ROM
  uint32_t address = base_address + (palette_index * colors_per_palette * 2) +
                     (color_index * 2);

  return address;
}

/**
 * @brief Read a palette from ROM data
 *
 * SNES ROM stores colors in 15-bit BGR format (2 bytes each):
 * - Byte 0: rrrrrggg (low byte)
 * - Byte 1: 0bbbbbgg (high byte)
 * - Full format: 0bbbbbgggggrrrrr
 *
 * This function:
 * 1. Reads SNES 15-bit colors from ROM
 * 2. Converts to RGB 0-255 range (multiply by 8 to expand 5-bit to 8-bit)
 * 3. Creates SnesColor objects that store all formats
 *
 * IMPORTANT: Transparency is NOT marked here!
 * - The SNES hardware automatically treats color index 0 of each sub-palette as
 * transparent
 * - This is a rendering concern, not a data property
 * - ROM palette data stores actual color values, including at index 0
 * - Transparency is applied later during rendering (in
 * SetPaletteWithTransparent or SDL)
 *
 * @param offset ROM offset to start reading
 * @param num_colors Number of colors to read
 * @param rom Pointer to ROM data
 * @return SnesPalette containing the colors (no transparency flags set)
 */
SnesPalette ReadPaletteFromRom(int offset, int num_colors, const uint8_t* rom) {
  int color_offset = 0;
  std::vector<gfx::SnesColor> colors(num_colors);

  while (color_offset < num_colors) {
    // Bounds check before accessing ROM data
    // Each color is 2 bytes, so we need at least offset + 1 bytes available
    // Note: We can't check full bounds here without ROM size, but we can at least
    // validate the immediate access. Full bounds should be checked by caller.

    // Read SNES 15-bit color (little endian)
    uint16_t snes_color_word = (uint16_t)((rom[offset + 1]) << 8) | rom[offset];

    // Extract RGB components (5-bit each) and expand to 8-bit (0-255)
    snes_color new_color;
    new_color.red = (snes_color_word & 0x1F) * 8;           // Bits 0-4
    new_color.green = ((snes_color_word >> 5) & 0x1F) * 8;  // Bits 5-9
    new_color.blue = ((snes_color_word >> 10) & 0x1F) * 8;  // Bits 10-14

    // Create SnesColor by converting RGB back to SNES format
    // (This ensures all internal representations are consistent)
    colors[color_offset].set_snes(ConvertRgbToSnes(new_color));

    // DO NOT mark as transparent - preserve actual ROM color data!
    // Transparency is handled at render time, not in the data

    color_offset++;
    offset += 2;  // SNES colors are 2 bytes each
  }

  return gfx::SnesPalette(colors);
}

std::array<float, 4> ToFloatArray(const SnesColor& color) {
  std::array<float, 4> colorArray;
  colorArray[0] = color.rgb().x / 255.0f;
  colorArray[1] = color.rgb().y / 255.0f;
  colorArray[2] = color.rgb().z / 255.0f;
  colorArray[3] = color.rgb().w;
  return colorArray;
}

absl::StatusOr<PaletteGroup> CreatePaletteGroupFromColFile(
    std::vector<SnesColor>& palette_rows) {
  PaletteGroup palette_group;
  for (int i = 0; i < palette_rows.size(); i += 8) {
    SnesPalette palette;
    for (int j = 0; j < 8; j++) {
      palette.AddColor(palette_rows[i + j]);
    }
    palette_group.AddPalette(palette);
  }
  return palette_group;
}

/**
 * @brief Create a PaletteGroup by dividing a large palette into sub-palettes
 *
 * Takes a large palette (e.g., 256 colors) and divides it into smaller
 * palettes of num_colors each (typically 8 colors for SNES).
 *
 * IMPORTANT: Does NOT mark colors as transparent!
 * - Color data is preserved as-is from the source palette
 * - Transparency is a rendering concern handled by SetPaletteWithTransparent
 * - The SNES hardware handles color 0 transparency automatically
 *
 * @param palette Source palette to divide
 * @param num_colors Number of colors per sub-palette (default 8)
 * @return PaletteGroup containing the sub-palettes
 */
absl::StatusOr<PaletteGroup> CreatePaletteGroupFromLargePalette(
    SnesPalette& palette, int num_colors) {
  PaletteGroup palette_group;
  for (int i = 0; i < palette.size(); i += num_colors) {
    SnesPalette new_palette;
    if (i + num_colors <= palette.size()) {
      for (int j = 0; j < num_colors; j++) {
        auto color = palette[i + j];
        // DO NOT mark as transparent - preserve actual color data!
        // Transparency is handled at render time, not in the data
        new_palette.AddColor(color);
      }
    }
    palette_group.AddPalette(new_palette);
  }
  return palette_group;
}

using namespace palette_group_internal;

// TODO: Refactor LoadAllPalettes to use group names, move to zelda3 namespace
absl::Status LoadAllPalettes(const std::vector<uint8_t>& rom_data,
                             PaletteGroupMap& groups,
                             const OverworldPaletteLayout& layout) {
  RETURN_IF_ERROR(LoadOverworldPaletteRecords(
      OverworldPaletteKind::kMain, layout, rom_data, groups.overworld_main))
  RETURN_IF_ERROR(LoadOverworldPaletteRecords(
      OverworldPaletteKind::kAuxiliary, layout, rom_data, groups.overworld_aux))
  RETURN_IF_ERROR(LoadOverworldPaletteRecords(OverworldPaletteKind::kAnimated,
                                              layout, rom_data,
                                              groups.overworld_animated))
  RETURN_IF_ERROR(LoadHUDPalettes(rom_data, groups))
  RETURN_IF_ERROR(LoadGlobalSpritePalettes(rom_data, groups))
  RETURN_IF_ERROR(LoadArmorPalettes(rom_data, groups))
  RETURN_IF_ERROR(LoadSwordPalettes(rom_data, groups))
  RETURN_IF_ERROR(LoadShieldPalettes(rom_data, groups))
  RETURN_IF_ERROR(LoadSpriteAux1Palettes(rom_data, groups))
  RETURN_IF_ERROR(LoadSpriteAux2Palettes(rom_data, groups))
  RETURN_IF_ERROR(LoadSpriteAux3Palettes(rom_data, groups))
  RETURN_IF_ERROR(LoadDungeonMainPalettes(rom_data, groups))
  RETURN_IF_ERROR(LoadGrassColors(rom_data, groups))
  RETURN_IF_ERROR(Load3DObjectPalettes(rom_data, groups))
  RETURN_IF_ERROR(LoadOverworldMiniMapPalettes(rom_data, groups))
  return absl::OkStatus();
}

std::unordered_map<uint8_t, gfx::Paletteset> GfxContext::palettesets_;

}  // namespace yaze::gfx
