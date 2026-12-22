#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/compression.h"
#include "hacks/oracle/room_preview_rules.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"

namespace yaze::zelda3 {
namespace {

constexpr std::array<uint8_t, 6> kVanillaPaletteHalfDispatch = {
    0xA6, 0x0F, 0xE0, 0x04, 0xB0, 0xF7};

absl::Status MalformedDescriptorError() {
  return absl::FailedPreconditionError(
      "Unsupported or malformed compiled wall-kit render metadata descriptor");
}

uint16_t ReadLe16(const std::vector<uint8_t>& bytes, size_t offset) {
  return static_cast<uint16_t>(bytes[offset]) |
         (static_cast<uint16_t>(bytes[offset + 1]) << 8);
}

uint32_t ReadLe24(const std::vector<uint8_t>& bytes, size_t offset) {
  return static_cast<uint32_t>(bytes[offset]) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 16);
}

bool MatchesMagic(const std::vector<uint8_t>& bytes, size_t offset,
                  const char (&magic)[5]) {
  return offset + 4 <= bytes.size() &&
         std::memcmp(bytes.data() + offset, magic, 4) == 0;
}

// Validates that a 24-bit SNES LoROM address and byte span stay strictly inside
// one mapped ROM bank ($8000-$FFFF, excluding WRAM banks $7E/$7F) and inside
// the loaded ROM buffer.
bool TryResolveLoRomSpan(const std::vector<uint8_t>& bytes, uint32_t snes_addr,
                         size_t count, WallKitTablePointer* out) {
  const uint8_t bank = static_cast<uint8_t>((snes_addr >> 16) & 0xFF);
  if (bank == 0x7E || bank == 0x7F) {
    return false;
  }
  const uint16_t addr = static_cast<uint16_t>(snes_addr & 0xFFFF);
  if (addr < 0x8000) {
    return false;
  }
  const size_t bank_remaining = 0x10000u - static_cast<size_t>(addr);
  if (count > bank_remaining) {
    return false;
  }
  const size_t pc_addr =
      static_cast<size_t>(bank & 0x7F) * 0x8000u + (addr & 0x7FFFu);
  if (pc_addr > bytes.size() || count > bytes.size() - pc_addr) {
    return false;
  }
  if (out != nullptr) {
    out->snes = snes_addr;
    out->pc = static_cast<uint32_t>(pc_addr);
  }
  return true;
}

bool HasValidTableBounds(const std::vector<uint8_t>& bytes,
                         const WallKitTablePointer& ptr, size_t count) {
  return ptr.pc <= bytes.size() && count <= bytes.size() - ptr.pc;
}

}  // namespace

std::optional<uint32_t> room_preview_rules::CompiledSpillwaySheet(
    const std::vector<uint8_t>& rom) {
  if (MatchesLegacyCompiledSelector(rom))
    return detail::ReadLe24(rom, kSheetEntryPc + 3);

  // Reconstruct the actual call graph. JSR and JMP use their caller's bank.
  // Only relocation operands followed here are excluded from the digest.
  if (rom.size() < 0xDEE79 || rom[0x8979] != 0x22 || rom[0xDEE74] != 0x5C ||
      rom[0xDEE78] != 0xEA)
    return std::nullopt;
  const uint32_t sub1 = detail::ReadLe24(rom, 0x897A);
  const uint32_t wrap = detail::ReadLe24(rom, 0xDEE75);
  size_t sub, carpet, pal, get_style, style, expanded;
  if (!detail::TryLoRomSpan(rom, sub1, 11, &sub) ||
      !detail::TryLoRomSpan(rom,
                            (sub1 & 0xff0000) | detail::ReadLe16(rom, sub + 9),
                            58, &carpet) ||
      !detail::TryLoRomSpan(rom, wrap, 58, &pal) ||
      !detail::TryLoRomSpan(rom,
                            (wrap & 0xff0000) | detail::ReadLe16(rom, pal + 17),
                            98, &get_style) ||
      !detail::TryLoRomSpan(rom, detail::ReadLe24(rom, pal + 20), 24, &style) ||
      !detail::TryLoRomSpan(rom, detail::ReadLe24(rom, pal + 53), 45,
                            &expanded))
    return std::nullopt;

  const std::pair<size_t, size_t> spans[] = {
      {sub, 9},        {carpet, 58},  // Sub1 and D4SpillwayCarpet
      {pal, 17},       {pal + 19, 1}, {pal + 23, 30}, {pal + 56, 2},  // PalWrap
      {get_style, 98}, {style, 24},   {expanded, 45}};
  std::string code;
  for (const auto& [pc, count] : spans)
    code.append(reinterpret_cast<const char*>(rom.data() + pc), count);
  if (core::ComputeSourceArtifactSha256(code) !=
      "86d5be511043e296352233bdd2138eae3ab308cc33717aad4fe5731373e8d3ed")
    return std::nullopt;

  std::optional<uint32_t> stream;
  for (const auto& entry : CompiledRoomSheetTableEntries(rom, 0x37)) {
    if (entry.remap_from != 0x22)
      continue;
    if (stream || !detail::TryLoRomSpan(rom, entry.stream_snes, 1, nullptr))
      return std::nullopt;
    stream = entry.stream_snes;
  }
  return stream;
}

absl::StatusOr<std::optional<DungeonWallKitMetadata>> LoadWallKitMetadata(
    const Rom& rom) {
  const auto& bytes = rom.vector();
  if (bytes.size() < DungeonWallKitMetadata::kDispatchPc + 6) {
    return std::nullopt;
  }

  const size_t dispatch = DungeonWallKitMetadata::kDispatchPc;
  if (bytes[dispatch] != 0x5C) {
    if (std::equal(kVanillaPaletteHalfDispatch.begin(),
                   kVanillaPaletteHalfDispatch.end(),
                   bytes.begin() + dispatch)) {
      return std::nullopt;
    }
    // Uninitialized synthetic ROM images filled with 0x00 or 0xFF do not
    // assert a runtime hook.
    if ((bytes[dispatch] == 0x00 || bytes[dispatch] == 0xFF) &&
        std::all_of(bytes.begin() + dispatch, bytes.begin() + dispatch + 6,
                    [&](uint8_t b) { return b == bytes[dispatch]; })) {
      return std::nullopt;
    }
    return absl::FailedPreconditionError(
        "Unsupported dungeon palette-half dispatch");
  }

  DungeonWallKitMetadata metadata;
  const uint32_t entry_snes = ReadLe24(bytes, dispatch + 1);
  if (!TryResolveLoRomSpan(bytes, entry_snes,
                           DungeonWallKitMetadata::kHeaderBytes,
                           &metadata.hook_entry)) {
    return MalformedDescriptorError();
  }

  const size_t entry_pc = metadata.hook_entry.pc;
  if (bytes[entry_pc] != 0x80 || bytes[entry_pc + 1] != 0x08 ||
      !MatchesMagic(bytes, entry_pc + 2, "WKPM") ||
      bytes[entry_pc + 6] != DungeonWallKitMetadata::kSupportedVersion) {
    return MalformedDescriptorError();
  }
  metadata.version = bytes[entry_pc + 6];

  const uint32_t descriptor_snes = ReadLe24(bytes, entry_pc + 7);
  if (!TryResolveLoRomSpan(bytes, descriptor_snes,
                           DungeonWallKitMetadata::kDescriptorBytes,
                           &metadata.descriptor)) {
    return MalformedDescriptorError();
  }

  const size_t desc_pc = metadata.descriptor.pc;
  if (MatchesMagic(bytes, desc_pc, "WSR1")) {
    metadata.metadata_version = 1;
  } else if (MatchesMagic(bytes, desc_pc, "WSR2")) {
    metadata.metadata_version = 2;
    if (!TryResolveLoRomSpan(bytes, descriptor_snes,
                             DungeonWallKitMetadata::kDescriptorBytesV2,
                             &metadata.descriptor)) {
      return MalformedDescriptorError();
    }
  } else if (MatchesMagic(bytes, desc_pc, "WSR3") ||
             MatchesMagic(bytes, desc_pc, "WSR4")) {
    metadata.metadata_version = MatchesMagic(bytes, desc_pc, "WSR4") ? 4 : 3;
    if (!TryResolveLoRomSpan(bytes, descriptor_snes,
                             DungeonWallKitMetadata::kDescriptorBytesV3,
                             &metadata.descriptor)) {
      return MalformedDescriptorError();
    }
  } else {
    return MalformedDescriptorError();
  }

  metadata.room_count = ReadLe16(bytes, desc_pc + 4);
  metadata.class_count = bytes[desc_pc + 6];
  metadata.profile_count = bytes[desc_pc + 7];
  metadata.kit_row_base = bytes[desc_pc + 8];
  metadata.routed_kits = bytes[desc_pc + 9];

  const auto rooms = ResolveDungeonRoomLayout(bytes);
  if (!rooms.ok())
    return rooms.status();
  // A declared OOSR layout bounds the profile table exactly. Standalone WKPM
  // tables predate OOSR and may cover the supported v2 room table.
  const int room_limit = rooms->is_expanded()
                             ? rooms->room_count
                             : DungeonWallKitMetadata::kMaxRoomCount;
  if (metadata.room_count == 0 || metadata.room_count > room_limit ||
      metadata.class_count == 0 ||
      metadata.class_count > DungeonWallKitMetadata::kMaxClassCount ||
      metadata.profile_count == 0 ||
      metadata.profile_count > DungeonWallKitMetadata::kMaxProfileCount) {
    return MalformedDescriptorError();
  }

  if (metadata.routed_kits > 0 &&
      (static_cast<size_t>(metadata.kit_row_base) >= kNumRoomBlocksets ||
       static_cast<size_t>(metadata.kit_row_base) + metadata.routed_kits >
           kNumRoomBlocksets)) {
    return MalformedDescriptorError();
  }

  const size_t profiles = metadata.profile_count;
  const size_t classes = metadata.class_count;
  const size_t kits = metadata.routed_kits;

  const std::array<size_t, 10> table_lengths = {
      metadata.room_count,
      DungeonWallKitMetadata::kSub1ClassCount,
      DungeonWallKitMetadata::kSub2ClassCount,
      profiles * 2,
      profiles * classes * 2,
      profiles * classes * 2,
      0,  // Validated per active slot span within the data bank.
      profiles,
      profiles,
      kits * DungeonWallKitMetadata::kKitHighMaskBytes,
  };

  std::array<WallKitTablePointer*, 10> targets = {
      &metadata.room_profile,
      &metadata.sub1_class,
      &metadata.sub2_class,
      &metadata.profile_base,
      &metadata.slot_src,
      &metadata.slot_len,
      &metadata.data,
      &metadata.profile_blockset,
      &metadata.profile_palette,
      &metadata.kit_high_palette,
  };

  for (size_t i = 0; i < targets.size(); ++i) {
    const uint32_t snes = ReadLe24(bytes, desc_pc + 10 + i * 3);
    if (!TryResolveLoRomSpan(bytes, snes, table_lengths[i], targets[i])) {
      return MalformedDescriptorError();
    }
  }

  if (metadata.metadata_version >= 2) {
    metadata.row_remap_count = bytes[desc_pc + 40];
    metadata.sync_remap_count = bytes[desc_pc + 41];
    metadata.expanded_palette_count = bytes[desc_pc + 42];

    const std::array<size_t, 4> v2_lengths = {
        profiles,
        static_cast<size_t>(metadata.row_remap_count) *
            DungeonWallKitMetadata::kRowRemapEntryBytes,
        static_cast<size_t>(metadata.sync_remap_count) *
            DungeonWallKitMetadata::kSyncRemapEntryBytes,
        static_cast<size_t>(metadata.expanded_palette_count) *
            DungeonWallKitMetadata::kExpandedPaletteEntryBytes,
    };
    std::array<WallKitTablePointer*, 4> v2_targets = {
        &metadata.profile_sync_style,
        &metadata.row_remap_table,
        &metadata.sync_remap_table,
        &metadata.expanded_palette_table,
    };
    for (size_t i = 0; i < v2_targets.size(); ++i) {
      const uint32_t snes = ReadLe24(bytes, desc_pc + 43 + i * 3);
      if (!TryResolveLoRomSpan(bytes, snes, v2_lengths[i], v2_targets[i])) {
        return MalformedDescriptorError();
      }
    }
  }

  if (metadata.metadata_version >= 3) {
    metadata.sync_stream_count = bytes[desc_pc + 55];
    metadata.door_frame_style_count = bytes[desc_pc + 56];

    const size_t stream_bytes =
        static_cast<size_t>(metadata.sync_stream_count) *
        DungeonWallKitMetadata::kSyncStreamEntryBytes;
    const uint32_t stream_snes = ReadLe24(bytes, desc_pc + 57);
    if (!TryResolveLoRomSpan(bytes, stream_snes, stream_bytes,
                             &metadata.sync_stream_table)) {
      return MalformedDescriptorError();
    }

    const size_t df_bytes =
        static_cast<size_t>(metadata.door_frame_style_count) *
            DungeonWallKitMetadata::kDoorFrameStyleEntryBytes +
        (metadata.door_frame_style_count > 0 ? 1u : 0u);
    const uint32_t df_snes = ReadLe24(bytes, desc_pc + 60);
    if (!TryResolveLoRomSpan(bytes, df_snes, df_bytes,
                             &metadata.door_frame_style_table)) {
      return MalformedDescriptorError();
    }
  }

  return metadata;
}

absl::StatusOr<uint8_t> DungeonWallKitMetadata::EffectiveProfileId(
    const Rom& rom, int room_id) const {
  if (room_id < 0 || room_id >= static_cast<int>(room_count)) {
    return absl::OutOfRangeError("Compiled wall profile room is out of range");
  }
  const auto& bytes = rom.vector();
  if (!HasValidTableBounds(bytes, room_profile, room_count)) {
    return MalformedDescriptorError();
  }
  const uint8_t profile = bytes[room_profile.pc + static_cast<size_t>(room_id)];
  if (profile > profile_count) {
    return MalformedDescriptorError();
  }
  return profile;
}

absl::StatusOr<std::optional<uint8_t>>
DungeonWallKitMetadata::EffectiveBlocksetOverride(const Rom& rom,
                                                  uint8_t profile_id) const {
  if (profile_id == 0) {
    return std::nullopt;
  }
  if (profile_id > profile_count) {
    return MalformedDescriptorError();
  }
  const auto& bytes = rom.vector();
  if (!HasValidTableBounds(bytes, profile_blockset, profile_count)) {
    return MalformedDescriptorError();
  }
  const uint8_t value = bytes[profile_blockset.pc + profile_id - 1];
  if (value == kNoOverride) {
    return std::nullopt;
  }
  if (value >= kNumRoomBlocksets) {
    return MalformedDescriptorError();
  }
  return value;
}

absl::StatusOr<std::optional<uint8_t>>
DungeonWallKitMetadata::EffectivePaletteOverride(const Rom& rom,
                                                 uint8_t profile_id) const {
  if (profile_id == 0) {
    return std::nullopt;
  }
  if (profile_id > profile_count) {
    return MalformedDescriptorError();
  }
  const auto& bytes = rom.vector();
  if (!HasValidTableBounds(bytes, profile_palette, profile_count)) {
    return MalformedDescriptorError();
  }
  const uint8_t value = bytes[profile_palette.pc + profile_id - 1];
  if (value == kNoOverride) {
    return std::nullopt;
  }
  if ((value & 1) != 0 || value > kMaxPaletteOffset) {
    return MalformedDescriptorError();
  }
  return value;
}

absl::StatusOr<uint64_t> DungeonWallKitMetadata::LookupSlot6HighPaletteMask(
    const Rom& rom, uint8_t blockset) const {
  if (routed_kits == 0 || blockset < kit_row_base ||
      blockset >= static_cast<size_t>(kit_row_base) + routed_kits) {
    return uint64_t{0};
  }
  const auto& bytes = rom.vector();
  const size_t total_mask_bytes =
      static_cast<size_t>(routed_kits) * kKitHighMaskBytes;
  if (!HasValidTableBounds(bytes, kit_high_palette, total_mask_bytes)) {
    return MalformedDescriptorError();
  }
  const size_t mask_pc =
      kit_high_palette.pc +
      static_cast<size_t>(blockset - kit_row_base) * kKitHighMaskBytes;
  uint64_t mask = 0;
  for (size_t tile = 0; tile < kKitHighMaskBytes; ++tile) {
    const uint8_t flag = bytes[mask_pc + tile];
    if (flag > 1 || (tile >= kStaticSlot6TileLimit && flag != 0)) {
      return MalformedDescriptorError();
    }
    if (flag != 0) {
      mask |= uint64_t{1} << tile;
    }
  }
  return mask;
}

absl::StatusOr<std::optional<std::vector<uint16_t>>>
DungeonWallKitMetadata::LookupObjectWords(const Rom& rom, uint8_t profile_id,
                                          uint16_t object_id) const {
  if (profile_id == 0) {
    return std::nullopt;
  }
  if (profile_id > profile_count) {
    return MalformedDescriptorError();
  }

  const auto& bytes = rom.vector();
  uint8_t cls = kNoOverride;
  if (object_id < kSub1ClassCount) {
    if (!HasValidTableBounds(bytes, sub1_class, kSub1ClassCount)) {
      return MalformedDescriptorError();
    }
    cls = bytes[sub1_class.pc + object_id];
  } else if (object_id >= 0x100 && object_id < 0x100 + kSub2ClassCount) {
    if (!HasValidTableBounds(bytes, sub2_class, kSub2ClassCount)) {
      return MalformedDescriptorError();
    }
    cls = bytes[sub2_class.pc + (object_id - 0x100)];
  } else {
    return std::nullopt;
  }

  if (cls == kNoOverride) {
    return std::nullopt;
  }
  if (cls >= class_count) {
    return MalformedDescriptorError();
  }

  const size_t profiles = profile_count;
  const size_t classes = class_count;
  if (!HasValidTableBounds(bytes, profile_base, profiles * 2) ||
      !HasValidTableBounds(bytes, slot_src, profiles * classes * 2) ||
      !HasValidTableBounds(bytes, slot_len, profiles * classes * 2)) {
    return MalformedDescriptorError();
  }

  const uint16_t base = ReadLe16(
      bytes, profile_base.pc + static_cast<size_t>(profile_id - 1) * 2);
  if (base != static_cast<uint16_t>((profile_id - 1) * classes * 2)) {
    return MalformedDescriptorError();
  }

  const size_t slot_offset =
      static_cast<size_t>(base) + static_cast<size_t>(cls) * 2;
  const uint16_t last = ReadLe16(bytes, slot_src.pc + slot_offset);
  const uint16_t span = ReadLe16(bytes, slot_len.pc + slot_offset);
  if (last == 0xFFFF && span == 0xFFFF) {
    return std::nullopt;
  }
  if (span > kMaxWordSpanBytes || (span & 1) != 0 || last < span) {
    return MalformedDescriptorError();
  }

  const uint32_t start_offset = static_cast<uint32_t>(last - span);
  const uint32_t data_bank_offset = data.snes & 0xFFFFu;
  if (start_offset > 0xFFFFu - data_bank_offset) {
    return MalformedDescriptorError();
  }
  WallKitTablePointer word_span;
  if (!TryResolveLoRomSpan(bytes, data.snes + start_offset,
                           static_cast<size_t>(span) + 2, &word_span)) {
    return MalformedDescriptorError();
  }

  std::vector<uint16_t> words;
  words.reserve(static_cast<size_t>(span / 2) + 1);
  for (uint16_t offset = 0; offset <= span; offset += 2) {
    words.push_back(ReadLe16(bytes, word_span.pc + offset));
  }
  return words;
}

absl::StatusOr<std::optional<WallKitRoomProfile>>
DungeonWallKitMetadata::ResolveProfile(const Rom& rom, uint8_t profile_id,
                                       std::optional<uint8_t> header_blockset,
                                       std::optional<int> room_id,
                                       bool abyss_world,
                                       bool skip_header_overrides) const {
  if (room_id && (*room_id < 0 || *room_id >= room_count)) {
    return absl::OutOfRangeError("Compiled wall profile room is out of range");
  }
  if (profile_id > profile_count) {
    return MalformedDescriptorError();
  }

  WallKitRoomProfile result;
  result.profile_id = profile_id;
  if (profile_id != 0 && !skip_header_overrides) {
    auto blockset_or = EffectiveBlocksetOverride(rom, profile_id);
    if (!blockset_or.ok()) {
      return blockset_or.status();
    }
    if (blockset_or->has_value()) {
      result.blockset = **blockset_or;
    }

    auto palette_or = EffectivePaletteOverride(rom, profile_id);
    if (!palette_or.ok()) {
      return palette_or.status();
    }
    if (palette_or->has_value()) {
      result.palette = **palette_or;
    }
  }

  const uint8_t effective_blockset =
      result.blockset != kNoOverride ? result.blockset
                                     : header_blockset.value_or(kNoOverride);
  const bool in_kit_row_range =
      routed_kits > 0 && effective_blockset >= kit_row_base &&
      effective_blockset < static_cast<size_t>(kit_row_base) + routed_kits;
  if (in_kit_row_range) {
    auto mask_or = LookupSlot6HighPaletteMask(rom, effective_blockset);
    if (!mask_or.ok()) {
      return mask_or.status();
    }
    result.slot6_high_palette = *mask_or;
  }

  const auto& bytes = rom.vector();
  auto decode_lz2_sheet_stream =
      [&](uint32_t stream_snes,
          std::vector<uint8_t>* out_pixels) -> absl::Status {
    WallKitTablePointer stream_ptr;
    if (!TryResolveLoRomSpan(bytes, stream_snes, 1, &stream_ptr)) {
      return MalformedDescriptorError();
    }
    const size_t bank_end =
        std::min(bytes.size(), static_cast<size_t>(stream_ptr.pc) +
                                   (0x10000u - (stream_snes & 0xFFFFu)));
    auto decoded = gfx::lc_lz2::DecompressExact(bytes.data(), bank_end,
                                                stream_ptr.pc, kSheet8bppBytes,
                                                /*big_endian_copy=*/false);
    if (!decoded.ok() || decoded->data.size() < kSheet3bppBytes) {
      return MalformedDescriptorError();
    }
    *out_pixels = gfx::SnesTo8bppSheet(
        std::span<const uint8_t>(decoded->data.data(), kSheet3bppBytes), 3);
    out_pixels->resize(kSheet8bppBytes, 0);
    return absl::OkStatus();
  };

  auto read_word_table = [&](uint32_t snes_addr, size_t word_count,
                             std::vector<uint16_t>* out_words) -> absl::Status {
    WallKitTablePointer ptr;
    if (!TryResolveLoRomSpan(bytes, snes_addr, word_count * 2, &ptr)) {
      return MalformedDescriptorError();
    }
    out_words->clear();
    out_words->reserve(word_count);
    for (size_t i = 0; i < word_count; ++i) {
      out_words->push_back(ReadLe16(bytes, ptr.pc + i * 2));
    }
    return absl::OkStatus();
  };

  if (metadata_version >= 2) {
    // In Eon Abyss ($7EF3CA == $40), runtime bypasses sync_style, sync remaps,
    // sync streams, expanded palettes, and door-frame overrides while keeping
    // wall words and unguarded row/room sheets.
    if (profile_id != 0 && !abyss_world) {
      if (!HasValidTableBounds(bytes, profile_sync_style, profile_count)) {
        return MalformedDescriptorError();
      }
      result.sync_style = bytes[profile_sync_style.pc + profile_id - 1];
    }

    if (effective_blockset != kNoOverride && row_remap_count > 0) {
      const size_t row_bytes =
          static_cast<size_t>(row_remap_count) * kRowRemapEntryBytes;
      if (!HasValidTableBounds(bytes, row_remap_table, row_bytes)) {
        return MalformedDescriptorError();
      }
      for (size_t i = 0; i < row_remap_count; ++i) {
        const size_t entry_pc = row_remap_table.pc + i * kRowRemapEntryBytes;
        const uint8_t row = bytes[entry_pc];
        const uint8_t remap_from = bytes[entry_pc + 1];
        const uint32_t stream_snes = ReadLe24(bytes, entry_pc + 2);
        if (row != effective_blockset) {
          continue;
        }
        std::vector<uint8_t> pixels;
        const absl::Status status =
            decode_lz2_sheet_stream(stream_snes, &pixels);
        if (!status.ok()) {
          return status;
        }
        result.sheet_overrides[remap_from] = std::move(pixels);
      }
    }

    // In the Abyss, WallSel_RoomSheetTable runs before the $7EF3CA == $40
    // sync_style guard and overrides row remaps; keep Light World unchanged.
    if (abyss_world && room_id.has_value()) {
      for (const auto& entry :
           room_preview_rules::CompiledRoomSheetTableEntries(bytes, *room_id)) {
        std::vector<uint8_t> pixels;
        const absl::Status status =
            decode_lz2_sheet_stream(entry.stream_snes, &pixels);
        if (!status.ok()) {
          return status;
        }
        result.sheet_overrides[entry.remap_from] = std::move(pixels);
      }
    }

    if (result.sync_style != 0 && sync_remap_count > 0) {
      const size_t sync_bytes =
          static_cast<size_t>(sync_remap_count) * kSyncRemapEntryBytes;
      if (!HasValidTableBounds(bytes, sync_remap_table, sync_bytes)) {
        return MalformedDescriptorError();
      }
      for (size_t i = 0; i < sync_remap_count; ++i) {
        const size_t entry_pc = sync_remap_table.pc + i * kSyncRemapEntryBytes;
        const uint8_t entry_sync = bytes[entry_pc];
        if (entry_sync != result.sync_style) {
          continue;
        }
        const uint8_t remap_from = bytes[entry_pc + 1];
        const uint8_t target_sheet = bytes[entry_pc + 2];
        const uint8_t world = bytes[entry_pc + 3];
        if (world >= kMaxWindowWorldCount) {
          return MalformedDescriptorError();
        }
        result.sheet_window_remaps[remap_from] = {target_sheet, world};
      }
    }

    if (result.sync_style != 0 && expanded_palette_count > 0) {
      const size_t pal_table_bytes =
          static_cast<size_t>(expanded_palette_count) *
          kExpandedPaletteEntryBytes;
      if (!HasValidTableBounds(bytes, expanded_palette_table,
                               pal_table_bytes)) {
        return MalformedDescriptorError();
      }
      for (size_t i = 0; i < expanded_palette_count; ++i) {
        const size_t entry_pc =
            expanded_palette_table.pc + i * kExpandedPaletteEntryBytes;
        if (bytes[entry_pc] != result.sync_style) {
          continue;
        }
        const uint32_t pal_snes = ReadLe24(bytes, entry_pc + 1);
        const absl::Status status =
            read_word_table(pal_snes, kExpandedPaletteWordCount,
                            &result.expanded_palette_words);
        if (!status.ok()) {
          return status;
        }
        break;
      }
    }
  }

  if (metadata_version >= 3 && result.sync_style != 0) {
    if (sync_stream_count > 0) {
      const size_t stream_bytes =
          static_cast<size_t>(sync_stream_count) * kSyncStreamEntryBytes;
      if (!HasValidTableBounds(bytes, sync_stream_table, stream_bytes)) {
        return MalformedDescriptorError();
      }
      for (size_t i = 0; i < sync_stream_count; ++i) {
        const size_t entry_pc =
            sync_stream_table.pc + i * kSyncStreamEntryBytes;
        if (bytes[entry_pc] != result.sync_style) {
          continue;
        }
        const uint8_t remap_from = bytes[entry_pc + 1];
        const uint32_t stream_snes = ReadLe24(bytes, entry_pc + 2);
        std::vector<uint8_t> pixels;
        const absl::Status status =
            decode_lz2_sheet_stream(stream_snes, &pixels);
        if (!status.ok()) {
          return status;
        }
        result.sheet_overrides[remap_from] = std::move(pixels);
      }
    }

    if (door_frame_style_count > 0) {
      const size_t df_bytes = static_cast<size_t>(door_frame_style_count) *
                                  kDoorFrameStyleEntryBytes +
                              1u;
      if (!HasValidTableBounds(bytes, door_frame_style_table, df_bytes)) {
        return MalformedDescriptorError();
      }
      const size_t terminator = door_frame_style_table.pc + df_bytes - 1;
      if (bytes[terminator] != 0)
        return MalformedDescriptorError();
      std::array<bool, 256> apron_styles{};
      size_t extension_bytes = df_bytes;
      if (MatchesMagic(bytes, terminator + 1, "APR1")) {
        if (!TryResolveLoRomSpan(bytes, door_frame_style_table.snes,
                                 df_bytes + 5, nullptr))
          return MalformedDescriptorError();
        size_t count = bytes[terminator + 5];
        if (count > door_frame_style_count ||
            !TryResolveLoRomSpan(bytes, door_frame_style_table.snes,
                                 df_bytes + 5 + count, nullptr))
          return MalformedDescriptorError();
        for (size_t j = 0; j < count; ++j) {
          uint8_t style = bytes[terminator + 6 + j];
          if (!style || apron_styles[style])
            return MalformedDescriptorError();
          bool has_frame = false;
          for (size_t n = 0; n < door_frame_style_count; ++n) {
            size_t entry_pc =
                door_frame_style_table.pc + n * kDoorFrameStyleEntryBytes;
            if (bytes[entry_pc] == style && ReadLe24(bytes, entry_pc + 4))
              has_frame = true;
          }
          if (!has_frame)
            return MalformedDescriptorError();
          apron_styles[style] = true;
        }
        extension_bytes += 5 + count;
      }
      bool native_grand_exit = false;
      if (metadata_version >= 4) {
        if (!TryResolveLoRomSpan(bytes, door_frame_style_table.snes,
                                 extension_bytes + 3, nullptr)) {
          return MalformedDescriptorError();
        }
        const uint32_t native_snes =
            ReadLe24(bytes, door_frame_style_table.pc + extension_bytes);
        WallKitTablePointer native_table;
        if (!TryResolveLoRomSpan(bytes, native_snes, 6, &native_table) ||
            !MatchesMagic(bytes, native_table.pc, "NGX1")) {
          return MalformedDescriptorError();
        }
        const size_t count = ReadLe16(bytes, native_table.pc + 4);
        if (count > room_count ||
            !TryResolveLoRomSpan(bytes, native_snes, 6 + count * 2, nullptr)) {
          return MalformedDescriptorError();
        }
        std::vector<bool> seen(room_count, false);
        for (size_t i = 0; i < count; ++i) {
          const uint16_t native_room =
              ReadLe16(bytes, native_table.pc + 6 + i * 2);
          if (native_room >= room_count || seen[native_room]) {
            return MalformedDescriptorError();
          }
          seen[native_room] = true;
          native_grand_exit |= room_id.has_value() && native_room == *room_id;
        }
      }
      for (size_t i = 0; i < door_frame_style_count; ++i) {
        const size_t entry_pc =
            door_frame_style_table.pc + i * kDoorFrameStyleEntryBytes;
        if (bytes[entry_pc] != result.sync_style) {
          continue;
        }
        DoorFramePatternSet patterns;
        const uint32_t lookup_snes = ReadLe24(bytes, entry_pc + 1);
        const uint32_t grand_exit_snes = ReadLe24(bytes, entry_pc + 4);
        const uint32_t stair_up_snes = ReadLe24(bytes, entry_pc + 7);
        const uint32_t stair_down_snes = ReadLe24(bytes, entry_pc + 10);

        if (lookup_snes != 0) {
          const uint32_t bank_base = lookup_snes & 0xFF0000u;
          bool terminated = false;
          for (size_t e = 0; e < kMaxDoorPatternLookupEntries; ++e) {
            const uint32_t rec_snes =
                lookup_snes + static_cast<uint32_t>(e * 4);
            WallKitTablePointer term_ptr;
            if (!TryResolveLoRomSpan(bytes, rec_snes, 2, &term_ptr)) {
              return MalformedDescriptorError();
            }
            const uint16_t vanilla_off = ReadLe16(bytes, term_ptr.pc);
            if (vanilla_off == 0xFFFF) {
              terminated = true;
              break;
            }
            WallKitTablePointer rec_ptr;
            if (!TryResolveLoRomSpan(bytes, rec_snes, 4, &rec_ptr)) {
              return MalformedDescriptorError();
            }
            const uint16_t pat_off = ReadLe16(bytes, rec_ptr.pc + 2);
            std::vector<uint16_t> words;
            const absl::Status status =
                read_word_table(bank_base | pat_off, kDoorPatternWords, &words);
            if (!status.ok()) {
              return status;
            }
            patterns.door_patterns[vanilla_off] = std::move(words);
          }
          if (!terminated) {
            return MalformedDescriptorError();
          }
        }
        if (grand_exit_snes != 0) {
          // The ABI pointer still addresses the six lower rows.
          const size_t apron_words = apron_styles[result.sync_style] ? 20u : 0u;
          if ((grand_exit_snes & 0xFFFFu) < 0x8000u + 2u * apron_words)
            return MalformedDescriptorError();
          const absl::Status status = read_word_table(
              grand_exit_snes - 2u * apron_words,
              kGrandExitPatternWords + apron_words, &patterns.grand_exit_s);
          if (!status.ok()) {
            return status;
          }
        }
        if (stair_up_snes != 0) {
          const absl::Status status = read_word_table(
              stair_up_snes, kStairPatternWords, &patterns.stair_up_n);
          if (!status.ok()) {
            return status;
          }
        }
        if (stair_down_snes != 0) {
          const absl::Status status = read_word_table(
              stair_down_snes, kStairPatternWords, &patterns.stair_down_n);
          if (!status.ok()) {
            return status;
          }
        }
        if (native_grand_exit) {
          patterns.grand_exit_s.clear();
        }
        if (!patterns.empty()) {
          result.door_frames = std::move(patterns);
        }
        break;
      }
    }
  }

  if (profile_id == 0) {
    if (in_kit_row_range || !result.sheet_overrides.empty() ||
        result.door_frames.has_value()) {
      return result;
    }
    return std::nullopt;
  }

  const size_t profiles = profile_count;
  const size_t classes = class_count;
  if (!HasValidTableBounds(bytes, profile_base, profiles * 2)) {
    return MalformedDescriptorError();
  }
  const uint16_t base = ReadLe16(
      bytes, profile_base.pc + static_cast<size_t>(profile_id - 1) * 2);
  if (base != static_cast<uint16_t>((profile_id - 1) * classes * 2)) {
    return MalformedDescriptorError();
  }

  for (uint16_t object_id = 0; object_id < 0x100 + kSub2ClassCount;
       ++object_id) {
    if (object_id >= kSub1ClassCount && object_id < 0x100) {
      continue;
    }
    auto words_or = LookupObjectWords(rom, profile_id, object_id);
    if (!words_or.ok()) {
      return words_or.status();
    }
    if (words_or->has_value()) {
      result.class_words.emplace(object_id, std::move(**words_or));
    }
  }

  if (room_id && metadata_version == 3 &&
      room_preview_rules::MatchesProfile(*room_id, result)) {
    const auto stream = room_preview_rules::CompiledSpillwaySheet(bytes);
    if (!stream)
      return result;
    std::vector<uint8_t> pixels;
    const auto status = decode_lz2_sheet_stream(*stream, &pixels);
    if (!status.ok())
      return status;
    room_preview_rules::AttachVerifiedSheet(std::move(pixels), result);
  }
  return result;
}

absl::StatusOr<std::optional<WallKitRoomProfile>>
DungeonWallKitMetadata::ResolveRoom(const Rom& rom, int room_id,
                                    std::optional<uint8_t> header_blockset,
                                    bool abyss_world) const {
  auto profile_or = EffectiveProfileId(rom, room_id);
  if (!profile_or.ok()) {
    return profile_or.status();
  }
  return ResolveProfile(rom, *profile_or, header_blockset, room_id,
                        abyss_world);
}

}  // namespace yaze::zelda3
