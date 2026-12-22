#include "zelda3/game_data.h"
#include "rom/planned_writes.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/sprite/sprite_requirements.h"

#include "absl/strings/str_format.h"
#include "app/gfx/util/compression.h"
#include "core/rom_settings.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/palette_constants.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>

#ifdef __EMSCRIPTEN__
#include "app/platform/wasm/wasm_loading_manager.h"
#endif

namespace yaze {
namespace zelda3 {

namespace {

constexpr uint32_t kUncompressedSheetSize = 0x0800;
// constexpr uint32_t kTile16Ptr = 0x78000;

// Helper to get address from bytes
uint32_t AddressFromBytes(uint8_t bank, uint8_t high, uint8_t low) {
  return (bank << 16) | (high << 8) | low;
}

// Helper to convert SNES to PC address
uint32_t SnesToPc(uint32_t snes_addr) {
  return (snes_addr & 0x7FFF) | ((snes_addr & 0x7F0000) >> 1);
}

struct PaletteSlice {
  size_t offset = 0;
  int length = 0;
  bool valid = false;
};

PaletteSlice GetDefaultPaletteSlice(const gfx::SnesPalette& palette) {
  const int palette_size = static_cast<int>(palette.size());
  if (palette_size <= 0) {
    return {};
  }

  const bool has_explicit_transparent =
      palette_size >= 16 && (palette_size % 16 == 0);
  PaletteSlice slice;
  slice.offset = has_explicit_transparent ? 1 : 0;
  slice.length = has_explicit_transparent ? 15 : std::min(palette_size, 15);
  slice.valid =
      slice.length > 0 &&
      (slice.offset + static_cast<size_t>(slice.length) <= palette.size());

  if (!slice.valid) {
    slice.offset = 0;
    slice.length = std::min(palette_size, 15);
    slice.valid =
        slice.length > 0 &&
        (slice.offset + static_cast<size_t>(slice.length) <= palette.size());
  }

  return slice;
}

void ApplyDefaultPalette(gfx::Bitmap& bitmap, const gfx::SnesPalette& palette) {
  auto slice = GetDefaultPaletteSlice(palette);
  if (!slice.valid) {
    return;
  }
  bitmap.SetPaletteWithTransparent(palette, slice.offset, slice.length);
}

// Helper to convert PC to SNES address
// uint32_t PcToSnes(uint32_t pc_addr) {
//   return ((pc_addr & 0x7FFF) | 0x8000) | ((pc_addr & 0x3F8000) << 1);
// }

// ============================================================================
// Graphics Address Resolution
// ============================================================================

/// Resolves a graphics sheet index to its PC (file) offset in the ROM.
///
/// ALTTP stores graphics sheet addresses using three separate pointer tables,
/// where each table contains one byte of the 24-bit SNES address:
/// - ptr1 table: Bank byte of address (bits 16-23)
/// - ptr2 table: High byte of address (bits 8-15)
/// - ptr3 table: Low byte of address (bits 0-7)
///
/// For US ROMs, these tables are located at:
/// - kOverworldGfxPtr1 = 0x4F80 (bank bytes)
/// - kOverworldGfxPtr2 = 0x505F (high bytes)
/// - kOverworldGfxPtr3 = 0x513E (low bytes)
///
/// Example for sheet index 0:
///   SNES addr = (data[0x4F80] << 16) | (data[0x505F] << 8) | data[0x513E]
///   PC offset = SnesToPc(SNES addr)
///
/// @param data      Pointer to ROM data buffer
/// @param addr      Graphics sheet index (0-222)
/// @param ptr1      Offset of bank-byte pointer table in ROM
/// @param ptr2      Offset of high-byte pointer table in ROM
/// @param ptr3      Offset of low-byte pointer table in ROM
/// @param rom_size  ROM size for bounds checking
/// @return          PC offset where graphics data begins, or rom_size if OOB
///
}  // namespace

/// @warning Callers must verify the returned offset is within ROM bounds
///          before attempting to read or decompress data at that location.
uint32_t GetGraphicsAddress(const uint8_t* data, uint8_t addr, uint32_t ptr1,
                            uint32_t ptr2, uint32_t ptr3, size_t rom_size) {
  if (ptr1 > UINT32_MAX - addr || ptr1 + addr >= rom_size ||
      ptr2 > UINT32_MAX - addr || ptr2 + addr >= rom_size ||
      ptr3 > UINT32_MAX - addr || ptr3 + addr >= rom_size) {
    return static_cast<uint32_t>(rom_size);
  }
  return SnesToPc(AddressFromBytes(data[ptr1 + addr], data[ptr2 + addr],
                                   data[ptr3 + addr]));
}

namespace {

// The bank $23 arrays as data, for project ROMs the reader hook is not
// assembled into. No manifest or ROM hash: the project ROM changes on every
// write, so validity comes from the rows themselves.
std::optional<GfxSheetPointerTable> DetectBank23TableInRomData(const Rom& rom,
                                                               uint32_t ptr1,
                                                               uint32_t ptr2,
                                                               uint32_t ptr3) {
  const auto& data = rom.vector();
  const uint32_t bank = SnesToPc(kOracleSheetBankArraySnes);
  const uint32_t high = SnesToPc(kOracleSheetHighArraySnes);
  const uint32_t low = SnesToPc(kOracleSheetLowArraySnes);
  for (uint32_t array : {bank, high, low}) {
    if (static_cast<size_t>(array) + kMaxGfxSheets > data.size()) {
      return std::nullopt;
    }
  }
  for (uint32_t array : {ptr1, ptr2, ptr3}) {
    if (static_cast<size_t>(array) + kLegacyNumGfxSheets > data.size()) {
      return std::nullopt;
    }
  }
  for (uint32_t i = 0; i < kLegacyNumGfxSheets; ++i) {
    if (data[bank + i] != data[ptr1 + i] || data[high + i] != data[ptr2 + i] ||
        data[low + i] != data[ptr3 + i]) {
      return std::nullopt;
    }
  }
  for (uint32_t i = kLegacyNumGfxSheets; i < kNumGfxSheets; ++i) {
    const uint32_t snes = static_cast<uint32_t>(data[bank + i]) << 16 |
                          static_cast<uint32_t>(data[high + i]) << 8 |
                          data[low + i];
    if (snes == 0x000000 || snes == 0xFFFFFF) {
      continue;  // Unclaimed row.
    }
    const uint8_t snes_bank = static_cast<uint8_t>(snes >> 16);
    if ((snes & 0xFFFF) < 0x8000 || snes_bank == 0x7E || snes_bank == 0x7F) {
      return std::nullopt;
    }
    const uint32_t pc = SnesToPc(snes);
    if (pc >= data.size()) {
      return std::nullopt;
    }
    if (!gfx::lc_lz2::DecompressExact(data.data(), data.size(), pc,
                                      /*max_output=*/0x8000,
                                      /*big_endian_copy=*/false)
             .ok()) {
      LOG_WARN("Graphics",
               "Skipping undecodable bank $23 sheet 0x%02X at $%06X "
               "(PC 0x%06X)",
               i, snes, pc);
      continue;
    }
  }
  GfxSheetPointerTable table;
  table.bank_pc = bank;
  table.high_pc = high;
  table.low_pc = low;
  table.count = kNumGfxSheets;
  table.expanded_from_rom_data = true;
  return table;
}

}  // namespace

GfxSheetPointerTable ResolveGfxSheetPointerTable(const Rom& rom, uint32_t ptr1,
                                                 uint32_t ptr2, uint32_t ptr3) {
  GfxSheetPointerTable vanilla;
  vanilla.bank_pc = ptr1;
  vanilla.high_pc = ptr2;
  vanilla.low_pc = ptr3;
  auto no_hook = [&] {
    return DetectBank23TableInRomData(rom, ptr1, ptr2, ptr3).value_or(vanilla);
  };

  const auto& data = rom.vector();
  auto long_at = [&](size_t pc) {
    return static_cast<uint32_t>(data[pc]) |
           static_cast<uint32_t>(data[pc + 1]) << 8 |
           static_cast<uint32_t>(data[pc + 2]) << 16;
  };
  const uint32_t site = SnesToPc(kOracleSheetReaderSnes);
  if (site + 4 > data.size() || data[site] != 0x22) {  // JSL long
    return no_hook();
  }

  // GfxSheet_GetPtr_BgCA: PHP; SEP #$30; PHX; REP #$10; TYX; then
  // LDA.l Low,X : STA $C8; LDA.l High,X : STA $C9; LDA.l Bank,X : STA $CA.
  static constexpr uint8_t kPrologue[] = {0x08, 0xE2, 0x30, 0xDA,
                                          0xC2, 0x10, 0xBB};
  static constexpr uint8_t kStores[] = {0xC8, 0xC9, 0xCA};
  const uint32_t helper = SnesToPc(long_at(site + 1));
  const size_t helper_end =
      static_cast<size_t>(helper) + sizeof(kPrologue) + 3 * 6;
  if (helper_end > data.size() ||
      !std::equal(std::begin(kPrologue), std::end(kPrologue),
                  data.begin() + helper)) {
    return no_hook();
  }
  uint32_t arrays[3];
  for (int i = 0; i < 3; ++i) {
    const size_t op = helper + sizeof(kPrologue) + i * 6;
    if (data[op] != 0xBF || data[op + 4] != 0x85 ||
        data[op + 5] != kStores[i]) {
      return no_hook();
    }
    arrays[i] = SnesToPc(long_at(op + 1));
    if (static_cast<size_t>(arrays[i]) + kMaxGfxSheets > data.size()) {
      return no_hook();
    }
  }

  GfxSheetPointerTable oracle;
  oracle.low_pc = arrays[0];
  oracle.high_pc = arrays[1];
  oracle.bank_pc = arrays[2];
  // Row $FF is the default-sheet sentinel, never a stored sheet.
  oracle.count = kNumGfxSheets;
  oracle.oracle_expanded = true;
  return oracle;
}

absl::Status LoadGameData(Rom& rom, GameData& data,
                          const LoadOptions& options) {
  using gfx::palette_group_internal::OverworldPaletteKind;
  using gfx::palette_group_internal::OverworldPaletteLayout;
  auto palette_layout = options.overworld_palette_layout
                            ? options.overworld_palette_layout
                            : data.overworld_palette_layout;
  if (!palette_layout) {
    // Compatibility adapter at load only; all later reads/writes use the
    // captured session value, never the current process-wide project.
    ASSIGN_OR_RETURN(
        palette_layout,
        OverworldPaletteLayout::FromOverrides(
            core::RomSettings::Get().address_overrides(), rom.size()));
  }
  if (options.load_palettes || palette_layout->has_any_extension()) {
    for (auto kind :
         {OverworldPaletteKind::kMain, OverworldPaletteKind::kAuxiliary,
          OverworldPaletteKind::kAnimated}) {
      for (int i = 0; i < palette_layout->RecordCount(kind); ++i) {
        RETURN_IF_ERROR(palette_layout->Resolve(kind, i, rom.size()).status());
      }
    }
  }
  // Refuse stale/dirty explicit layouts before touching live pixels or models.
  const auto layout = options.gfx_sheet_layout ? options.gfx_sheet_layout
                                               : data.gfx_sheet_layout;
  if (layout) {
    RETURN_IF_ERROR(ValidateResolvedGfxSheetLayout(rom, *layout));
  }
  if (layout && palette_layout->has_any_extension()) {
    struct ExtSpanCheck {
      OverworldPaletteKind kind;
      int base_count;
      uint32_t byte_size;
      const char* label;
    };
    const ExtSpanCheck kExtChecks[] = {
        {OverworldPaletteKind::kMain,
         PaletteMetadata::kOverworldMain.palette_count, 16 * 70, "Main"},
        {OverworldPaletteKind::kAuxiliary,
         PaletteMetadata::kOverworldAux.palette_count, 32 * 42, "Auxiliary"},
        {OverworldPaletteKind::kAnimated,
         PaletteMetadata::kOverworldAnimated.palette_count, 16 * 14,
         "Animated"},
    };
    for (const auto& ext : kExtChecks) {
      if (!palette_layout->has_extension(ext.kind)) {
        continue;
      }
      ASSIGN_OR_RETURN(
          const auto first,
          palette_layout->Resolve(ext.kind, ext.base_count, rom.size()));
      const uint64_t end =
          static_cast<uint64_t>(first.pc_address()) + ext.byte_size;
      for (const uint32_t table :
           {layout->tables.bank, layout->tables.high, layout->tables.low}) {
        if (first.pc_address() <
                static_cast<uint64_t>(table) + layout->physical_table_rows &&
            table < end) {
          return absl::FailedPreconditionError(absl::StrFormat(
              "%s palette storage overlaps a bound graphics pointer table",
              ext.label));
        }
      }
    }
  }
  const auto source = options.gfx_sheet_source;
  if (source)
    RETURN_IF_ERROR(source->CheckDisk());
  const bool staged_graphics = source.has_value() ||
                               (layout && layout->explicit_layout) ||
                               palette_layout->has_any_extension();
  auto load = [&](GameData& target) -> absl::Status {
    target.Clear();
    target.set_rom(&rom);
    target.gfx_sheet_layout = layout;
    target.gfx_sheet_source = source;
    target.project_direct_c9_row = options.project_direct_c9_row;
    target.overworld_palette_layout = palette_layout;

    if (options.populate_metadata) {
      RETURN_IF_ERROR(LoadMetadata(rom, target));
    }

    if (options.load_palettes) {
      RETURN_IF_ERROR(LoadPalettes(rom, target));
    }

    if (options.load_gfx_groups) {
      RETURN_IF_ERROR(LoadGfxGroups(rom, target));
    }

    // Preserve legacy load order. Explicit loads materialize surfaces only
    // after every fallible non-graphics table load has succeeded below.
    if (options.load_graphics && !staged_graphics) {
      RETURN_IF_ERROR(LoadGraphics(rom, target));
    }

    // An identity-bound read-only load must preserve the validated ROM body.
    if (options.expand_rom && !staged_graphics) {
      if (rom.size() < 1048576 * 2) {
        rom.Expand(1048576 * 2);
      }
    }

    // Custom pit handlers may be opaque to the editor. The table loader
    // clears membership and disables writes for those handlers. Keep other
    // surfaces usable, but still reject a broken pointer or truncated data.
    const auto pits =
        PitDamageTable::LoadFromRom(&rom, &target.pit_damage_table);
    if (!pits.ok() && !(absl::IsFailedPrecondition(pits) &&
                        target.pit_damage_table.source_format() ==
                            PitDamageTableFormat::kUnknown))
      return pits;

    target.room_default_entrances = ComputeRoomDefaultEntrances(rom);

    if (options.load_graphics && staged_graphics) {
      RETURN_IF_ERROR(LoadGraphics(rom, target));
    }
    return absl::OkStatus();
  };
  if (staged_graphics) {
    // Do not copy live bitmaps/resources merely to validate a replacement.
    // Clear() retains these metadata/group fields, so seed only those fields.
    auto staged = std::make_unique<GameData>(&rom);
    staged->version = data.version;
    staged->title = data.title;
    staged->main_blockset_ids = data.main_blockset_ids;
    staged->room_blockset_ids = data.room_blockset_ids;
    staged->spriteset_ids = data.spriteset_ids;
    staged->paletteset_ids = data.paletteset_ids;
    RETURN_IF_ERROR(load(*staged));
    // Independent resources are retained by Clear(); move them only after
    // every requested load succeeds, leaving failure paths fully untouched.
    staged->link_graphics = std::move(data.link_graphics);
    staged->font_graphics = std::move(data.font_graphics);
    data = std::move(*staged);
    return absl::OkStatus();
  }
  return load(data);
}

absl::Status SaveGameData(Rom& rom, GameData& data) {
  if (rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()))
    return SaveNativeOverworldPalettes(
        rom, data, core::FeatureFlags::get().kSaveGfxGroups,
        core::FeatureFlags::get().kSaveAllPalettes);
  if (core::FeatureFlags::get().kSaveAllPalettes) {
    const auto layout = data.overworld_palette_layout.value_or(
        gfx::palette_group_internal::OverworldPaletteLayout::Legacy());
    std::vector<std::pair<uint32_t, gfx::SnesColor*>> writes;
    // Resolve every dirty color before the first write. In particular, an
    // unbound extension must never spill into adjacent legacy palettes.
    RETURN_IF_ERROR(data.palette_groups.for_each(
        [&](gfx::PaletteGroup& group) -> absl::Status {
          for (size_t i = 0; i < group.size(); ++i) {
            auto* palette = group.mutable_palette(i);
            for (size_t j = 0; j < palette->size(); ++j) {
              auto& color = (*palette)[j];
              if (color.is_modified()) {
                ASSIGN_OR_RETURN(
                    const auto pc,
                    gfx::palette_group_internal::ResolvePaletteColorAddress(
                        layout, group.name(), i, j, rom.size()));
                writes.emplace_back(pc, &color);
              }
            }
          }
          return absl::OkStatus();
        }));
    for (const auto& [pc, color] : writes) {
      // SnesColor already owns the exact BGR555 word. Rom::WriteColor uses
      // a different legacy conversion and does not preserve this value.
      RETURN_IF_ERROR(rom.WriteWord(pc, color->snes()));
    }
    for (const auto& [pc, color] : writes) {
      color->set_modified(false);
    }
  }

  if (core::FeatureFlags::get().kSaveGfxGroups) {
    RETURN_IF_ERROR(SaveGfxGroups(rom, data));
  }

  // Graphics sheets are saved by GraphicsEditor::Save via WriteGfxSheet.
  return absl::OkStatus();
}

absl::Status LoadMetadata(const Rom& rom, GameData& data) {
  constexpr uint32_t kTitleStringOffset = 0x7FC0;
  constexpr uint32_t kTitleStringLength = 20;

  if (rom.size() < kTitleStringOffset + kTitleStringLength) {
    return absl::OutOfRangeError("ROM too small for metadata");
  }

  // Check version byte at offset + 0x19 (0x7FD9)
  if (kTitleStringOffset + 0x19 < rom.size()) {
    // Access directly via data() since ReadByte is non-const
    uint8_t version_byte = rom.data()[kTitleStringOffset + 0x19];
    data.version =
        (version_byte == 0) ? zelda3_version::JP : zelda3_version::US;
  }

  auto title_bytes = rom.ReadByteVector(kTitleStringOffset, kTitleStringLength);
  if (title_bytes.ok()) {
    data.title.assign(title_bytes->begin(), title_bytes->end());
  }

  return absl::OkStatus();
}

absl::Status LoadPalettes(const Rom& rom, GameData& data) {
  // Create a vector from rom data for palette loading
  const std::vector<uint8_t>& rom_vec = rom.vector();
  RETURN_IF_ERROR(gfx::LoadAllPalettes(
      rom_vec, data.palette_groups,
      data.overworld_palette_layout.value_or(
          gfx::palette_group_internal::OverworldPaletteLayout::Legacy())));
  if (rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout())) {
    // ReadPaletteFromRom initializes with set_snes(), which marks colors
    // modified. Loading the session is not a user edit or write request.
    for (const char* name : gfx::kPaletteGroupAddressesKeys) {
      auto* group = data.palette_groups.get_group(name);
      for (int palette = 0; palette < group->size(); ++palette)
        for (auto& color : *group->mutable_palette(palette))
          color.set_modified(false);
    }
  }
  return absl::OkStatus();
}

absl::Status LoadGfxGroups(Rom& rom, GameData& data) {
  data.gfx_groups_loaded = false;
  data.saved_spriteset_ids.reset();
  data.gfx_main_group_address = 0;
  if (kVersionConstantsMap.find(data.version) == kVersionConstantsMap.end()) {
    return absl::FailedPreconditionError("Unsupported ROM version");
  }

  auto version_constants = kVersionConstantsMap.at(data.version);

  // Load Main Blocksets
  ASSIGN_OR_RETURN(auto main_ptr, rom.ReadWord(kGfxGroupsPointer));
  const uint32_t main_pc = SnesToPc(main_ptr);
  for (uint32_t i = 0; i < kNumMainBlocksets; i++) {
    for (int j = 0; j < 8; j++) {
      ASSIGN_OR_RETURN(data.main_blockset_ids[i][j],
                       rom.ReadByte(main_pc + (i * 8) + j));
    }
  }

  // Load Room Blocksets
  for (uint32_t i = 0; i < kNumRoomBlocksets; i++) {
    for (int j = 0; j < 4; j++) {
      ASSIGN_OR_RETURN(data.room_blockset_ids[i][j],
                       rom.ReadByte(kEntranceGfxGroup + (i * 4) + j));
    }
  }

  // Load Sprite Blocksets
  for (uint32_t i = 0; i < kNumSpritesets; i++) {
    for (int j = 0; j < 4; j++) {
      ASSIGN_OR_RETURN(
          data.spriteset_ids[i][j],
          rom.ReadByte(version_constants.kSpriteBlocksetPointer + (i * 4) + j));
    }
  }

  // Load Palette Sets
  for (uint32_t i = 0; i < kNumPalettesets; i++) {
    for (int j = 0; j < 4; j++) {
      ASSIGN_OR_RETURN(
          data.paletteset_ids[i][j],
          rom.ReadByte(version_constants.kDungeonPalettesGroups + (i * 4) + j));
    }
  }

  data.gfx_main_group_address = main_pc;
  data.saved_spriteset_ids = data.spriteset_ids;
  data.gfx_groups_loaded = true;
  return absl::OkStatus();
}

namespace {

struct GfxGroupTableAddresses {
  uint32_t main = 0;
  uint32_t room = 0;
  uint32_t sprite = 0;
  uint32_t palette = 0;
};

absl::StatusOr<GfxGroupTableAddresses> ResolveGfxGroupTables(
    const Rom& rom, const GameData& data) {
  const auto version = kVersionConstantsMap.find(data.version);
  if (version == kVersionConstantsMap.end() ||
      version->second.kSpriteBlocksetPointer == 0) {
    return absl::FailedPreconditionError(
        "Gfx group tables are unknown for this ROM version");
  }
  if (kGfxGroupsPointer + 1 >= rom.size()) {
    return absl::OutOfRangeError("Main blockset pointer is past the ROM end");
  }
  GfxGroupTableAddresses tables;
  tables.main = SnesToPc(rom.data()[kGfxGroupsPointer] |
                         (rom.data()[kGfxGroupsPointer + 1] << 8));
  tables.room = kEntranceGfxGroup;
  tables.sprite = version->second.kSpriteBlocksetPointer;
  tables.palette = version->second.kDungeonPalettesGroups;
  const std::pair<uint32_t, size_t> extents[] = {
      {tables.main, kNumMainBlocksets * 8},
      {tables.room, kNumRoomBlocksets * 4},
      {tables.sprite, kNumSpritesets * 4},
      {tables.palette, kNumPalettesets * 4}};
  for (const auto& [pc, size] : extents) {
    if (static_cast<size_t>(pc) + size > rom.size()) {
      return absl::OutOfRangeError(
          absl::StrFormat("Gfx group table at 0x%06X is past the ROM end", pc));
    }
  }
  return tables;
}

// Calls visit(pc, wanted, flag) for every byte of the four tables.
template <typename Visit>
void ForEachGfxGroupByte(const GfxGroupTableAddresses& tables,
                         const GameData& data, Visit visit) {
  for (uint32_t i = 0; i < kNumMainBlocksets; ++i) {
    for (int j = 0; j < 8; ++j) {
      visit(tables.main + i * 8 + j, data.main_blockset_ids[i][j], 0);
    }
  }
  for (uint32_t i = 0; i < kNumRoomBlocksets; ++i) {
    for (int j = 0; j < 4; ++j) {
      visit(tables.room + i * 4 + j, data.room_blockset_ids[i][j], 1);
    }
  }
  for (uint32_t i = 0; i < kNumSpritesets; ++i) {
    for (int j = 0; j < 4; ++j) {
      visit(tables.sprite + i * 4 + j, data.spriteset_ids[i][j], 2);
    }
  }
  for (uint32_t i = 0; i < kNumPalettesets; ++i) {
    for (int j = 0; j < 4; ++j) {
      visit(tables.palette + i * 4 + j, data.paletteset_ids[i][j], 3);
    }
  }
}

}  // namespace

absl::StatusOr<GfxGroupDiff> DiffGfxGroups(const Rom& rom,
                                           const GameData& data) {
  ASSIGN_OR_RETURN(const auto tables, ResolveGfxGroupTables(rom, data));
  GfxGroupDiff diff;
  ForEachGfxGroupByte(tables, data,
                      [&](uint32_t pc, uint8_t wanted, int table) {
                        if (rom.data()[pc] == wanted) {
                          return;
                        }
                        ++diff.changed_bytes;
                        switch (table) {
                          case 0:
                            diff.main_blocksets = true;
                            break;
                          case 1:
                            diff.room_blocksets = true;
                            break;
                          case 2:
                            diff.spritesets = true;
                            break;
                          default:
                            diff.palettesets = true;
                            break;
                        }
                      });
  return diff;
}

bool IsUsableSpriteSheet(const GameData& data, int sheet,
                         GfxSheetWindowWorld world) {
  if (sheet <= kSpriteBlocksetGlobalSheetBase ||
      sheet >= static_cast<int>(kNumGfxSheets) ||
      GetGfxSheetStorageKind(sheet) == GfxSheetStorageKind::kCompressed2bpp)
    return false;
  const bool source =
      !data.gfx_sheet_window && data.HasSourceWorldSheetForWorld(sheet, world);
  if (!source && (!data.HasGraphicsSheetForWorld(sheet, world) ||
                  data.IsUnclaimedGraphicsSheetForWorld(sheet, world)))
    return false;
  const auto pixels = data.GraphicsSheetPixels(sheet, world);
  return pixels.size() == 4096 && std::all_of(pixels.begin(), pixels.end(),
                                              [](uint8_t v) { return v < 8; });
}

absl::Status WriteNativeSpritesetChanges(
    Rom& rom, GameData& data, const SpriteBuildAssignments& source,
    std::optional<UnusedSpritesetWorld> unused_row) {
  const auto lyra_layout = rom.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(lyra_layout)) {
    return absl::FailedPreconditionError(
        lyra_layout.error.empty()
            ? "Native sprite assignments need a valid native layout"
            : lyra_layout.error);
  }
  if (data.version != zelda3_version::US || !data.gfx_groups_loaded ||
      !data.saved_spriteset_ids)
    return absl::FailedPreconditionError(
        "Native sprite assignments need a loaded US table");
  ASSIGN_OR_RETURN(const auto tables, ResolveGfxGroupTables(rom, data));
  if (tables.sprite != kSpriteBlocksetTablePc)
    return absl::FailedPreconditionError("Unexpected sprite table address");
  ASSIGN_OR_RETURN(const auto areas,
                   CollectOverworldAreaGfxChecked(rom, &data));
  std::map<int, std::set<GfxSheetWindowWorld>> users;
  for (const auto& [area, info] : areas) {
    for (int row : info.sprite_graphics) {
      const auto world = data.OverworldMapWindowWorld(area);
      if (world)
        users[row].insert(*world);
      else if (row < kSpriteBlocksetTableCount &&
               data.spriteset_ids[row] != (*data.saved_spriteset_ids)[row])
        return absl::FailedPreconditionError("Unresolved sprite world");
    }
  }
  for (const auto& [room, info] : CollectRoomGfx(rom, source.direct_c9_row))
    users[info.SpriteRow()].insert(data.RoomWindowWorld(room));
  if (unused_row) {
    if (unused_row->row < 0 || unused_row->row >= kSpriteBlocksetTableCount ||
        unused_row->world > GfxSheetWindowWorld::kMinish)
      return absl::InvalidArgumentError(
          "Invalid unused spriteset row or world");
    auto& actual = users[unused_row->row];
    if (!actual.empty())
      return absl::FailedPreconditionError(
          "A room or map already uses this spriteset row");
    actual.insert(unused_row->world);
  }
  std::vector<rom::PlannedWrite> writes;
  for (int row = 0; row < kSpriteBlocksetTableCount; ++row) {
    const auto& values = data.spriteset_ids[row];
    if (values != (*data.saved_spriteset_ids)[row]) {
      for (const auto world : users[row]) {
        if (auto duplicate = source.DuplicateMushroomSheet(values, world))
          return absl::FailedPreconditionError(absl::StrFormat(
              "Spriteset $%02X has multiple $%02X slots in world %d", row,
              *duplicate, static_cast<int>(world)));
      }
    }
    for (int slot = 0; slot < 4; ++slot) {
      const uint32_t pc = tables.sprite + row * 4 + slot;
      const uint8_t expected = (*data.saved_spriteset_ids)[row][slot];
      const uint8_t value = data.spriteset_ids[row][slot];
      if (rom.data()[pc] != expected)
        return absl::FailedPreconditionError(absl::StrFormat(
            "Spriteset $%02X slot %d changed since load or Save", row, slot));
      if (value == expected)
        continue;
      if (source.RawByte(row, slot))
        return absl::FailedPreconditionError(
            absl::StrFormat("Build owns spriteset $%02X slot %d", row, slot));
      const int sheet = kSpriteBlocksetGlobalSheetBase + value;
      if (users[row].empty())
        return absl::FailedPreconditionError(absl::StrFormat(
            "No room or map identifies a world for spriteset $%02X", row));
      for (const auto world : users[row]) {
        if (value && !IsUsableSpriteSheet(data, sheet, world))
          return absl::FailedPreconditionError(
              absl::StrFormat("Spriteset $%02X slot %d requires a loaded 3bpp "
                              "sheet in world %d",
                              row, slot, static_cast<int>(world)));
      }
      writes.push_back({pc, {value}, "SpriteBlockset"});
    }
  }
  RETURN_IF_ERROR(rom::ApplyPlannedWrites(rom, writes));
  ASSIGN_OR_RETURN(const auto verified, DiffGfxGroups(rom, data));
  if (verified.spritesets)
    return absl::DataLossError("Native sprite table readback differs");
  return absl::OkStatus();
}

absl::Status SaveGfxGroups(Rom& rom, const GameData& data) {
  if (rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()))
    return SaveNativeOverworldPalettes(rom, data, true, false);
  ASSIGN_OR_RETURN(const auto tables, ResolveGfxGroupTables(rom, data));
  absl::Status status;
  ForEachGfxGroupByte(tables, data, [&](uint32_t pc, uint8_t wanted, int) {
    if (status.ok() && rom.data()[pc] != wanted) {
      status = rom.WriteByte(static_cast<int>(pc), wanted);
    }
  });
  RETURN_IF_ERROR(status);

  ASSIGN_OR_RETURN(const auto readback, DiffGfxGroups(rom, data));
  if (readback.any()) {
    return absl::DataLossError(absl::StrFormat(
        "Gfx group read-back differs in %d byte(s)", readback.changed_bytes));
  }
  return absl::OkStatus();
}

absl::StatusOr<rom::NativeOverworldPaletteEdits>
PrepareNativeOverworldPaletteSave(const Rom& rom, const GameData& data,
                                  bool save_groups, bool save_colors) {
  if (!rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()))
    return absl::FailedPreconditionError(
        "Native palette preparation requires a native overworld");
  if (data.version != zelda3_version::US)
    return absl::FailedPreconditionError(
        "Native palette carrier requires the US table layout");
  rom::NativeOverworldPaletteEdits plan;
  plan.layout = data.overworld_palette_layout.value_or(
      gfx::palette_group_internal::OverworldPaletteLayout::Legacy());
  if (save_groups) {
    if (!data.gfx_groups_loaded)
      return absl::FailedPreconditionError(
          "Load graphics groups before preparing native palette selectors");
    ASSIGN_OR_RETURN(const auto tables, ResolveGfxGroupTables(rom, data));
    absl::Status status;
    std::set<size_t> rows;
    ForEachGfxGroupByte(tables, data,
                        [&](uint32_t pc, uint8_t value, int table) {
                          if (!status.ok() || value == rom.data()[pc])
                            return;
                          if (table != 3 || pc < 0x75504 || pc >= 0x75580) {
                            status = absl::FailedPreconditionError(
                                "Native palette save refuses changed foreign "
                                "graphics/group tables");
                            return;
                          }
                          rows.insert((pc - 0x75504) / 4);
                        });
    RETURN_IF_ERROR(status);
    for (size_t row : rows) {
      rom::NativeOverworldPaletteSelectorEdit edit;
      edit.group_index = row;
      std::copy_n(rom.vector().begin() + 0x75504 + row * 4, 4,
                  edit.expected.begin());
      edit.value = data.paletteset_ids[(0x75504 - tables.palette) / 4 + row];
      plan.selectors.push_back(edit);
    }
  }
  if (save_colors) {
    auto prepare_group = [&](const gfx::PaletteGroup& group) -> absl::Status {
      std::optional<rom::NativeOverworldPaletteKind> kind;
      if (group.name() == "ow_main")
        kind = rom::NativeOverworldPaletteKind::kMain;
      else if (group.name() == "ow_aux")
        kind = rom::NativeOverworldPaletteKind::kAuxiliary;
      else if (group.name() == "ow_animated")
        kind = rom::NativeOverworldPaletteKind::kAnimated;
      for (int palette = 0; palette < group.size(); ++palette) {
        const auto& colors = group.palette_ref(palette);
        for (int color = 0; color < colors.size(); ++color) {
          if (!kind) {
            if (colors[color].is_modified()) {
              ASSIGN_OR_RETURN(
                  const auto pc,
                  gfx::palette_group_internal::ResolvePaletteColorAddress(
                      plan.layout, group.name(), palette, color, rom.size()));
              ASSIGN_OR_RETURN(const auto expected, rom.ReadWord(pc));
              if (expected != colors[color].snes())
                return absl::FailedPreconditionError(
                    absl::StrFormat("Native background palette save refuses "
                                    "changed foreign palette %s/%d/%d",
                                    group.name(), palette, color));
            }
            continue;
          }
          ASSIGN_OR_RETURN(
              const auto pc,
              gfx::palette_group_internal::ResolvePaletteColorAddress(
                  plan.layout, group.name(), palette, color, rom.size()));
          ASSIGN_OR_RETURN(const auto expected, rom.ReadWord(pc));
          if (expected != colors[color].snes())
            plan.colors.push_back({*kind, static_cast<uint16_t>(palette),
                                   static_cast<uint16_t>(color), expected,
                                   colors[color].snes()});
        }
      }
      return absl::OkStatus();
    };
    for (const char* name : gfx::kPaletteGroupAddressesKeys)
      RETURN_IF_ERROR(prepare_group(*data.palette_groups.get_group(name)));
  }
  // Run the same ownership/preimage validation before an editor changes bytes.
  RETURN_IF_ERROR(rom::SealNativeOverworldTerrain(
                      rom.vector(), rom.vector(), {}, {}, nullptr, nullptr,
                      &plan, nullptr, nullptr, rom.experimental_page_tile16())
                      .status());
  return plan;
}

absl::Status SaveNativeOverworldPalettes(Rom& rom, const GameData& data,
                                         bool save_groups, bool save_colors) {
  ASSIGN_OR_RETURN(const auto plan, PrepareNativeOverworldPaletteSave(
                                        rom, data, save_groups, save_colors));
  return rom.CommitNativeTerrainImage(rom.vector(), rom.vector(), {}, {},
                                      nullptr, nullptr, &plan);
}

// ============================================================================
// Main Graphics Loading
// ============================================================================

/// Loads the active layout's graphics sheets into bitmap format.
///
/// ALTTP uses 223 graphics sheets (kNumGfxSheets) stored in three formats:
///
/// Sheet Categories:
/// - Sheets 0-112:   Compressed 3BPP (overworld, dungeons, sprites)
/// - Sheets 113-114: 2BPP sheets (skipped here, loaded separately)
/// - Sheets 115-126: Uncompressed 3BPP (special graphics)
/// - Sheets 127-217: Compressed 3BPP (additional graphics)
/// - Sheets 218-222: 2BPP sheets (skipped here)
/// - Sheets 223-254: Compressed 3BPP (explicit expanded layouts only)
///
/// Compression Format:
/// Graphics data is compressed using Nintendo's LC-LZ2 algorithm. Each sheet
/// is decompressed to a 0x800 (2048) byte buffer, then converted from SNES
/// planar format to linear 8BPP for easier manipulation.
///
/// Graphics Buffer:
/// All sheet data is also appended to data.graphics_buffer for legacy
/// compatibility. Sheets that fail to load are filled with 0xFF bytes to
/// maintain correct indexing.
///
/// @param rom   The loaded ROM to read graphics from
/// @param data  The GameData structure to populate with graphics
/// @return      OkStatus on success, or error status
///
/// @warning The DecompressV2 size parameter MUST be 0x800, not 0.
///          Passing size=0 causes immediate return of empty data, which
///          was a regression bug that caused all graphics to appear as
///          solid purple/brown (0xFF fill).
struct SheetLoadResult {
  std::vector<uint8_t> data;
  bool is_compressed = false;
  bool decompression_succeeded = false;
  bool is_bpp3 = false;  // true if 3BPP, false if skipped/2BPP
  uint32_t pc_offset = 0;
};

absl::StatusOr<SheetLoadResult> LoadSheetRaw(
    const Rom& rom, uint32_t i, uint32_t ptr1, uint32_t ptr2, uint32_t ptr3,
    const ResolvedGfxSheetLayout* layout) {
  SheetLoadResult result;
  result.data.assign(zelda3::kUncompressedSheetSize, 0);  // Default empty

  const auto kind = GetGfxSheetStorageKind(i);
  if (layout) {
    result.is_compressed = kind != GfxSheetStorageKind::kRaw3bpp;
    if (kind == GfxSheetStorageKind::kCompressed2bpp) {
      return result;  // Native 2bpp sheets retain their separate loader.
    }
    ASSIGN_OR_RETURN(result.pc_offset, ReadGfxSheetPcResolved(rom, i, *layout));
    auto decoded = ReadGfxSheetDataResolved(rom, i, *layout);
    if (!decoded.ok()) {
      return absl::Status(decoded.status().code(),
                          absl::StrFormat("Graphics sheet 0x%02X: %s", i,
                                          decoded.status().message()));
    }
    result.data = std::move(*decoded);
    result.decompression_succeeded = true;
    result.is_bpp3 = true;
    return result;
  }

  // Uncompressed 3BPP (115-126)
  if (kind == GfxSheetStorageKind::kRaw3bpp) {
    result.is_compressed = false;
    result.pc_offset =
        GetGraphicsAddress(rom.data(), i, ptr1, ptr2, ptr3, rom.size());

    auto read_res =
        rom.ReadByteVector(result.pc_offset, zelda3::kUncompressedSheetSize);
    if (read_res.ok()) {
      result.data = *read_res;
      result.decompression_succeeded = true;
      result.is_bpp3 = true;
    } else {
      result.decompression_succeeded = false;
    }
  }
  // Native 2BPP (113-114, 218-222) - Skipped in main loop. Rows $DF+ are
  // compressed 3BPP.
  else if (kind == GfxSheetStorageKind::kCompressed2bpp) {
    result.is_compressed = true;
    result.is_bpp3 = false;
  }
  // Compressed 3BPP (Standard)
  else {
    result.is_compressed = true;
    result.pc_offset =
        GetGraphicsAddress(rom.data(), i, ptr1, ptr2, ptr3, rom.size());

    if (result.pc_offset < rom.size()) {
      auto decomp_res = gfx::lc_lz2::DecompressV2(rom.data(), result.pc_offset,
                                                  0x800, 1, rom.size());
      if (decomp_res.ok()) {
        result.data = *decomp_res;
        result.decompression_succeeded = true;
        result.is_bpp3 = true;
      } else {
        result.decompression_succeeded = false;
      }
    }
  }
  return result;
}

void ProcessSheetBitmap(GameData& data, uint32_t i,
                        const SheetLoadResult& result) {
  if (i >= kNumGfxSheets) {
    std::vector<uint8_t> pixels(4096, 0);
    if (result.is_bpp3) {
      pixels = gfx::SnesTo8bppSheet(result.data, 3);
      pixels.resize(4096, 0);
    }
    data.graphics_buffer.insert(data.graphics_buffer.end(), pixels.begin(),
                                pixels.end());
    return;
  }
  if (result.is_bpp3) {
    auto converted_sheet = gfx::SnesTo8bppSheet(result.data, 3);
    if (converted_sheet.size() != 4096)
      converted_sheet.resize(4096, 0);

    data.raw_gfx_sheets[i] = converted_sheet;
    data.gfx_bitmaps[i].Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                               gfx::kTilesheetDepth, converted_sheet);

    // Apply default palettes
    if (!data.palette_groups.empty()) {
      gfx::SnesPalette default_palette;
      if (i < 113 && data.palette_groups.dungeon_main.size() > 0) {
        default_palette = data.palette_groups.dungeon_main[0];
      } else if (i < 128 && data.palette_groups.sprites_aux1.size() > 0) {
        default_palette = data.palette_groups.sprites_aux1[0];
      } else if (data.palette_groups.hud.size() > 0) {
        default_palette = data.palette_groups.hud.palette(0);
      }

      if (!default_palette.empty()) {
        ApplyDefaultPalette(data.gfx_bitmaps[i], default_palette);
      } else {
        // Fallback to grayscale if no palette found
        std::vector<gfx::SnesColor> grayscale;
        for (int color_idx = 0; color_idx < 16; ++color_idx) {
          float val = color_idx / 15.0f;
          grayscale.emplace_back(ImVec4(val, val, val, 1.0f));
        }
        if (!grayscale.empty()) {
          grayscale[0].set_transparent(true);
        }
        data.gfx_bitmaps[i].SetPalette(gfx::SnesPalette(grayscale));
      }
    } else {
      // Fallback to grayscale if no palette groups loaded
      std::vector<gfx::SnesColor> grayscale;
      for (int color_idx = 0; color_idx < 16; ++color_idx) {
        float val = color_idx / 15.0f;
        grayscale.emplace_back(ImVec4(val, val, val, 1.0f));
      }
      if (!grayscale.empty()) {
        grayscale[0].set_transparent(true);
      }
      data.gfx_bitmaps[i].SetPalette(gfx::SnesPalette(grayscale));
    }

    data.graphics_buffer.insert(
        data.graphics_buffer.end(), data.gfx_bitmaps[i].data(),
        data.gfx_bitmaps[i].data() + data.gfx_bitmaps[i].size());
  } else {
    // Placeholder - Fill with 0 (transparent) instead of 0xFF (white)
    std::vector<uint8_t> placeholder(4096, 0);
    data.raw_gfx_sheets[i] = placeholder;
    data.gfx_bitmaps[i].Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                               gfx::kTilesheetDepth, placeholder);
    data.graphics_buffer.resize(data.graphics_buffer.size() + 4096, 0);
  }
}

absl::Status LoadGraphics(Rom& rom, GameData& data) {
  if (kVersionConstantsMap.find(data.version) == kVersionConstantsMap.end()) {
    return absl::FailedPreconditionError(
        "Unsupported ROM version for graphics");
  }
  auto version_constants = kVersionConstantsMap.at(data.version);
  const uint32_t gfx_ptr1 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr1,
      version_constants.kOverworldGfxPtr1);
  const uint32_t gfx_ptr2 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr2,
      version_constants.kOverworldGfxPtr2);
  const uint32_t gfx_ptr3 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr3,
      version_constants.kOverworldGfxPtr3);

  ASSIGN_OR_RETURN(const auto window_layout, ResolveGfxSheetWindowLayout(rom));

  const auto* layout =
      data.gfx_sheet_layout ? &*data.gfx_sheet_layout : nullptr;
  if (layout) {
    RETURN_IF_ERROR(ValidateResolvedGfxSheetLayout(rom, *layout));
  }
  // Without an explicit layout, follow the per-world window global table when
  // present, or the bank $23 reader; otherwise read the vanilla arrays.
  if (layout) {
    data.gfx_sheet_table = GfxSheetPointerTable{
        layout->tables.bank, layout->tables.high, layout->tables.low,
        layout->usable_sheet_count, false};
  } else if (window_layout.has_value()) {
    data.gfx_sheet_table = GfxSheetPointerTable{
        window_layout->global_tables.bank, window_layout->global_tables.high,
        window_layout->global_tables.low, kNumGfxSheets,
        /*oracle_expanded=*/true};
  } else {
    data.gfx_sheet_table =
        ResolveGfxSheetPointerTable(rom, gfx_ptr1, gfx_ptr2, gfx_ptr3);
  }
  const auto& table = data.gfx_sheet_table;
  const size_t sheet_count = table.count;
  const GfxSheetPointerTables tables{table.bank_pc, table.high_pc,
                                     table.low_pc};

  // Pre-decode all 4 per-world window slots ($DF..$FE) before replacing live
  // pixels so a corrupt pointer or stream fails closed cleanly.
  std::array<std::vector<uint8_t>, kGfxSheetWindowMaxWorlds> staged_windows;
  std::array<std::array<bool, kGfxSheetWindowDefaultCount>,
             kGfxSheetWindowMaxWorlds>
      staged_window_unclaimed{};
  std::array<std::array<uint64_t, kGfxSheetWindowDefaultCount>,
             kGfxSheetWindowMaxWorlds>
      staged_window_revisions{};
  if (window_layout.has_value()) {
    for (uint8_t w = 0; w < window_layout->world_count; ++w) {
      const auto world = static_cast<GfxSheetWindowWorld>(w);
      auto& world_buf = staged_windows[w];
      world_buf.assign(
          static_cast<size_t>(window_layout->window_count) * 0x1000u, 0);
      for (uint16_t slot = 0; slot < window_layout->window_count; ++slot) {
        const uint16_t sheet =
            static_cast<uint16_t>(window_layout->window_base + slot);
        auto raw_or =
            ReadGfxSheetDataForWorld(rom, sheet, *window_layout, world);
        if (raw_or.status().code() == absl::StatusCode::kNotFound) {
          staged_window_unclaimed[w][slot] = true;
          staged_window_revisions[w][slot] = 1;
          continue;
        }
        if (!raw_or.ok()) {
          return raw_or.status();
        }
        if (raw_or->size() != kGfxSheet3bppBytes) {
          return absl::DataLossError(absl::StrFormat(
              "Graphics sheet 0x%02X (%.*s) decodes to 0x%zX bytes; a 3bpp "
              "sheet needs 0x%zX",
              sheet, static_cast<int>(GfxSheetWindowWorldName(world).size()),
              GfxSheetWindowWorldName(world).data(), raw_or->size(),
              kGfxSheet3bppBytes));
        }
        auto pixels = gfx::SnesTo8bppSheet(*raw_or, 3);
        pixels.resize(0x1000u, 0);
        std::copy_n(pixels.begin(), 0x1000u,
                    world_buf.begin() + slot * 0x1000u);
        staged_window_revisions[w][slot] = 1;
      }
    }
  }

  // A matching body hash does not prove the streams are valid. Decode every
  // requested explicit 3bpp sheet before replacing pixels/revisions/diagnostics.
  std::vector<SheetLoadResult> decoded_sheets;
  if (layout) {
    decoded_sheets.reserve(sheet_count);
    for (uint32_t i = 0; i < sheet_count; ++i) {
      if (window_layout.has_value() && i >= window_layout->window_base) {
        const auto& bytes = rom.vector();
        if (static_cast<size_t>(tables.bank) + i < bytes.size() &&
            static_cast<size_t>(tables.high) + i < bytes.size() &&
            static_cast<size_t>(tables.low) + i < bytes.size()) {
          const uint32_t snes =
              (static_cast<uint32_t>(bytes[tables.bank + i]) << 16) |
              (static_cast<uint32_t>(bytes[tables.high + i]) << 8) |
              bytes[tables.low + i];
          if (snes == 0x000000u || snes == 0xFFFFFFu) {
            SheetLoadResult unclaimed;
            unclaimed.is_compressed = true;
            unclaimed.decompression_succeeded = true;
            unclaimed.is_bpp3 = true;
            unclaimed.data.assign(kGfxSheet3bppBytes, 0);
            decoded_sheets.push_back(std::move(unclaimed));
            continue;
          }
        }
      }
      ASSIGN_OR_RETURN(
          auto decoded,
          LoadSheetRaw(rom, i, tables.bank, tables.high, tables.low, layout));
      decoded_sheets.push_back(std::move(decoded));
    }
  }
  data.sheet_store.Clear();
  for (size_t i = sheet_count; i < data.raw_gfx_sheets.size(); ++i) {
    data.raw_gfx_sheets[i].clear();
    data.gfx_bitmaps[i] = gfx::Bitmap();
  }

#ifdef __EMSCRIPTEN__
  auto loading_handle =
      app::platform::WasmLoadingManager::BeginLoading("Loading Graphics");
#endif

  // Initialize Diagnostics
  auto& diag = data.diagnostics;
  diag.rom_size = rom.size();
  diag.ptr1_loc = tables.bank;
  diag.ptr2_loc = tables.high;
  diag.ptr3_loc = tables.low;
  diag.sheets.assign(sheet_count, {});

  LOG_INFO("Graphics", "Loading %zu graphics sheets%s...", sheet_count,
           table.oracle_expanded          ? " (Oracle bank $23 table)"
           : table.expanded_from_rom_data ? " (bank $23 table in ROM data)"
                                          : "");

  for (uint32_t i = 0; i < sheet_count; i++) {
#ifdef __EMSCRIPTEN__
    app::platform::WasmLoadingManager::UpdateProgress(
        loading_handle, static_cast<float>(i) / sheet_count);
#endif

    SheetLoadResult result;
    if (layout) {
      result = std::move(decoded_sheets[i]);
    } else {
      // Legacy loads retain their diagnostic-only placeholder behavior.
      ASSIGN_OR_RETURN(result, LoadSheetRaw(rom, i, tables.bank, tables.high,
                                            tables.low, nullptr));
    }

    if (i < diag.sheets.size()) {
      auto& sd = diag.sheets[i];
      sd.index = i;
      sd.is_compressed = result.is_compressed;
      sd.pc_offset = result.pc_offset;
      sd.decompression_succeeded = result.decompression_succeeded;
      sd.actual_decomp_size = result.data.size();
      if (!result.data.empty()) {
        size_t count = std::min<size_t>(result.data.size(), 8);
        sd.first_bytes.assign(result.data.begin(), result.data.begin() + count);
      }
      if (result.is_compressed && !result.is_bpp3) {
        sd.decomp_size_param = 0x800;  // Expected for LC-LZ2
      }
    }

    ProcessSheetBitmap(data, i, result);

    if (i % 50 == 0 || i == sheet_count - 1) {
      LOG_DEBUG("Graphics", "Sheet %d: offset=0x%06X, size=%zu, %s", i,
                result.pc_offset, result.data.size(),
                result.decompression_succeeded ? "OK" : "FAILED");
    }
  }

  // Without a window header, the game's per-world emit keeps the base-table
  // pointer for a row unless an entry for that world claims it. Capture all 4
  // worlds' views before source rows overwrite the shared graphics buffer.
  for (auto& world_map : data.source_world_sheet_pixels) {
    world_map.clear();
  }
  data.special_world_sheet_pixels.clear();
  if (!window_layout.has_value() && data.gfx_sheet_source &&
      !data.gfx_sheet_source->world_sheets().empty()) {
    const auto& world_sheets = data.gfx_sheet_source->world_sheets();
    constexpr size_t kSpecial =
        static_cast<size_t>(GfxSheetWindowWorld::kSpecialWorld);
    for (size_t w = 0; w < kGfxSheetWindowMaxWorlds; ++w) {
      const uint8_t world_id = static_cast<uint8_t>(w);
      for (const auto& [id, sheet] : data.gfx_sheet_source->sheets()) {
        const auto claimed = world_sheets.find(std::make_pair(world_id, id));
        if (claimed != world_sheets.end()) {
          if (claimed->second.pixels.size() == 0x1000u) {
            data.source_world_sheet_pixels[w][id] = claimed->second.pixels;
            if (w == kSpecial) {
              data.special_world_sheet_pixels[id] = claimed->second.pixels;
            }
          }
          continue;
        }
        if (sheet.worlds.empty()) {
          continue;  // Unscoped rows apply to every world.
        }
        std::vector<uint8_t> base(0x1000u, 0);
        const size_t offset = static_cast<size_t>(id) * 0x1000u;
        if (offset + 0x1000u <= data.graphics_buffer.size()) {
          std::copy_n(data.graphics_buffer.begin() + offset, 0x1000u,
                      base.begin());
        }
        if (w == kSpecial) {
          data.special_world_sheet_pixels[id] = base;
        }
        data.source_world_sheet_pixels[w][id] = std::move(base);
      }
    }
  }
  if (data.gfx_sheet_source && !data.gfx_sheet_source->sheets().empty()) {
    // Source rows extend the editor store only; no native pointer declaration.
    const auto& source_sheets = data.gfx_sheet_source->sheets();
    const size_t count = source_sheets.rbegin()->first + 1;
    data.graphics_buffer.resize(
        std::max(data.graphics_buffer.size(), count * 4096), 0);
    for (const auto& [id, sheet] : source_sheets) {
      data.raw_gfx_sheets[id] = sheet.pixels;
      std::copy(sheet.pixels.begin(), sheet.pixels.end(),
                data.graphics_buffer.begin() + id * 4096);
      const bool was_active = data.gfx_bitmaps[id].is_active();
      if (was_active)
        data.gfx_bitmaps[id].set_data(sheet.pixels);
      else
        data.gfx_bitmaps[id].Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                                    gfx::kTilesheetDepth, sheet.pixels);
      if (!was_active && data.palette_groups.hud.size() > 0)
        ApplyDefaultPalette(data.gfx_bitmaps[id],
                            data.palette_groups.hud.palette(0));
    }
  }
  // Expanded rows the table leaves unclaimed decode to nothing unless the
  // bound source supplies them. An explicit layout validates every row.
  data.unclaimed_gfx_sheets.clear();
  if (!layout || window_layout.has_value()) {
    const auto& bytes = rom.vector();
    for (uint32_t i = kLegacyNumGfxSheets; i < sheet_count; ++i) {
      if (static_cast<size_t>(tables.bank) + i >= bytes.size() ||
          static_cast<size_t>(tables.high) + i >= bytes.size() ||
          static_cast<size_t>(tables.low) + i >= bytes.size()) {
        break;
      }
      const uint32_t snes = static_cast<uint32_t>(bytes[tables.bank + i])
                                << 16 |
                            static_cast<uint32_t>(bytes[tables.high + i]) << 8 |
                            bytes[tables.low + i];
      const bool sourced =
          data.gfx_sheet_source &&
          data.gfx_sheet_source->sheets().contains(static_cast<uint16_t>(i));
      if ((snes == 0x000000 || snes == 0xFFFFFF) && !sourced) {
        data.unclaimed_gfx_sheets.insert(static_cast<uint16_t>(i));
      }
    }
  }
  data.gfx_sheet_window = window_layout;
  if (window_layout.has_value()) {
    if (data.gfx_sheet_source &&
        !data.gfx_sheet_source->world_sheets().empty()) {
      for (const auto& [key, sheet] : data.gfx_sheet_source->world_sheets()) {
        const size_t w = key.first;
        const uint16_t id = key.second;
        if (w >= window_layout->world_count ||
            !window_layout->ContainsSheet(id) ||
            sheet.pixels.size() != 0x1000u) {
          continue;
        }
        const size_t slot = id - window_layout->window_base;
        std::copy_n(sheet.pixels.begin(), 0x1000u,
                    staged_windows[w].begin() + slot * 0x1000u);
        staged_window_unclaimed[w][slot] = false;
        ++staged_window_revisions[w][slot];
      }
    }
    data.window_graphics_buffers = std::move(staged_windows);
    data.window_unclaimed_sheets = staged_window_unclaimed;
    data.window_sheet_revisions = staged_window_revisions;
  } else {
    for (auto& buf : data.window_graphics_buffers) {
      buf.clear();
    }
    data.window_unclaimed_sheets = {};
    data.window_sheet_revisions = {};
  }
  // The sheets were appended through the graphics_buffer alias.
  data.sheet_store.MarkAllSheetsChanged();
  diag.Analyze();
  LOG_INFO("Graphics", "Graphics loading complete. Sheets processed: %zu",
           sheet_count);

#ifdef __EMSCRIPTEN__
  app::platform::WasmLoadingManager::EndLoading(loading_handle);
#endif

  return absl::OkStatus();
}

// ============================================================================
// Link Graphics Loading
// ============================================================================

absl::StatusOr<std::array<gfx::Bitmap, kNumLinkSheets>> LoadLinkGraphics(
    const Rom& rom) {
  std::array<gfx::Bitmap, kNumLinkSheets> link_graphics;
  for (uint32_t i = 0; i < kNumLinkSheets; i++) {
    auto link_sheet_data_result =
        rom.ReadByteVector(/*offset=*/kLinkGfxOffset + (i * kLinkGfxLength),
                           /*length=*/kLinkGfxLength);
    if (!link_sheet_data_result.ok()) {
      return link_sheet_data_result.status();
    }
    auto link_sheet_8bpp =
        gfx::SnesTo8bppSheet(*link_sheet_data_result, /*bpp=*/4);
    if (link_sheet_8bpp.size() != 4096)
      link_sheet_8bpp.resize(4096, 0);

    link_graphics[i].Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                            gfx::kTilesheetDepth, link_sheet_8bpp);
    // Palette is applied by the caller since GameData may not be available here
  }
  return link_graphics;
}

// ============================================================================
// 2BPP Graphics Loading
// ============================================================================

absl::StatusOr<std::vector<uint8_t>> Load2BppGraphics(const Rom& rom) {
  std::vector<uint8_t> sheet;
  const uint8_t sheets[] = {0x71, 0x72, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE};

  // Get version constants - default to US if we don't know
  auto version_constants = kVersionConstantsMap.at(zelda3_version::US);
  const uint32_t gfx_ptr1 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr1,
      version_constants.kOverworldGfxPtr1);
  const uint32_t gfx_ptr2 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr2,
      version_constants.kOverworldGfxPtr2);
  const uint32_t gfx_ptr3 = core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldGfxPtr3,
      version_constants.kOverworldGfxPtr3);

  for (const auto& sheet_id : sheets) {
    auto offset = GetGraphicsAddress(rom.data(), sheet_id, gfx_ptr1, gfx_ptr2,
                                     gfx_ptr3, rom.size());

    if (offset >= rom.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "2BPP graphics sheet %u offset %u exceeds ROM size %zu", sheet_id,
          offset, rom.size()));
    }

    // Decompress using LC-LZ2 algorithm with 0x800 byte output buffer.
    auto decomp_result =
        gfx::lc_lz2::DecompressV2(rom.data(), offset, 0x800, 1, rom.size());
    if (!decomp_result.ok()) {
      return decomp_result.status();
    }
    auto converted_sheet = gfx::SnesTo8bppSheet(*decomp_result, 2);
    for (const auto& each_pixel : converted_sheet) {
      sheet.push_back(each_pixel);
    }
  }
  return sheet;
}

// ============================================================================
// Font Graphics Loading
// ============================================================================

absl::StatusOr<gfx::Bitmap> LoadFontGraphics(const Rom& rom) {
  // Font sprites are located at 0x70000, 2BPP format
  constexpr uint32_t kFontDataSize = 0x4000;  // 16KB of font data

  auto font_data_result =
      rom.ReadByteVector(kFontSpriteLocation, kFontDataSize);
  if (!font_data_result.ok()) {
    return font_data_result.status();
  }

  // Convert from 2BPP SNES format to 8BPP
  auto font_8bpp = gfx::SnesTo8bppSheet(*font_data_result, /*bpp=*/2);

  gfx::Bitmap font_bitmap;
  font_bitmap.Create(gfx::kTilesheetWidth * 2, gfx::kTilesheetHeight * 4,
                     gfx::kTilesheetDepth, font_8bpp);

  return font_bitmap;
}

// ============================================================================
// Graphics Saving
// ============================================================================

absl::Status SaveAllGraphicsData(
    [[maybe_unused]] Rom& rom,
    [[maybe_unused]] const std::array<gfx::Bitmap, kNumGfxSheets>& sheets) {
  // Rewriting every sheet is never what an edit needs. Edited sheets are
  // written one at a time by WriteGfxSheet (zelda3/gfx_sheet_storage.h),
  // which GraphicsEditor::Save uses. Fail loudly instead of reporting a save.
  return absl::UnimplementedError(
      "SaveAllGraphicsData is not implemented; write edited sheets with "
      "zelda3::WriteGfxSheet");
}

}  // namespace zelda3
}  // namespace yaze
