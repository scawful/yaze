#include "room.h"
#include "zelda3/dungeon/room_art_trace.h"

#include "hacks/oracle/abyss_gbc_style.h"
#include "hacks/oracle/room_preview_rules.h"

#include <yaze.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/platform/sdl_compat.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "rom/write_fence.h"
#include "util/log.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/dungeon_block_codec.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_torch_codec.h"
#include "zelda3/dungeon/editor_dungeon_state.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/palette_debug.h"
#include "zelda3/dungeon/pit_damage_table.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/dungeon/room_state_manifest.h"
#include "zelda3/dungeon/track_collision_generator.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {
namespace zelda3 {

int Room::sprite_graphics_row() const {
  const bool source = game_data_ && game_data_->project_direct_c9_row;
  const bool direct = rom_ &&
                      RoomGfxInfo::IsWindmillHeader(room_id_, spriteset_) &&
                      HasDirectC9Row(*rom_, source);
  return RoomGfxInfo{blockset_, spriteset_, direct}.SpriteRow();
}

namespace {

// Rooms 0x000..0x13F share vanilla-style contiguous object/door/pot/custom
// collision pointer tables. OOSR v2 rooms 0x140..0x14F live in separate split
// tables, so a contiguous table must never be indexed past this count.
int ContiguousRoomPointerCount(const std::vector<uint8_t>& rom_data) {
  return ResolveContiguousRoomCount(rom_data);
}

constexpr uint8_t kKeyDropSpriteId = 0xE4;
constexpr uint8_t kSmallKeyDropYAndFlags = 0xFE;
constexpr uint8_t kBigKeyDropYAndFlags = 0xFD;

uint64_t NextRoomGraphicsRevision() {
  static std::atomic<uint64_t> revision{0};
  return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}

uint64_t NextRoomCompositeRevision() {
  static std::atomic<uint64_t> revision{0};
  return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}

uint8_t Layer2ModeFromHeaderByte(uint8_t byte0) {
  return static_cast<uint8_t>((byte0 >> 5) & 0x07);
}

bool IsDarkRoomHeaderByte(uint8_t byte0) {
  return (byte0 & 0x01) != 0;
}

const LayerMergeType& LayerMergeFromHeaderByte(uint8_t byte0) {
  return kLayerMergeTypeList[IsDarkRoomHeaderByte(byte0)
                                 ? 8
                                 : Layer2ModeFromHeaderByte(byte0)];
}

background2 Background2FromHeaderByte(uint8_t byte0) {
  if (IsDarkRoomHeaderByte(byte0)) {
    return background2::DarkRoom;
  }
  return static_cast<background2>(Layer2ModeFromHeaderByte(byte0));
}

template <typename WriteColor>
void PopulateDungeonRenderPaletteRows(const gfx::SnesPalette& dungeon_palette,
                                      const gfx::SnesPalette* hud_palette,
                                      WriteColor write_color) {
  if (hud_palette != nullptr) {
    const size_t hud_count = std::min<size_t>(hud_palette->size(), 32);
    for (size_t i = 0; i < hud_count; ++i) {
      write_color(static_cast<int>(i), (*hud_palette)[i], -1);
    }
  }

  constexpr int kColorsPerRomBank = 15;
  constexpr int kIndicesPerSdlBank = 16;
  constexpr int kNumRomBanks = 6;
  constexpr int kDungeonBankStart = 2;
  for (int rom_bank = 0; rom_bank < kNumRomBanks; ++rom_bank) {
    const int sdl_bank = rom_bank + kDungeonBankStart;
    for (int color = 0; color < kColorsPerRomBank; ++color) {
      const size_t rom_index =
          static_cast<size_t>(rom_bank * kColorsPerRomBank + color);
      if (rom_index >= dungeon_palette.size()) {
        return;
      }
      const int dst_index = sdl_bank * kIndicesPerSdlBank + color + 1;
      write_color(dst_index, dungeon_palette[rom_index],
                  static_cast<int>(rom_index));
    }
  }
}

const gfx::SnesPalette* ResolvePaletteOrFirst(const gfx::PaletteGroup& group,
                                              size_t requested_index) {
  if (group.empty()) {
    return nullptr;
  }
  const size_t resolved_index =
      requested_index < group.size() ? requested_index : 0;
  return &group.palette_ref(resolved_index);
}

void CopyPaletteToCgram(const gfx::SnesPalette* source, size_t source_offset,
                        size_t max_colors, size_t destination_offset,
                        std::array<SDL_Color, 256>* colors) {
  if (source == nullptr || colors == nullptr ||
      destination_offset >= colors->size() || source_offset >= source->size()) {
    return;
  }

  const size_t count = std::min({max_colors, source->size() - source_offset,
                                 colors->size() - destination_offset});
  for (size_t i = 0; i < count; ++i) {
    const auto rgb = (*source)[source_offset + i].rom_color();
    (*colors)[destination_offset + i] = {static_cast<Uint8>(rgb.red),
                                         static_cast<Uint8>(rgb.green),
                                         static_cast<Uint8>(rgb.blue), 255};
  }
}

}  // namespace

std::vector<SDL_Color> BuildDungeonRenderPalette(
    const gfx::SnesPalette& dungeon_palette,
    const gfx::SnesPalette* hud_palette, PaletteAddressMap* addresses,
    int palette_id) {
  if (addresses)
    *addresses = {};
  std::vector<SDL_Color> colors(256, {0, 0, 0, 0});
  PopulateDungeonRenderPaletteRows(
      dungeon_palette, hud_palette,
      [&](int dst_index, const gfx::SnesColor& color, int source_index) {
        if (dst_index < 0 || dst_index >= static_cast<int>(colors.size())) {
          return;
        }
        if (addresses && source_index >= 0 && dst_index < 128) {
          (*addresses)[dst_index] = PaletteColorAddress{
              PaletteAddressGroup::kDungeonMain, palette_id, source_index};
        }
        const ImVec4 rgb = color.rgb();
        colors[dst_index] = {static_cast<Uint8>(rgb.x),
                             static_cast<Uint8>(rgb.y),
                             static_cast<Uint8>(rgb.z), 255};
      });
  colors[255] = {0, 0, 0, 0};
  return colors;
}

gfx::PaletteGroup BuildDungeonRenderPaletteGroup(
    const gfx::SnesPalette& dungeon_palette,
    const gfx::SnesPalette* hud_palette) {
  constexpr int kRenderPaletteRows = 8;
  constexpr int kColorsPerRow = 16;

  gfx::PaletteGroup group("dungeon_render");
  for (int row = 0; row < kRenderPaletteRows; ++row) {
    gfx::SnesPalette palette_row;
    for (int color = 0; color < kColorsPerRow; ++color) {
      palette_row.AddColor(gfx::SnesColor());
    }
    group.AddPalette(std::move(palette_row));
  }

  PopulateDungeonRenderPaletteRows(
      dungeon_palette, hud_palette,
      [&group](int dst_index, const gfx::SnesColor& color, int) {
        if (dst_index < 0 || dst_index >= kRenderPaletteRows * kColorsPerRow) {
          return;
        }
        group.SetColor(dst_index / kColorsPerRow, dst_index % kColorsPerRow,
                       color);
      });
  return group;
}

gfx::PaletteGroup BuildDungeonRenderPaletteGroupFromGameData(
    const gfx::SnesPalette& dungeon_palette, const GameData* game_data) {
  const gfx::SnesPalette* hud_palette = nullptr;
  if (game_data != nullptr && !game_data->palette_groups.hud.empty()) {
    hud_palette = &game_data->palette_groups.hud.palette_ref(0);
  }
  return BuildDungeonRenderPaletteGroup(dungeon_palette, hud_palette);
}

std::array<SDL_Color, 256> BuildDungeonSpriteRenderPalette(
    const Room& room, const GameData* game_data) {
  constexpr size_t kCgramRowSize = 16;
  constexpr size_t kHalfPaletteColorCount = 7;
  constexpr size_t kFullPaletteColorCount = 15;
  constexpr size_t kDefaultOverworldEnvironmentPalette = 0x07;
  constexpr size_t kDefaultUnderworldEnvironmentPalette = 0x0A;

  std::array<SDL_Color, 256> colors{};
  if (game_data == nullptr) {
    return colors;
  }

  // LoadRoomHeader stores the selected UnderworldPaletteSets row in the room
  // header. USDASM then maps slots 1..3 to $0AAC/$0AAD/$0AAE. The latter two
  // both index PaletteData_spriteaux_00, represented by sprites_aux3 in Yaze.
  std::array<uint8_t, 4> palette_set{};
  const auto header = room.palette_preview().value_or(room.palette());
  if (header < game_data->paletteset_ids.size()) {
    palette_set = game_data->paletteset_ids[header];
  }

  const auto& groups = game_data->palette_groups;
  CopyPaletteToCgram(ResolvePaletteOrFirst(groups.sprites_aux1, palette_set[1]),
                     0, kHalfPaletteColorCount, 8 * kCgramRowSize + 1, &colors);
  CopyPaletteToCgram(ResolvePaletteOrFirst(groups.sprites_aux2,
                                           kDefaultOverworldEnvironmentPalette),
                     0, kHalfPaletteColorCount, 8 * kCgramRowSize + 9, &colors);

  // The runtime chooses Light/Dark World from overworld state ($8A). Dungeon
  // rooms do not currently retain that entrance-world context, so preserve
  // deterministic Light World and green-mail preview fallbacks. Row 8 right is
  // inherited from Palettes_Load_SpriteEnvironment's outdoor path when the
  // player enters a dungeon; the underworld path replaces row 14 right.
  const auto* global = ResolvePaletteOrFirst(groups.global_sprites, 0);
  for (size_t row = 9; row <= 12; ++row) {
    CopyPaletteToCgram(global, (row - 9) * kFullPaletteColorCount,
                       kFullPaletteColorCount, row * kCgramRowSize + 1,
                       &colors);
  }

  CopyPaletteToCgram(ResolvePaletteOrFirst(groups.sprites_aux3, palette_set[2]),
                     0, kHalfPaletteColorCount, 13 * kCgramRowSize + 1,
                     &colors);
  CopyPaletteToCgram(ResolvePaletteOrFirst(groups.sprites_aux3, palette_set[3]),
                     0, kHalfPaletteColorCount, 14 * kCgramRowSize + 1,
                     &colors);
  CopyPaletteToCgram(
      ResolvePaletteOrFirst(groups.sprites_aux2,
                            kDefaultUnderworldEnvironmentPalette),
      0, kHalfPaletteColorCount, 14 * kCgramRowSize + 9, &colors);
  CopyPaletteToCgram(ResolvePaletteOrFirst(groups.armors, 0), 0,
                     kFullPaletteColorCount, 15 * kCgramRowSize + 1, &colors);

  return colors;
}

void LoadDungeonRenderPaletteToCgram(std::span<uint16_t> cgram,
                                     const gfx::SnesPalette& dungeon_palette,
                                     const gfx::SnesPalette* hud_palette) {
  PopulateDungeonRenderPaletteRows(
      dungeon_palette, hud_palette,
      [&](int dst_index, const gfx::SnesColor& color, int) {
        if (dst_index < 0 || dst_index >= static_cast<int>(cgram.size())) {
          return;
        }
        cgram[dst_index] = color.snes();
      });
}

// Define room effect names in a single translation unit to avoid SIOF
const std::string RoomEffect[8] = {"Nothing",
                                   "Nothing",
                                   "Moving Floor",
                                   "Moving Water",
                                   "Trinexx Shell",
                                   "Red Flashes",
                                   "Light Torch to See Floor",
                                   "Ganon's Darkness"};

// Define room tag names in a single translation unit to avoid SIOF
const std::string RoomTag[65] = {"Nothing",
                                 "NW Kill Enemy to Open",
                                 "NE Kill Enemy to Open",
                                 "SW Kill Enemy to Open",
                                 "SE Kill Enemy to Open",
                                 "W Kill Enemy to Open",
                                 "E Kill Enemy to Open",
                                 "N Kill Enemy to Open",
                                 "S Kill Enemy to Open",
                                 "Clear Quadrant to Open",
                                 "Clear Full Tile to Open",
                                 "NW Push Block to Open",
                                 "NE Push Block to Open",
                                 "SW Push Block to Open",
                                 "SE Push Block to Open",
                                 "W Push Block to Open",
                                 "E Push Block to Open",
                                 "N Push Block to Open",
                                 "S Push Block to Open",
                                 "Push Block to Open",
                                 "Pull Lever to Open",
                                 "Collect Prize to Open",
                                 "Hold Switch Open Door",
                                 "Toggle Switch to Open Door",
                                 "Turn off Water",
                                 "Turn on Water",
                                 "Water Gate",
                                 "Water Twin",
                                 "Moving Wall Right",
                                 "Moving Wall Left",
                                 "Crash",
                                 "Crash",
                                 "Push Switch Exploding Wall",
                                 "Holes 0",
                                 "Open Chest (Holes 0)",
                                 "Holes 1",
                                 "Holes 2",
                                 "Defeat Boss for Dungeon Prize",
                                 "SE Kill Enemy to Push Block",
                                 "Trigger Switch Chest",
                                 "Pull Lever Exploding Wall",
                                 "NW Kill Enemy for Chest",
                                 "NE Kill Enemy for Chest",
                                 "SW Kill Enemy for Chest",
                                 "SE Kill Enemy for Chest",
                                 "W Kill Enemy for Chest",
                                 "E Kill Enemy for Chest",
                                 "N Kill Enemy for Chest",
                                 "S Kill Enemy for Chest",
                                 "Clear Quadrant for Chest",
                                 "Clear Full Tile for Chest",
                                 "Light Torches to Open",
                                 "Holes 3",
                                 "Holes 4",
                                 "Holes 5",
                                 "Holes 6",
                                 "Agahnim Room",
                                 "Holes 7",
                                 "Holes 8",
                                 "Open Chest for Holes 8",
                                 "Push Block for Chest",
                                 "Clear Room for Triforce Door",
                                 "Light Torches for Chest",
                                 "Kill Boss Again"};

namespace {

struct PhysicalStreamInfo {
  int address = -1;
  int physical_end = -1;
  bool shared = false;

  int capacity() const {
    return physical_end > address ? physical_end - address : 0;
  }
};

PhysicalStreamInfo AnalyzePhysicalStream(const std::vector<int>& room_addresses,
                                         int room_id,
                                         int known_region_end = -1) {
  PhysicalStreamInfo info;
  if (room_id < 0 || room_id >= static_cast<int>(room_addresses.size())) {
    return info;
  }

  info.address = room_addresses[room_id];
  if (info.address < 0) {
    return info;
  }

  int next_address = std::numeric_limits<int>::max();
  for (int other_room_id = 0;
       other_room_id < static_cast<int>(room_addresses.size());
       ++other_room_id) {
    if (other_room_id == room_id || room_addresses[other_room_id] < 0) {
      continue;
    }
    const int other_address = room_addresses[other_room_id];
    if (other_address == info.address) {
      info.shared = true;
    } else if (other_address > info.address) {
      next_address = std::min(next_address, other_address);
    }
  }

  if (known_region_end > info.address) {
    next_address = std::min(next_address, known_region_end);
  }
  if (next_address == std::numeric_limits<int>::max()) {
    return info;
  }

  // A stream cannot safely grow across a LoROM bank boundary even when the
  // next pointer happens to live in the following physical bank. The bank end
  // alone is not a physical data boundary, so fail closed unless an actual
  // pointer or a supplied region end bounds this bank.
  constexpr int kLoRomBankSize = 0x8000;
  const int bank_end = ((info.address / kLoRomBankSize) + 1) * kLoRomBankSize;
  if (next_address > bank_end) {
    return info;
  }
  info.physical_end = next_address;
  return info;
}

struct WaterDispatch {
  size_t fallback = 0;
  std::array<size_t, 4> handlers{};
};

absl::Status GetObjectPointerTablePc(const std::vector<uint8_t>& rom_data,
                                     int* table_pc,
                                     bool allow_compiled_inspection = false,
                                     int room_id = -1,
                                     WaterDispatch* dispatch = nullptr) {
  if (table_pc == nullptr) {
    return absl::InvalidArgumentError("table_pc pointer is null");
  }
  if (kRoomObjectPointer + 2 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError(
        "Object pointer table address is out of range");
  }

  const auto read_long = [&](size_t at) {
    return static_cast<uint32_t>(rom_data[at]) |
           (static_cast<uint32_t>(rom_data[at + 1]) << 8) |
           (static_cast<uint32_t>(rom_data[at + 2]) << 16);
  };
  uint32_t table_snes = read_long(kRoomObjectPointer);
  constexpr size_t kObjectLoaderHookPc = 0x8745;
  const uint8_t loader_opcode = rom_data[kObjectLoaderHookPc];
  // An unconditional JMP/JML can leave the original operand intact while
  // redirecting the load. No read-only fallback is known for these hooks.
  if (allow_compiled_inspection &&
      (loader_opcode == 0x4C || loader_opcode == 0x5C)) {
    return absl::FailedPreconditionError(
        "Unsupported compiled room-object loader jump");
  }
  // Oracle's D4 water loader replaces both original long loads with one JSL
  // and eight NOPs. The overwritten operand can look like a valid ROM address;
  // never interpret it as a table or admit this fallback to a save plan.
  if (loader_opcode == 0x22 || table_snes == 0xEAEAEA) {
    if (!allow_compiled_inspection) {
      return absl::FailedPreconditionError(
          "Compiled room-object hooks are read-only inspection inputs");
    }
    constexpr uint32_t kD4SelectObjectsSnes = 0x508000;
    constexpr size_t kD4SelectObjectsPc = 0x280000;
    constexpr size_t kD4FallbackSize = 13;
    // SelectObjects loads the room ID, then emits a 16-bit CMP/BEQ per
    // state room before the ordinary pointer load. Two-room versions select
    // either $26 or $37 second. Later versions select both, then $36.
    constexpr std::array<uint8_t, 4> kLoadRoomId = {0xAF, 0xA0, 0x00, 0x7E};
    constexpr size_t kRoomCheckSize = 5;
    std::array<int, 4> state_rooms = {};
    std::array<size_t, 4> branch_targets = {};
    size_t count = 0;
    size_t fallback_pc = kD4SelectObjectsPc + kLoadRoomId.size();
    if (fallback_pc <= rom_data.size() &&
        std::equal(kLoadRoomId.begin(), kLoadRoomId.end(),
                   rom_data.begin() + kD4SelectObjectsPc)) {
      while (count < state_rooms.size() &&
             fallback_pc + kRoomCheckSize <= rom_data.size() &&
             rom_data[fallback_pc] == 0xC9 && rom_data[fallback_pc + 2] == 0 &&
             rom_data[fallback_pc + 3] == 0xF0) {
        state_rooms[count] = rom_data[fallback_pc + 1];
        fallback_pc += kRoomCheckSize;
        branch_targets[count++] = fallback_pc + rom_data[fallback_pc - 1];
      }
    }
    // Branches must reach the known starts after the fallback, the 40-byte
    // dam handler and (if present) the 36-byte reservoir handler.
    const size_t dam_pc = fallback_pc + kD4FallbackSize;
    const size_t fourth_handler_pc = dam_pc + 40 + 36 + 28;
    // The fourth arm tail-calls a state selector. Do not interpret its table
    // as the ordinary stream: this room remains state-dependent below.
    const bool fourth_handler_valid =
        fourth_handler_pc + 4 <= rom_data.size() &&
        rom_data[fourth_handler_pc] == 0x5C &&
        (read_long(fourth_handler_pc + 1) & 0xFFFF) >= 0x8000 &&
        ((read_long(fourth_handler_pc + 1) >> 16) & 0x7F) < 0x7E &&
        SnesToPc(read_long(fourth_handler_pc + 1)) < rom_data.size();
    const bool supported_dispatch =
        state_rooms[0] == 0x25 && branch_targets[0] == dam_pc &&
        branch_targets[1] == dam_pc + 40 &&
        ((count == 2 && (state_rooms[1] == 0x26 || state_rooms[1] == 0x37)) ||
         (count == 3 && state_rooms[1] == 0x26 && state_rooms[2] == 0x37 &&
          branch_targets[2] == dam_pc + 40 + 36) ||
         (count == 4 && state_rooms[1] == 0x26 && state_rooms[2] == 0x37 &&
          state_rooms[3] == 0x36 && branch_targets[2] == dam_pc + 40 + 36 &&
          branch_targets[3] == fourth_handler_pc && fourth_handler_valid));
    if (kObjectLoaderHookPc + 12 > rom_data.size() ||
        rom_data[kObjectLoaderHookPc] != 0x22 ||
        read_long(kObjectLoaderHookPc + 1) != kD4SelectObjectsSnes ||
        !std::all_of(rom_data.begin() + kObjectLoaderHookPc + 4,
                     rom_data.begin() + kObjectLoaderHookPc + 12,
                     [](uint8_t byte) { return byte == 0xEA; }) ||
        !supported_dispatch ||
        fallback_pc + kD4FallbackSize > rom_data.size() ||
        rom_data[fallback_pc] != 0xBF || rom_data[fallback_pc + 4] != 0x85 ||
        rom_data[fallback_pc + 5] != 0xB8 ||
        rom_data[fallback_pc + 6] != 0xBF ||
        rom_data[fallback_pc + 10] != 0x85 ||
        rom_data[fallback_pc + 11] != 0xB7 ||
        rom_data[fallback_pc + 12] != 0x6B) {
      return absl::FailedPreconditionError(
          "Unsupported compiled room-object loader or D4 fallback");
    }
    table_snes = read_long(fallback_pc + 7);
    if (read_long(fallback_pc + 1) != table_snes + 1) {
      return absl::FailedPreconditionError(
          "Compiled D4 fallback object-table operands disagree");
    }
    if (dispatch && count == 4)
      *dispatch = {fallback_pc, branch_targets};
    // Dispatched rooms use runtime water-state-selected streams. The captured
    // ordinary table is not a substitute for selecting that state.
    if (std::find(state_rooms.begin(), state_rooms.begin() + count, room_id) !=
        state_rooms.begin() + count) {
      return absl::FailedPreconditionError(
          "D4 water room objects require an explicit runtime water state");
    }
  }
  const int room_count = ContiguousRoomPointerCount(rom_data);
  if ((table_snes & 0xFFFF) < 0x8000 || ((table_snes >> 16) & 0x7F) >= 0x7E ||
      (table_snes & 0xFFFF) + room_count * 3 > 0x10000) {
    return absl::FailedPreconditionError(
        "Object pointer table is not a mapped contiguous LoROM table");
  }
  const int pc = static_cast<int>(SnesToPc(table_snes));
  if (pc < 0 || pc + (room_count * 3) > static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Object pointer table is out of range");
  }

  *table_pc = pc;
  return absl::OkStatus();
}

uint32_t ReadRoomObjectAddressSnes(const std::vector<uint8_t>& rom_data,
                                   int table_pc, int room_id) {
  const int room_count = ResolveRoomCount(rom_data);
  if (room_id < 0 || room_id >= room_count) {
    return 0;
  }
  int ptr_off = table_pc + (room_id * 3);
  if (room_id >= kMaxOosrV1DungeonRooms) {
    // OOSR v2 rooms use the split object table, not the contiguous one.
    const auto layout = ResolveDungeonRoomLayout(rom_data);
    const auto slot = layout.ok() ? ResolveV2RoomObjectSlotPc(*layout, room_id)
                                  : std::nullopt;
    if (!slot.has_value()) {
      return 0;
    }
    ptr_off = static_cast<int>(*slot);
  }
  if (ptr_off < 0 || ptr_off + 2 >= static_cast<int>(rom_data.size())) {
    return 0;
  }
  return (static_cast<uint32_t>(rom_data[ptr_off + 2]) << 16) |
         (static_cast<uint32_t>(rom_data[ptr_off + 1]) << 8) |
         rom_data[ptr_off];
}

int ReadRoomObjectAddressPc(const std::vector<uint8_t>& rom_data, int table_pc,
                            int room_id) {
  const uint32_t snes = ReadRoomObjectAddressSnes(rom_data, table_pc, room_id);
  if ((snes & 0xFFFF) < 0x8000 || ((snes >> 16) & 0x7F) >= 0x7E) {
    return -1;
  }
  const int pc = static_cast<int>(SnesToPc(snes));
  return pc >= 0 && pc < static_cast<int>(rom_data.size()) ? pc : -1;
}

absl::StatusOr<PhysicalStreamInfo> GetObjectStreamInfo(
    const std::vector<uint8_t>& rom_data, int room_id,
    bool allow_compiled_inspection = false) {
  const int room_count = ResolveRoomCount(rom_data);
  if (room_id < 0 || room_id >= room_count) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  int table_pc = 0;
  RETURN_IF_ERROR(GetObjectPointerTablePc(rom_data, &table_pc,
                                          allow_compiled_inspection, room_id));

  std::vector<int> addresses(room_count, -1);
  for (int id = 0; id < room_count; ++id) {
    addresses[id] = ReadRoomObjectAddressPc(rom_data, table_pc, id);
  }
  const int hard_end = GetDungeonObjectDataRegionEnd(addresses[room_id]);
  PhysicalStreamInfo info = AnalyzePhysicalStream(addresses, room_id, hard_end);
  if (info.address < 0) {
    return absl::OutOfRangeError("Object stream pointer is out of range");
  }
  return info;
}

absl::Status GetSpritePointerTablePc(const std::vector<uint8_t>& rom_data,
                                     int* table_pc) {
  if (table_pc == nullptr) {
    return absl::InvalidArgumentError("table_pc pointer is null");
  }
  if (kRoomsSpritePointer + 1 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError(
        "Sprite pointer table address is out of range");
  }

  int table_snes = (0x09 << 16) | (rom_data[kRoomsSpritePointer + 1] << 8) |
                   rom_data[kRoomsSpritePointer];
  int pc = SnesToPc(table_snes);
  if (pc < 0 || pc + (kNumberOfRooms * 2) > static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Sprite pointer table is out of range");
  }

  *table_pc = pc;
  return absl::OkStatus();
}

int ReadRoomSpriteAddressPc(const std::vector<uint8_t>& rom_data, int table_pc,
                            int room_id) {
  const auto slot = ResolveRoomSpritePointerSlot(rom_data, table_pc, room_id);
  if (!slot.ok()) {
    return -1;
  }
  const int ptr_off = static_cast<int>(slot->slot_pc);
  if (ptr_off < 0 || ptr_off + 1 >= static_cast<int>(rom_data.size())) {
    return -1;
  }

  const uint16_t pointer =
      (static_cast<uint16_t>(rom_data[ptr_off + 1]) << 8) | rom_data[ptr_off];
  if (pointer < 0x8000) {
    return -1;
  }
  const int sprite_address = static_cast<int>(
      SnesToPc((static_cast<uint32_t>(slot->bank) << 16) | pointer));
  return sprite_address >= 0 &&
                 sprite_address < static_cast<int>(rom_data.size())
             ? sprite_address
             : -1;
}

absl::StatusOr<PhysicalStreamInfo> GetSpriteStreamInfo(
    const std::vector<uint8_t>& rom_data, int room_id) {
  ASSIGN_OR_RETURN(const auto room_layout, ResolveDungeonRoomLayout(rom_data));
  if (room_id < 0 || room_id >= room_layout.room_count) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  int table_pc = 0;
  RETURN_IF_ERROR(GetSpritePointerTablePc(rom_data, &table_pc));

  std::vector<int> addresses(room_layout.room_count, -1);
  for (int id = 0; id < room_layout.room_count; ++id) {
    addresses[id] = ReadRoomSpriteAddressPc(rom_data, table_pc, id);
  }
  int hard_end =
      std::min(static_cast<int>(rom_data.size()), kSpritesDataEndExclusive);
  if (room_layout.is_expanded() && addresses[room_id] >= 0) {
    const uint32_t split_tables[] = {
        room_layout.extra_room_count() > 0
            ? room_layout.extended_sprite_pointer_pc
            : 0u,
        room_layout.has_v2_tables() ? room_layout.v2_sprite_pointer_pc : 0u};
    for (const uint32_t table_pc_u32 : split_tables) {
      const int ext_spr_pc = static_cast<int>(table_pc_u32);
      if (ext_spr_pc > addresses[room_id] && ext_spr_pc < hard_end) {
        hard_end = ext_spr_pc;
      }
    }
  }
  PhysicalStreamInfo info = AnalyzePhysicalStream(addresses, room_id, hard_end);
  if (info.address < 0 || info.address >= hard_end) {
    return absl::OutOfRangeError("Sprite stream pointer is out of range");
  }
  return info;
}

int MeasureSpriteStreamSize(const std::vector<uint8_t>& rom_data,
                            int sprite_address, int hard_end) {
  if (sprite_address < 0 || sprite_address >= hard_end ||
      sprite_address >= static_cast<int>(rom_data.size())) {
    return 0;
  }

  int cursor = sprite_address + 1;  // Skip SortSprites mode byte.
  while (cursor < hard_end) {
    if (rom_data[cursor] == 0xFF) {
      ++cursor;  // Include terminator.
      break;
    }
    if (cursor + 2 >= hard_end) {
      cursor = hard_end;
      break;
    }
    cursor += 3;
  }

  return std::max(0, cursor - sprite_address);
}

absl::StatusOr<DungeonStreamWritePlan> PlanRelocateDungeonStream(
    const Rom& rom, int room_id, DungeonStreamKind expected_kind,
    const DungeonStreamLayout& layout, std::vector<uint8_t> encoded_stream) {
  if (layout.kind != expected_kind) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Room %d relocation layout has the wrong dungeon stream kind",
        room_id));
  }

  ASSIGN_OR_RETURN(const DungeonStreamInventory inventory,
                   InventoryDungeonStreams(rom, layout));
  ASSIGN_OR_RETURN(
      const DungeonStreamWritePlan plan,
      PlanDungeonStreamWrites(inventory, {{static_cast<uint32_t>(room_id),
                                           std::move(encoded_stream)}}));
  return plan;
}

absl::StatusOr<bool> DungeonStreamRequiresCopyOnWrite(
    const Rom& rom, int room_id, DungeonStreamKind expected_kind,
    const DungeonStreamLayout& layout, size_t replacement_size) {
  if (layout.kind != expected_kind) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Room %d save layout has the wrong dungeon stream kind", room_id));
  }
  if (room_id < 0 || (expected_kind == DungeonStreamKind::kPotItem &&
                      static_cast<uint32_t>(room_id) >= layout.pointer_count)) {
    return absl::OutOfRangeError(
        "Room ID is outside the dungeon stream layout");
  }

  ASSIGN_OR_RETURN(const DungeonStreamInventory inventory,
                   InventoryDungeonStreams(rom, layout));
  if (!inventory.ok()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Dungeon stream inventory has %zu issue(s); refusing an in-place "
        "save",
        inventory.issues.size()));
  }

  const DungeonStreamRecord* record = nullptr;
  if (static_cast<uint32_t>(room_id) < inventory.streams.size()) {
    record = &inventory.streams[room_id];
  } else if (expected_kind == DungeonStreamKind::kSprite &&
             room_id >= kNumberOfRooms) {
    for (const auto& reserved : inventory.reserved_streams) {
      if (reserved.room_id == static_cast<uint32_t>(room_id) &&
          reserved.valid && reserved.pointer_slot_pc != 0) {
        record = &reserved;
        break;
      }
    }
  } else if (expected_kind == DungeonStreamKind::kObject &&
             inventory.room_layout.has_value() &&
             inventory.room_layout->has_v2_tables() &&
             room_id >= kOosrV2RoomBase &&
             room_id < inventory.room_layout->room_count) {
    // OOSR v2 split-table object rooms ($0140..$014F) always relocate via COW
    // so packed streams and null-pointer v2 rooms are handled safely.
    return true;
  }
  if (record == nullptr) {
    return absl::OutOfRangeError(
        "Room ID is outside the dungeon stream layout");
  }

  const auto contains_room = [room_id](const std::vector<uint32_t>& owners) {
    return std::find(owners.begin(), owners.end(),
                     static_cast<uint32_t>(room_id)) != owners.end();
  };
  for (const auto& alias : inventory.aliases) {
    if (contains_room(alias.room_ids)) {
      return true;
    }
  }
  for (const auto& overlap : inventory.overlaps) {
    if (contains_room(overlap.first_room_ids) ||
        contains_room(overlap.second_room_ids)) {
      return true;
    }
  }

  const uint64_t replacement_end =
      static_cast<uint64_t>(record->data_pc) + replacement_size;
  for (const auto& [owner, range] : inventory.runtime_references) {
    if (owner != room_id && record->data_pc < range.end &&
        range.begin < replacement_end) {
      return true;
    }
  }
  const uint32_t bank_end = ((record->data_pc / 0x8000u) + 1u) * 0x8000u;
  const bool stays_in_declared_data =
      replacement_end <= bank_end &&
      std::any_of(inventory.layout.data_ranges.begin(),
                  inventory.layout.data_ranges.end(), [&](const auto& range) {
                    return range.begin <= record->data_pc &&
                           replacement_end <= range.end;
                  });
  return !stays_in_declared_data;
}

}  // namespace

bool HasCompiledRoomObjectHook(std::span<const uint8_t> rom_data) {
  constexpr size_t kObjectLoaderHookPc = 0x8745;
  if (kRoomObjectPointer + 2 >= static_cast<int>(rom_data.size())) {
    return false;
  }
  const uint8_t loader_opcode = rom_data[kObjectLoaderHookPc];
  const uint32_t table_snes =
      static_cast<uint32_t>(rom_data[kRoomObjectPointer]) |
      (static_cast<uint32_t>(rom_data[kRoomObjectPointer + 1]) << 8) |
      (static_cast<uint32_t>(rom_data[kRoomObjectPointer + 2]) << 16);
  return loader_opcode == 0x22 || table_snes == 0xEAEAEA;
}

absl::StatusOr<uint32_t> ResolveRoomObjectTableForAuthoring(const Rom& rom,
                                                            int room_id) {
  int table_pc = 0;
  RETURN_IF_ERROR(GetObjectPointerTablePc(rom.vector(), &table_pc,
                                          /*allow_compiled_inspection=*/false,
                                          room_id));
  return static_cast<uint32_t>(table_pc);
}

absl::StatusOr<uint32_t> ResolveRoomObjectTableForInspection(const Rom& rom,
                                                             int room_id) {
  int table_pc = 0;
  RETURN_IF_ERROR(GetObjectPointerTablePc(rom.vector(), &table_pc,
                                          /*allow_compiled_inspection=*/true,
                                          room_id));
  return static_cast<uint32_t>(table_pc);
}

absl::StatusOr<std::vector<WaterRoomObjects>> InspectD4WaterObjects(
    const Rom& rom, uint8_t flags) {
  const auto& data = rom.vector();
  WaterDispatch dispatch;
  int table = 0;
  RETURN_IF_ERROR(GetObjectPointerTablePc(data, &table, true, -1, &dispatch));
  if (!dispatch.fallback)
    return absl::FailedPreconditionError(
        "Water state needs the compiled four-room D4 selector");

  // Match the selector instructions first. Stream addresses and the plug
  // table are operands in this build, never offsets from a previous one.
  const auto at = [&](size_t pc, std::initializer_list<uint8_t> bytes) {
    return pc <= data.size() && bytes.size() <= data.size() - pc &&
           std::equal(bytes.begin(), bytes.end(), data.begin() + pc);
  };
  const auto read24 = [&](size_t pc) -> uint32_t {
    return data[pc] | (data[pc + 1] << 8) | (data[pc + 2] << 16);
  };
  const auto mapped = [&](uint32_t snes) {
    return (snes & 0x8000) && ((snes >> 16) & 0x7F) < 0x7E &&
           SnesToPc(snes) < data.size();
  };
  const auto [dam, reservoir, spillway, pool] = dispatch.handlers;
  // BEQ selects low water, BNE selects the open inlet. Each branch skips
  // one pointer load. The dam clears the inherited current in both paths.
  const auto gate = [&](size_t pc, uint8_t mask, uint8_t branch) {
    return at(pc, {0xAF, 0x11, 0xF4, 0x7E, 0x29, mask, branch, 0x0D});
  };
  if (!at(dam, {0xE2, 0x20, 0x64, 0xAD}) || !gate(dam + 4, 4, 0xF0) ||
      !at(dam + 25, {0x64, 0xAD}) || !at(reservoir, {0xE2, 0x20}) ||
      !gate(reservoir + 2, 4, 0xF0) || !at(spillway, {0xE2, 0x20}) ||
      !gate(spillway + 2, 0x10, 0xD0) ||
      !at(spillway + 23,
          {0xC2, 0x20, 0x4C, static_cast<uint8_t>(dispatch.fallback),
           static_cast<uint8_t>((dispatch.fallback >> 8) | 0x80)}))
    return absl::FailedPreconditionError("Unsupported D4 water gate selector");
  // Two 16-bit immediates write overlapping words at $B8 and $B7.
  const auto stream = [&](size_t pc) -> absl::StatusOr<uint32_t> {
    if (!at(pc, {0xC2, 0x20, 0xA9}) || !at(pc + 5, {0x85, 0xB8, 0xA9}) ||
        !at(pc + 10, {0x85, 0xB7, 0x6B}) || data[pc + 3] != data[pc + 9])
      return absl::FailedPreconditionError("Invalid D4 object pointer load");
    return data[pc + 8] | (data[pc + 9] << 8) | (data[pc + 4] << 16);
  };
  const bool high = flags & 4;
  const bool open = flags & 0x10;
  ASSIGN_OR_RETURN(auto dam_ptr, stream(dam + (high ? 12 : 27)));
  ASSIGN_OR_RETURN(auto reservoir_ptr, stream(reservoir + (high ? 10 : 23)));
  uint32_t spill_ptr = read24(table + 3 * 0x37);
  if (!open) {
    ASSIGN_OR_RETURN(spill_ptr, stream(spillway + 10));
  }

  // The Center Pool tail-calls a separate table scan. Verify the single
  // entry, SRAM test, selected pointer and fallback before trusting it.
  const size_t select = SnesToPc(read24(pool + 1));
  if (!at(select, {0xDA, 0x5A, 0xA2, 0, 0, 0xBF}) ||
      select + 83 > data.size() || !mapped(read24(select + 6)))
    return absl::FailedPreconditionError("Unsupported D4 Center Pool selector");
  const uint32_t rows = read24(select + 6);
  const size_t row = SnesToPc(rows);
  if (!at(row, {0x36, 0, 0x20, 0x20}) || !at(row + 7, {0xFF, 0xFF}) ||
      !at(select + 9, {0xC9, 0xFF, 0xFF, 0xF0, 0x36, 0xCF, 0xA0, 0, 0x7E, 0xD0,
                       0x16, 0xE2, 0x20, 0xBF}) ||
      read24(select + 23) != rows + 3 ||
      !at(select + 26, {0x48, 0xAF, 0x11, 0xF4, 0x7E, 0x3F}) ||
      read24(select + 32) != rows + 2 ||
      !at(select + 35, {0xC3, 1, 0xF0, 0x0B, 0x68, 0xC2, 0x20, 0x8A, 0x18, 0x69,
                        7, 0, 0xAA, 0x80, 0xD3, 0x68, 0xC2, 0x20, 0xBF}) ||
      read24(select + 54) != rows + 4 || !at(select + 57, {0x85, 0xB7, 0xBF}) ||
      read24(select + 60) != rows + 5 ||
      !at(select + 63, {0x85, 0xB8, 0x7A, 0xFA, 0x6B, 0x7A, 0xFA}) ||
      !std::equal(data.begin() + dispatch.fallback,
                  data.begin() + dispatch.fallback + 13,
                  data.begin() + select + 70))
    return absl::FailedPreconditionError("Unsupported D4 Center Pool table");
  const bool drained = flags & data[row + 2];
  const uint32_t pool_ptr = read24(drained ? row + 4 : table + 3 * 0x36);
  std::vector<WaterRoomObjects> rooms;
  const auto add = [&](int id, const char* state,
                       uint32_t ptr) -> absl::Status {
    if (!mapped(ptr))
      return absl::OutOfRangeError("D4 stream pointer outside ROM");
    const uint32_t pc = SnesToPc(ptr);
    const size_t bound =
        std::min<size_t>(0x8000 - (pc & 0x7FFF), data.size() - pc);
    ASSIGN_OR_RETURN(auto extent,
                     InspectDungeonObjectBytes(
                         std::span<const uint8_t>(data.data() + pc, bound),
                         RomHasExpandedObjectTable(data)));
    rooms.push_back({id, state, pc, extent.size});
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(add(0x25, high ? "high" : "low", dam_ptr));
  RETURN_IF_ERROR(add(0x26, high ? "high" : "low", reservoir_ptr));
  RETURN_IF_ERROR(add(0x36, drained ? "drained" : "full", pool_ptr));
  RETURN_IF_ERROR(add(0x37, open ? "open" : "closed", spill_ptr));
  return rooms;
}

RoomSize CalculateRoomSize(Rom* rom, int room_id) {
  RoomSize room_size{};
  if (!rom || !rom->is_loaded() || rom->size() == 0 || room_id < 0 ||
      room_id >= ResolveRoomCount(rom->vector())) {
    return room_size;
  }

  const auto& rom_data = rom->vector();
  int table_pc = 0;
  if (!GetObjectPointerTablePc(rom_data, &table_pc, true, room_id).ok()) {
    return room_size;
  }
  room_size.room_size_pointer =
      ReadRoomObjectAddressSnes(rom_data, table_pc, room_id);

  auto stream_info = GetObjectStreamInfo(rom_data, room_id, true);
  if (!stream_info.ok() || stream_info->shared) {
    return room_size;
  }
  room_size.room_size = stream_info->capacity();
  return room_size;
}

// Loads a room from the ROM.
// ASM: Bank 01, Underworld_LoadRoom ($01873A)
Room LoadRoomFromRom(Rom* rom, int room_id) {
  return LoadRoomFromRom(rom, room_id, nullptr, false);
}

Room LoadRoomFromRom(Rom* rom, int room_id,
                     const ExpandedEntityCatalog* catalog,
                     bool expanded_object_records) {
  // Use the header loader to get the base room with properties
  // ASM: JSR Underworld_LoadHeader ($01873A)
  Room room = LoadRoomHeaderFromRom(rom, room_id);
  room.SetExpandedEntityCatalog(catalog);
  room.SetExpandedObjectRecordsEnabled(expanded_object_records);

  // Load additional room features
  //
  // USDASM ground truth: LoadAndBuildRoom ($01:873A) draws the variable-length
  // room object stream first (RoomDraw_DrawAllObjects), then draws pushable
  // blocks ($7EF940) and torches ($7EFB40). These "special" objects are not
  // part of the room object stream and must not be saved into it.
  room.LoadObjects();
  if (!room.object_load_status().ok()) {
    return room;
  }
  room.LoadChests();
  room.LoadPotItems();
  room.LoadTorches();
  room.LoadBlocks();
  room.LoadPits();

  room.SetLoaded(true);
  room.ClearSaveDirtyState();
  room.ClearCustomCollisionDirty();
  room.ClearWaterFillDirty();
  return room;
}

Room LoadRoomFromRomWithObjectStream(Rom* rom, int room_id,
                                     absl::Span<const uint8_t> encoded_stream,
                                     const ExpandedEntityCatalog* catalog,
                                     bool expanded_object_records) {
  // The header, chests, pots, torches, blocks and pits are the saved room's;
  // only the object stream (floors, layout, objects, doors) is replaced. This
  // matches a game-side selector that swaps the object pointer before the draw.
  Room room = LoadRoomHeaderFromRom(rom, room_id);
  room.SetExpandedEntityCatalog(catalog);
  room.SetExpandedObjectRecordsEnabled(expanded_object_records);
  room.LoadObjectsFromEncodedStream(encoded_stream);
  room.LoadChests();
  room.LoadPotItems();
  room.LoadTorches();
  room.LoadBlocks();
  room.LoadPits();

  room.SetLoaded(true);
  room.ClearSaveDirtyState();
  room.ClearCustomCollisionDirty();
  room.ClearWaterFillDirty();
  return room;
}

Room LoadRoomHeaderFromRom(Rom* rom, int room_id) {
  Room room(room_id, rom);

  if (!rom || !rom->is_loaded() || rom->size() == 0 || room_id < 0 ||
      room_id >= ResolveRoomCount(rom->vector())) {
    return room;
  }

  int header_location;
  const auto& bytes = rom->vector();
  if (Oosr2RoomInspection::HasDescriptor(bytes)) {
    const auto layout = ResolveDungeonRoomLayout(bytes);
    if (!layout.ok())
      return room;
    // OOSR2_LoadHeaderPtr replaces the operand at $01:B5DC with a JSL.
    // Rooms 0x140..0x14F use the split table at $22:FE00; rooms 0x000..0x13F
    // index the contiguous Bank-$22 table at $22:8000.
    const auto v2_slot = ResolveV2RoomHeaderSlotPc(*layout, room_id);
    const size_t slot =
        v2_slot.has_value() ? *v2_slot : (0x110000 + 2 * room_id);
    if (slot + 2 > bytes.size())
      return room;
    const uint16_t word = internal::ReadRoomLayoutLe16(bytes, slot);
    uint32_t pc;
    if (!internal::TryResolveRoomLayoutLoRomSpan(bytes, 0x220000u | word, 14,
                                                 &pc))
      return room;
    header_location = pc;
  } else {
    if (bytes.size() <= kRoomHeaderPointerBank ||
        bytes.size() < kRoomHeaderPointer + 3)
      return room;
    const uint32_t table = bytes[kRoomHeaderPointer] |
                           (bytes[kRoomHeaderPointer + 1] << 8) |
                           (bytes[kRoomHeaderPointer + 2] << 16);
    const size_t slot = SnesToPc(table) + 2 * room_id;
    if (slot + 2 > bytes.size())
      return room;
    const uint16_t word = internal::ReadRoomLayoutLe16(bytes, slot);
    // Tests can place a legacy header at PC zero; unused expanded slots cannot.
    if (room_id >= kNumberOfRooms && word < 0x8000)
      return room;
    header_location = SnesToPc((bytes[kRoomHeaderPointerBank] << 16) | word);
    if (static_cast<size_t>(header_location) + 14 > bytes.size())
      return room;
  }

  const uint8_t header_byte0 = rom->data()[header_location];
  room.SetLayer2Mode(Layer2ModeFromHeaderByte(header_byte0));
  room.SetLayerMerging(LayerMergeFromHeaderByte(header_byte0));
  room.SetBg2(Background2FromHeaderByte(header_byte0));
  room.SetCollision((CollisionKey)((header_byte0 >> 2) & 0x07));
  room.SetIsLight(IsDarkRoomHeaderByte(header_byte0));
  room.SetIsDark(IsDarkRoomHeaderByte(header_byte0));

  // USDASM grounding (bank_01.asm LoadRoomHeader, e.g. $01:B61B):
  // The room header stores an 8-bit "palette set ID" (0-71 in vanilla), which
  // is later multiplied by 4 to index UnderworldPaletteSets. Do NOT truncate to
  // 6 bits: IDs 0x40-0x47 are valid and were previously corrupted by & 0x3F.
  room.SetPalette(rom->data()[header_location + 1]);
  room.SetBlockset((rom->data()[header_location + 2]));
  room.SetSpriteset((rom->data()[header_location + 3]));
  room.SetEffect((EffectKey)((rom->data()[header_location + 4])));
  room.SetTag1((TagKey)((rom->data()[header_location + 5])));
  room.SetTag2((TagKey)((rom->data()[header_location + 6])));

  room.SetStaircasePlane(0, ((rom->data()[header_location + 7] >> 2) & 0x03));
  room.SetStaircasePlane(1, ((rom->data()[header_location + 7] >> 4) & 0x03));
  room.SetStaircasePlane(2, ((rom->data()[header_location + 7] >> 6) & 0x03));
  room.SetStaircasePlane(3, ((rom->data()[header_location + 8]) & 0x03));

  room.SetHolewarp((rom->data()[header_location + 9]));
  room.SetStaircaseRoom(0, (rom->data()[header_location + 10]));
  room.SetStaircaseRoom(1, (rom->data()[header_location + 11]));
  room.SetStaircaseRoom(2, (rom->data()[header_location + 12]));
  room.SetStaircaseRoom(3, (rom->data()[header_location + 13]));

  if (auto msg_pc = ResolveRoomMessageIdPc(rom->vector(), room_id);
      msg_pc.ok()) {
    uint16_t msg_val = (rom->data()[*msg_pc + 1] << 8) | rom->data()[*msg_pc];
    room.SetMessageId(msg_val);
  }

  int hpos = header_location;
  uint8_t b = rom->data()[hpos];

  room.SetLayer2Mode(Layer2ModeFromHeaderByte(b));
  room.SetLayerMerging(LayerMergeFromHeaderByte(b));
  room.SetIsDark(IsDarkRoomHeaderByte(b));
  hpos++;
  // Skip palette byte here - already set by SetPalette() from the primary
  // header table above (line ~329). The old SetPaletteDirect wrote to a
  // separate dead-code member; now palette_ is unified.
  hpos++;

  room.SetBackgroundTileset(rom->data()[hpos]);
  hpos++;

  room.SetSpriteTileset(rom->data()[hpos]);
  hpos++;

  room.SetLayer2Behavior(rom->data()[hpos]);
  hpos++;

  room.SetTag1Direct((TagKey)rom->data()[hpos]);
  hpos++;

  room.SetTag2Direct((TagKey)rom->data()[hpos]);
  hpos++;

  b = rom->data()[hpos];

  room.SetPitsTargetLayer((uint8_t)(b & 0x03));
  room.SetStair1TargetLayer((uint8_t)((b >> 2) & 0x03));
  room.SetStair2TargetLayer((uint8_t)((b >> 4) & 0x03));
  room.SetStair3TargetLayer((uint8_t)((b >> 6) & 0x03));
  hpos++;
  room.SetStair4TargetLayer((uint8_t)(rom->data()[hpos] & 0x03));
  hpos++;

  room.SetPitsTarget(rom->data()[hpos]);
  hpos++;
  room.SetStair1Target(rom->data()[hpos]);
  hpos++;
  room.SetStair2Target(rom->data()[hpos]);
  hpos++;
  room.SetStair3Target(rom->data()[hpos]);
  hpos++;
  room.SetStair4Target(rom->data()[hpos]);

  room.ClearSaveDirtyState();
  room.ClearCustomCollisionDirty();
  room.ClearWaterFillDirty();
  // Note: We do NOT set is_loaded_ to true here, as this is just the header
  return room;
}

Room::Room(int room_id, Rom* rom, GameData* game_data)
    : room_id_(room_id),
      rom_(rom),
      game_data_(game_data),
      dungeon_state_(std::make_unique<EditorDungeonState>(rom, game_data)) {}

Room::Room() = default;
Room::~Room() = default;
Room::Room(Room&&) = default;
Room& Room::operator=(Room&&) = default;

Room::MetadataSnapshot Room::CaptureMetadataSnapshot() const {
  return {.palette = palette_,
          .blockset = blockset_,
          .spriteset = spriteset_,
          .layout = layout_id_,
          .floor1 = floor1_graphics_,
          .floor2 = floor2_graphics_,
          .message = message_id_,
          .bg2 = bg2_,
          .layer2_mode = layer2_mode_,
          .layer_merging = layer_merging_,
          .is_dark = is_dark_,
          .is_light = is_light_,
          .collision = collision_,
          .effect = effect_,
          .tag1 = tag1_,
          .tag2 = tag2_,
          .holewarp = holewarp_,
          .pit_target_layer = pits_.target_layer,
          .staircase_rooms = {staircase_rooms_[0], staircase_rooms_[1],
                              staircase_rooms_[2], staircase_rooms_[3]},
          .staircase_planes = {staircase_plane_[0], staircase_plane_[1],
                               staircase_plane_[2], staircase_plane_[3]}};
}

void Room::RestoreMetadataSnapshot(const MetadataSnapshot& snapshot) {
  SetPalette(snapshot.palette);
  SetBlockset(snapshot.blockset);
  SetSpriteset(snapshot.spriteset);
  SetLayoutId(snapshot.layout);
  set_floor1(snapshot.floor1);
  set_floor2(snapshot.floor2);
  SetMessageId(snapshot.message);

  // SetBg2 intentionally normalizes the authoring choice. Undo restores the
  // original state instead, including the BG2 mode hidden by the dark flag.
  if (bg2_ != snapshot.bg2 || layer2_mode_ != snapshot.layer2_mode ||
      layer_merging_ != snapshot.layer_merging ||
      is_dark_ != snapshot.is_dark || is_light_ != snapshot.is_light) {
    bg2_ = snapshot.bg2;
    layer2_mode_ = snapshot.layer2_mode;
    layer_merging_ = snapshot.layer_merging;
    is_dark_ = snapshot.is_dark;
    is_light_ = snapshot.is_light;
    MarkHeaderDirty();
    MarkGraphicsDirty();
  }

  SetCollision(snapshot.collision);
  SetEffect(snapshot.effect);
  SetTag1(snapshot.tag1);
  SetTag2(snapshot.tag2);
  SetHolewarp(snapshot.holewarp);
  SetPitsTargetLayer(snapshot.pit_target_layer);
  for (int index = 0; index < 4; ++index) {
    SetStaircaseRoom(index, snapshot.staircase_rooms[index]);
    SetStaircasePlane(index, snapshot.staircase_planes[index]);
  }
}

absl::StatusOr<std::optional<CompiledWallProfile>>
Room::ResolveActiveWallProfile() const {
  if (!rom_ || !rom_->is_loaded()) {
    return std::optional<CompiledWallProfile>(std::nullopt);
  }
  switch (wall_kit_preview_mode_) {
    case WallKitPreviewMode::kDisabled:
      return std::optional<CompiledWallProfile>(std::nullopt);
    case WallKitPreviewMode::kForcedProfile:
      return ReadCompiledWallProfileById(*rom_, forced_wall_kit_profile_id_,
                                         blockset_);
    case WallKitPreviewMode::kCustomProfile:
      return custom_wall_profile_override_;
    case WallKitPreviewMode::kAuto:
    default: {
      if (room_id_ < 0 || room_id_ >= ResolveRoomCount(rom_->vector())) {
        return std::optional<CompiledWallProfile>(std::nullopt);
      }
      auto metadata = LoadWallKitMetadata(*rom_);
      if (!metadata.ok()) {
        return metadata.status();
      }
      std::optional<CompiledWallProfile> profile;
      if (metadata->has_value()) {
        if (abyss_world_preview_) {
          if (const auto id = room_preview_rules::CompiledAbyssProfile(
                  rom_->vector(), **metadata, room_id_)) {
            return (*metadata)->ResolveProfile(*rom_, *id, blockset_, room_id_,
                                               /*abyss_world=*/true,
                                               /*skip_header_overrides=*/true);
          }
        }
        ASSIGN_OR_RETURN(profile,
                         (*metadata)->ResolveRoom(*rom_, room_id_, blockset_,
                                                  abyss_world_preview_));
      } else {
        profile = project_wall_profile_fallback_;
      }
      if (profile && profile->primary_world_override && !abyss_world_preview_ &&
          !abyss_style_preview_) {
        const auto& patch = *profile->primary_world_override;
        if (patch.room_id == room_id_) {
          for (const auto& [index, word] : patch.palette_words) {
            if (index >= profile->expanded_palette_words.size()) {
              return absl::FailedPreconditionError(
                  "Room palette override exceeds expanded palette");
            }
            profile->expanded_palette_words[index] = word;
          }
          for (const auto& [object, words] : patch.class_words)
            profile->class_words[object] = words;
          for (const auto& [sheet, pixels] : patch.sheets)
            profile->sheet_overrides[sheet] = pixels;
        }
      }
      return profile;
    }
  }
}

absl::Status Room::ResolveWallProfileOverrideForDraw(
    bool* has_override, std::optional<CompiledWallProfile>* out) const {
  if (has_override != nullptr) {
    *has_override = false;
  }
  if (out != nullptr) {
    out->reset();
  }
  if (compiled_wall_profile_loaded_) {
    if (!compiled_wall_profile_status_.ok()) {
      return compiled_wall_profile_status_;
    }
    if (has_override != nullptr) {
      *has_override = true;
    }
    if (out != nullptr) {
      *out = compiled_wall_profile_;
    }
    return absl::OkStatus();
  }
  if (wall_kit_preview_mode_ != WallKitPreviewMode::kAuto ||
      project_wall_profile_fallback_.has_value()) {
    auto resolved = ResolveActiveWallProfile();
    if (!resolved.ok()) {
      return resolved.status();
    }
    if (has_override != nullptr) {
      *has_override = true;
    }
    if (out != nullptr) {
      *out = std::move(*resolved);
    }
  }
  return absl::OkStatus();
}

uint8_t Room::EffectiveBlockset() const {
  if (compiled_wall_profile_loaded_) {
    return compiled_wall_profile_ && compiled_wall_profile_->blockset !=
                                         DungeonWallKitMetadata::kNoOverride
               ? compiled_wall_profile_->blockset
               : blockset_;
  }
  const auto compiled = ResolveActiveWallProfile();
  if (compiled.ok() && compiled->has_value() &&
      (*compiled)->blockset != DungeonWallKitMetadata::kNoOverride) {
    return (*compiled)->blockset;
  }
  return blockset_;
}

int Room::ResolveDungeonPaletteId() const {
  return ResolveDungeonPaletteIdFor(palette_);
}

std::optional<uint8_t> Room::WallKitPaletteSelector() const {
  if (compiled_wall_profile_loaded_) {
    if (compiled_wall_profile_ && compiled_wall_profile_->palette !=
                                      DungeonWallKitMetadata::kNoOverride) {
      return compiled_wall_profile_->palette;
    }
    return std::nullopt;
  }
  const auto compiled = ResolveActiveWallProfile();
  if (compiled.ok() && compiled->has_value() &&
      (*compiled)->palette != DungeonWallKitMetadata::kNoOverride) {
    return (*compiled)->palette;
  }
  return std::nullopt;
}

bool Room::HasWallKitExpandedPalette() const {
  const auto has_words = [](const std::optional<CompiledWallProfile>& profile) {
    return profile.has_value() &&
           profile->expanded_palette_words.size() ==
               DungeonWallKitMetadata::kExpandedPaletteWordCount;
  };
  if (compiled_wall_profile_loaded_) {
    return has_words(compiled_wall_profile_);
  }
  const auto compiled = ResolveActiveWallProfile();
  return compiled.ok() && has_words(*compiled);
}

bool Room::HasWallKitPaletteOverride() const {
  return rom_ != nullptr &&
         (WallKitPaletteSelector().has_value() || HasWallKitExpandedPalette());
}

gfx::SnesPalette Room::ResolveActiveDungeonPalette() const {
  if (dungeon_palette_override_.has_value() &&
      !dungeon_palette_override_->empty()) {
    gfx::SnesPalette palette = *dungeon_palette_override_;
    ApplyBackgroundPaletteOverrides(background_palette_overrides_, &palette);
    return palette;
  }
  std::optional<CompiledWallProfile> active_profile;
  if (compiled_wall_profile_loaded_) {
    active_profile = compiled_wall_profile_;
  } else {
    auto resolved = ResolveActiveWallProfile();
    if (resolved.ok()) {
      active_profile = std::move(*resolved);
    }
  }
  if (active_profile.has_value() &&
      active_profile->expanded_palette_words.size() ==
          DungeonWallKitMetadata::kExpandedPaletteWordCount) {
    gfx::SnesPalette palette;
    for (const uint16_t word : active_profile->expanded_palette_words) {
      palette.AddColor(gfx::SnesColor(word));
    }
    ApplyBackgroundPaletteOverrides(background_palette_overrides_, &palette);
    return palette;
  }
  // Keep the generated palette separate from an explicit palette edit, so
  // entering and leaving an alternate world cannot overwrite the edit.
  if (abyss_style_preview_ && !abyss_style_preview_->palette.empty() &&
      !palette_preview_) {
    auto palette = abyss_style_preview_->palette;
    ApplyBackgroundPaletteOverrides(background_palette_overrides_, &palette);
    return palette;
  }
  if (!game_data_ || game_data_->palette_groups.dungeon_main.empty()) {
    return {};
  }
  const int palette_id = ResolveRenderPaletteId();
  const auto& dungeon_main = game_data_->palette_groups.dungeon_main;
  if (palette_id < 0 ||
      static_cast<size_t>(palette_id) >= dungeon_main.size()) {
    return {};
  }
  gfx::SnesPalette palette = dungeon_main[palette_id];
  ApplyBackgroundPaletteOverrides(background_palette_overrides_, &palette);
  return palette;
}

int Room::ResolveDungeonPaletteIdFor(uint8_t header_palette) const {
  if (!game_data_ || !rom_)
    return 0;
  const auto& group = game_data_->palette_groups.dungeon_main;
  const int num_palettes = static_cast<int>(group.size());
  if (num_palettes == 0)
    return 0;

  const std::optional<uint8_t> override_palette = WallKitPaletteSelector();
  int id = header_palette;
  if (override_palette.has_value()) {
    const auto word =
        rom_->ReadWord(kDungeonPalettePointerTable + *override_palette);
    if (word.ok()) {
      id = word.value() / kDungeonPaletteBytes;
    }
  } else if (header_palette < game_data_->paletteset_ids.size() &&
             !game_data_->paletteset_ids[header_palette].empty()) {
    const auto offset = game_data_->paletteset_ids[header_palette][0];
    const auto word = rom_->ReadWord(kDungeonPalettePointerTable + offset);
    if (word.ok()) {
      id = word.value() / kDungeonPaletteBytes;
    }
  }
  if (id < 0 || id >= num_palettes)
    id = 0;
  return id;
}

RoomLayerRegisters Room::GameLayerRegisters(uint16_t room_flags) const {
  // The merge type is what the editor edits; for dark rooms it is the
  // placeholder 8 and layer2_mode_ keeps the header's BGACT.
  const bool dark = layer_merging_.ID == 8;
  const uint8_t bgact = dark ? layer2_mode_ : layer_merging_.ID;
  return DeriveRoomLayerRegisters(bgact, dark, static_cast<int>(effect_),
                                  static_cast<int>(tag2_), tile_objects_,
                                  room_flags);
}

void Room::LoadRoomGraphics(std::optional<uint8_t> entrance_blockset) {
  if (!game_data_) {
    LOG_DEBUG("Room", "GameData not set for room %d", room_id_);
    return;
  }

  // Header-only Room fixtures have no ROM capability. Initialized render
  // requests still decode and refuse malformed compiled metadata.
  const auto compiled = ResolveActiveWallProfile();
  compiled_wall_profile_loaded_ = true;
  compiled_wall_profile_status_ = compiled.status();
  compiled_wall_profile_ = compiled.ok() ? *compiled : std::nullopt;
  if (!compiled.ok()) {
    std::fill(current_gfx16_.begin(), current_gfx16_.end(), 0);
    LOG_ERROR("Room", "%s", compiled.status().ToString().c_str());
    return;
  }
  // Use render-local rows. SetBlockset/SetPalette would dirty the saved room
  // and SetRenderEntranceBlockset would leak the alternate main row on exit.
  const auto* header =
      abyss_world_preview_ && abyss_style_preview_ &&
              abyss_style_preview_->header &&
              wall_kit_preview_mode_ == WallKitPreviewMode::kAuto &&
              compiled_wall_profile_ && compiled_wall_profile_->profile_id == 4
          ? &*abyss_style_preview_->header
          : nullptr;
  if (header) {
    compiled_wall_profile_->blockset = header->secondary_blockset;
    if (!palette_preview_ &&
        header->palette < game_data_->paletteset_ids.size())
      compiled_wall_profile_->palette =
          game_data_->paletteset_ids[header->palette][0];
  }
  const uint8_t render_blockset =
      compiled_wall_profile_ && compiled_wall_profile_->blockset != 0xFF
          ? compiled_wall_profile_->blockset
          : blockset_;
  const auto& room_gfx = game_data_->room_blockset_ids;
  const auto& sprite_gfx = game_data_->spriteset_ids;
  const uint8_t requested_main_blockset =
      header ? header->main_blockset
             : entrance_blockset.value_or(render_entrance_blockset_);
  // The game takes the main blockset ($0AA1) from the entrance the dungeon
  // was entered through, never from the room header. Without an explicit
  // entrance, use the room's dungeon default (room_default_entrance.h); the
  // header byte ($0AA2, the room's secondary set) is the last resort.
  const auto resolution = ResolveRoomMainBlockset(
      room_id_, blockset_, requested_main_blockset, *game_data_);
  const uint8_t main_blockset = resolution.main_blockset;
  if (resolution.source == RoomMainBlocksetSource::kZeroFallback) {
    LOG_WARN("Room",
             "Room %d: invalid main fallback blockset %d; using main group 0",
             room_id_, blockset_);
  }
  if (requested_main_blockset != 0xFF &&
      requested_main_blockset >= game_data_->main_blockset_ids.size()) {
    LOG_WARN("Room",
             "Room %d: entrance main blockset %d out of range; using %d",
             room_id_, requested_main_blockset, main_blockset);
  }
  if (compiled_wall_profile_ && compiled_wall_profile_->slot6_high_palette &&
      main_blockset >= 0x20) {
    compiled_wall_profile_status_ = absl::FailedPreconditionError(
        "Compiled wall-kit mask requires an underworld entrance main group");
    std::fill(current_gfx16_.begin(), current_gfx16_.end(), 0);
    return;
  }
  resolved_main_blockset_ = main_blockset;

  LOG_DEBUG("Room",
            "Room %d: room_blockset=%d, main_blockset=%d, spriteset=%d, "
            "palette=%d",
            room_id_, blockset_, main_blockset, spriteset_, palette_);

  for (int i = 0; i < 8; i++) {
    blocks_[i] = game_data_->main_blockset_ids[main_blockset][i];
    if (i >= 3 && i <= 6 && render_blockset < room_gfx.size()) {
      const uint8_t room_sheet = room_gfx[render_blockset][i - 3];
      if (room_sheet != 0) {
        blocks_[i] = room_sheet;
      }
    }
  }
  if (render_blockset >= room_gfx.size()) {
    LOG_WARN("Room", "Room %d: room blockset %d out of range; skipped $0AA2",
             room_id_, render_blockset);
  }

  blocks_[8] = 115 + 0;  // Static Sprites Blocksets (fairy,pot,ect...)
  blocks_[9] = 115 + 10;
  blocks_[10] = 115 + 6;
  blocks_[11] = 115 + 7;
  const size_t sprite_gfx_index = sprite_graphics_row();
  if (sprite_gfx_index < sprite_gfx.size()) {
    for (int i = 0; i < 4; i++) {
      blocks_[12 + i] =
          static_cast<uint8_t>(sprite_gfx[sprite_gfx_index][i] + 115);
    }
  } else {
    LOG_WARN("Room",
             "Room %d: spriteset %d out of range; clearing sprite sheets",
             room_id_, spriteset_);
    for (int i = 0; i < 4; i++) {
      blocks_[12 + i] = 0;
    }
  }  // 12-15 sprites

  LOG_DEBUG("Room", "Sheet IDs BG[0-7]: %d %d %d %d %d %d %d %d", blocks_[0],
            blocks_[1], blocks_[2], blocks_[3], blocks_[4], blocks_[5],
            blocks_[6], blocks_[7]);
}

void Room::EnsureObjectsLoaded() {
  if (objects_loaded_) {
    return;
  }
  LoadObjects();
}

void Room::EnsureSpritesLoaded() {
  if (sprites_loaded_) {
    return;
  }
  LoadSprites();
}

void Room::EnsurePotItemsLoaded() {
  if (pot_items_loaded_) {
    return;
  }
  LoadPotItems();
}

void Room::ReloadGraphics(std::optional<uint8_t> entrance_blockset) {
  if (entrance_blockset.has_value()) {
    SetRenderEntranceBlockset(*entrance_blockset);
  }
  EnsureObjectsLoaded();
  MarkGraphicsDirty();
  MarkLayoutDirty();
  MarkObjectsDirty();
  RenderRoomGraphics();
}

void Room::PrepareForRender(std::optional<uint8_t> entrance_blockset) {
  if (entrance_blockset.has_value()) {
    SetRenderEntranceBlockset(*entrance_blockset);
  }
  EnsureObjectsLoaded();
  // Graphics-group editors can change shared assignments without a room edit.
  // Resolve IDs before checking pixel revisions so all previews stay current.
  const auto previous_blocks = blocks_;
  const auto previous_main = resolved_main_blockset_;
  const auto previous_profile = compiled_wall_profile_;
  LoadRoomGraphics();
  if (blocks_ != previous_blocks || resolved_main_blockset_ != previous_main ||
      compiled_wall_profile_ != previous_profile) {
    MarkGraphicsDirty();
  }
  // An unsaved graphics edit to a sheet this room shows.
  if (SourceSheetsChanged()) {
    MarkGraphicsDirty();
  }

  auto& bg1_bmp = bg1_buffer_.bitmap();
  auto& bg2_bmp = bg2_buffer_.bitmap();
  if (dirty_state_.graphics || dirty_state_.objects || dirty_state_.layout ||
      dirty_state_.textures || !bg1_bmp.is_active() || bg1_bmp.width() == 0 ||
      !bg2_bmp.is_active() || bg2_bmp.width() == 0) {
    RenderRoomGraphics();
  }
}

void Room::ApplyBackgroundPaletteOverrides(
    const std::map<uint8_t, uint16_t>& overrides,
    gfx::SnesPalette* dungeon_palette) {
  if (dungeon_palette == nullptr) {
    return;
  }
  for (const auto& [cgram_index, bgr555] : overrides) {
    const int row = cgram_index / 16;
    const int col = cgram_index % 16;
    if (row < 2 || row > 7 || col == 0) {
      continue;
    }
    const size_t index = static_cast<size_t>((row - 2) * 15 + (col - 1));
    if (index < dungeon_palette->size()) {
      (*dungeon_palette)[index] = gfx::SnesColor(bgr555);
    }
  }
}

int Room::BackgroundPaletteOffset(int block) const {
  // USDASM grounding (bank_00.asm LoadBackgroundGraphics):
  // The engine expands 3BPP graphics to 4BPP in two modes:
  // - Left palette: plane3 = 0 (pixel values 0-7).
  // - Right palette: plane3 = OR(planes0..2), so non-zero pixels get bit3=1
  //   (pixel values 1-7 become 9-15; 0 remains 0/transparent).
  //
  // For background graphics sets, the game selects Left/Right based on the
  // active main graphics group ($0AA1) and the slot index ($0F).
  // InitializeTilesets starts $0F at 7 for destination block 0 and decrements
  // it through destination block 7, so the runtime slot is 7 - block. For UW
  // groups (< $20), runtime slots 4-7 use Right; for OW groups (>= $20), the
  // Right runtime slots are {2,3,4,7}.
  const uint8_t active_main_blockset =
      resolved_main_blockset_ != 0xFF
          ? resolved_main_blockset_
          : (render_entrance_blockset_ != 0xFF ? render_entrance_blockset_
                                               : blockset_);
  return DungeonBackgroundPaletteOffset(active_main_blockset, block);
}

void Room::CopyRoomGraphicsToBuffer() {
  if (!rom_ || !rom_->is_loaded()) {
    LOG_DEBUG("Room", "CopyRoomGraphicsToBuffer: ROM not loaded");
    return;
  }

  if (!game_data_) {
    LOG_DEBUG("Room", "CopyRoomGraphicsToBuffer: GameData not set");
    return;
  }
  auto* gfx_buffer_data = &game_data_->graphics_buffer;
  if (gfx_buffer_data->empty()) {
    LOG_DEBUG("Room", "CopyRoomGraphicsToBuffer: Graphics buffer is empty");
    return;
  }

  LOG_DEBUG("Room", "Room %d: Copying 8BPP graphics (buffer size: %zu)",
            room_id_, gfx_buffer_data->size());

  // Clear destination buffer
  const absl::Cleanup publish_revision = [this] {
    graphics_revision_ = NextRoomGraphicsRevision();
  };
  std::fill(current_gfx16_.begin(), current_gfx16_.end(), 0);
  source_sheet_revisions_.clear();

  // The loader validates native rows against the ROM; source overlays declare
  // their own logical rows without expanding the native pointer layout.
  const size_t native_sheet_count =
      game_data_->gfx_sheet_layout
          ? game_data_->gfx_sheet_layout->usable_sheet_count
          : game_data_->gfx_sheet_table.count;

  // Process each of the 16 graphics blocks
  for (int block = 0; block < 16; block++) {
    const int sheet_id = blocks_[block];
    const bool valid_sheet_id =
        sheet_id >= 0 &&
        static_cast<size_t>(sheet_id) < gfx::kGraphicsSheetCapacity;
    const bool source_sheet = valid_sheet_id && game_data_->gfx_sheet_source &&
                              game_data_->gfx_sheet_source->sheets().count(
                                  static_cast<uint16_t>(sheet_id)) != 0;
    const bool wall_kit_sheet =
        valid_sheet_id && sheet_id != 0xFF && compiled_wall_profile_ &&
        (compiled_wall_profile_->sheet_overrides.count(
             static_cast<uint16_t>(sheet_id)) != 0 ||
         compiled_wall_profile_->sheet_window_remaps.count(
             static_cast<uint16_t>(sheet_id)) != 0);

    // Buffer size and preview overrides do not grant undeclared rows or $FF,
    // unless a resolved wall-kit profile explicitly overrides/remaps the slot.
    if (!valid_sheet_id ||
        (static_cast<size_t>(sheet_id) >= native_sheet_count && !source_sheet &&
         !wall_kit_sheet)) {
      LOG_WARN("Room", "Invalid sheet index %d for block %d", sheet_id, block);
      continue;
    }

    // Each 8BPP sheet is 4096 bytes (128x32 pixels): a preview override,
    // wall-kit stream override, per-world window remap, or ROM buffer.
    const uint8_t* src = GraphicsSheetSource(sheet_id);
    if (src == nullptr) {
      LOG_ERROR("Room", "Graphics offset out of bounds: %d (size: %zu)",
                sheet_id * 4096, gfx_buffer_data->size());
      continue;
    }
    RecordSourceSheet(sheet_id);

    // Copy 4096 bytes for the 8BPP sheet
    int dest_index_base = block * 4096;
    if (dest_index_base + 4096 <= current_gfx16_.size()) {
      uint8_t* dst = current_gfx16_.data() + dest_index_base;

      // Only background blocks (0-7) participate in Left/Right palette
      // expansion. Sprite sheets are handled separately by the game.
      const bool right_pal = BackgroundPaletteOffset(block) == 8;
      const uint64_t high_mask =
          block == 6 && compiled_wall_profile_
              ? compiled_wall_profile_->slot6_high_palette
              : 0;
      if (!right_pal && high_mask == 0) {
        memcpy(dst, src, 4096);
      } else {
        // Right palette expansion: set bit3 for non-zero pixels (1-7 -> 9-15).
        for (int i = 0; i < 4096; ++i) {
          uint8_t p = src[i];
          const int tile = (i / 128 / 8) * 16 + (i % 128 / 8);
          if ((right_pal || ((high_mask >> tile) & 1)) && p != 0 && p < 8) {
            p |= 0x08;
          }
          dst[i] = p;
        }
      }
    }
  }

  LOG_DEBUG("Room", "Room %d: Graphics blocks copied successfully", room_id_);
  LoadAnimatedGraphics();
}

void Room::SetAbyssStylePreview(
    std::shared_ptr<const abyss_gbc::StyleView> view) {
  if (abyss_style_preview_ == view)
    return;
  abyss_style_preview_ = std::move(view);
  compiled_wall_profile_loaded_ = false;
  MarkGraphicsDirty();
}

const uint8_t* Room::GraphicsSheetSource(int sheet_id) const {
  constexpr size_t kSheetBytes = 4096;
  if (sheet_id < 0 || sheet_id > 0xFFFF) {
    return nullptr;
  }
  const auto key = static_cast<uint16_t>(sheet_id);
  const auto it = graphics_sheet_overrides_.find(key);
  if (it != graphics_sheet_overrides_.end() &&
      it->second.size() == kSheetBytes) {
    return it->second.data();
  }
  // WallSel_RemapBg runs after AbyssGbc_RemapBg (Core/gfx_sheet_table.asm),
  // so Abyss-surviving WallSel room/row sheets override the Abyss GBC style.
  // The project's shared base sheets are not remaps: the style replaces them.
  if (abyss_world_preview_ && compiled_wall_profile_ &&
      !compiled_wall_profile_->shared_base_sheets.contains(key)) {
    const auto ov = compiled_wall_profile_->sheet_overrides.find(key);
    if (ov != compiled_wall_profile_->sheet_overrides.end() &&
        ov->second.size() == kSheetBytes) {
      return ov->second.data();
    }
  }
  if (abyss_style_preview_) {
    const auto& sheets = abyss_style_preview_->sheet_overrides;
    auto base = sheets.find(key);
    if (base != sheets.end() && base->second.size() == kSheetBytes)
      return base->second.data();
  }
  if (compiled_wall_profile_) {
    const auto ov = compiled_wall_profile_->sheet_overrides.find(key);
    if (ov != compiled_wall_profile_->sheet_overrides.end() &&
        ov->second.size() == kSheetBytes) {
      return ov->second.data();
    }
    if (game_data_ != nullptr) {
      const auto remap = compiled_wall_profile_->sheet_window_remaps.find(key);
      if (remap != compiled_wall_profile_->sheet_window_remaps.end()) {
        const auto span = game_data_->GraphicsSheetPixels(
            remap->second.target_sheet,
            static_cast<GfxSheetWindowWorld>(remap->second.world));
        if (span.size() == kSheetBytes) {
          return span.data();
        }
      }
    }
  }
  if (game_data_ == nullptr)
    return nullptr;
  const auto span = game_data_->GraphicsSheetPixels(
      key, game_data_->RoomWindowWorld(room_id_));
  if (span.size() != kSheetBytes) {
    return nullptr;
  }
  return span.data();
}

bool Room::UsesDirectGraphicsSheet(uint16_t sheet_id) const {
  if (!game_data_)
    return false;
  const auto expected = game_data_->GraphicsSheetPixels(
      sheet_id, game_data_->RoomWindowWorld(room_id_));
  return expected.size() == GraphicsSheetStore::kSheetBytes &&
         expected.data() == GraphicsSheetSource(sheet_id);
}

void Room::RecordSourceSheet(int sheet_id) {
  if (game_data_ == nullptr || sheet_id < 0 || sheet_id > 0xFFFF) {
    return;
  }
  const auto orig_sheet = static_cast<uint16_t>(sheet_id);
  if (graphics_sheet_overrides_.count(orig_sheet) != 0) {
    return;
  }
  if (abyss_style_preview_ &&
      abyss_style_preview_->sheet_overrides.count(orig_sheet) != 0) {
    return;
  }
  if (compiled_wall_profile_ &&
      compiled_wall_profile_->sheet_overrides.count(orig_sheet) != 0) {
    return;
  }
  uint16_t sheet = orig_sheet;
  GfxSheetWindowWorld world = game_data_->RoomWindowWorld(room_id_);
  if (compiled_wall_profile_) {
    const auto remap =
        compiled_wall_profile_->sheet_window_remaps.find(orig_sheet);
    if (remap != compiled_wall_profile_->sheet_window_remaps.end()) {
      sheet = remap->second.target_sheet;
      world = static_cast<GfxSheetWindowWorld>(remap->second.world);
    }
  }
  const uint64_t revision = game_data_->GraphicsSheetRevision(sheet, world);
  for (auto& entry : source_sheet_revisions_) {
    if (entry.sheet == sheet && entry.world == world) {
      entry.revision = revision;
      return;
    }
  }
  source_sheet_revisions_.push_back({sheet, world, revision});
}

bool Room::SourceSheetsChanged() const {
  if (game_data_ == nullptr) {
    return false;
  }
  const GfxSheetWindowWorld room_world = game_data_->RoomWindowWorld(room_id_);
  for (const auto& entry : source_sheet_revisions_) {
    if (entry.world == room_world &&
        graphics_sheet_overrides_.count(entry.sheet) != 0) {
      continue;
    }
    if (game_data_->GraphicsSheetRevision(entry.sheet, entry.world) !=
        entry.revision) {
      return true;
    }
  }
  return false;
}

gfx::Bitmap& Room::GetCompositeBitmap(RoomLayerManager& layer_mgr) {
  const uint64_t requested_signature = layer_mgr.CompositeStateSignature();
  if (dirty_state_.composite || !has_composite_signature_ ||
      composite_signature_ != requested_signature ||
      composite_rendered_source_revision_ != composite_source_revision_) {
    RenderComposite(layer_mgr, composite_bitmap_);
    composite_signature_ = requested_signature;
    composite_rendered_source_revision_ = composite_source_revision_;
    has_composite_signature_ = true;
  }
  return composite_bitmap_;
}

void Room::MarkCompositeDirty() {
  dirty_state_.composite = true;
  composite_source_revision_ = NextRoomCompositeRevision();
}

void Room::RenderComposite(const RoomLayerManager& layer_mgr,
                           gfx::Bitmap& output) {
  layer_mgr.CompositeToOutput(*this, output);
  dirty_state_.composite = false;
}

void Room::RenderRoomGraphics() {
  RenderRoomGraphicsChecked().IgnoreError();
}

absl::Status Room::RenderRoomGraphicsChecked() {
  return RenderRoomGraphicsChecked(nullptr);
}

absl::Status Room::RenderRoomGraphicsChecked(RoomArtTrace* art) {
  if (art) {
    *art = {};
    dirty_state_.objects = true;
  }
  // PERFORMANCE OPTIMIZATION: Check if room properties have changed
  bool properties_changed = false;

  // Check if graphics properties changed
  const int sprite_row = sprite_graphics_row();
  if (cached_blockset_ != blockset_ || cached_sprite_row_ != sprite_row ||
      cached_palette_ != palette_ || cached_layout_ != layout_id_ ||
      cached_floor1_graphics_ != floor1_graphics_ ||
      cached_floor2_graphics_ != floor2_graphics_) {
    cached_blockset_ = blockset_;
    cached_sprite_row_ = sprite_row;
    cached_palette_ = palette_;
    cached_layout_ = layout_id_;
    cached_floor1_graphics_ = floor1_graphics_;
    cached_floor2_graphics_ = floor2_graphics_;
    dirty_state_.graphics = true;
    properties_changed = true;
  }

  // Check if effect/tags changed
  if (cached_effect_ != static_cast<uint8_t>(effect_) ||
      cached_tag1_ != tag1_ || cached_tag2_ != tag2_) {
    cached_effect_ = static_cast<uint8_t>(effect_);
    cached_tag1_ = tag1_;
    cached_tag2_ = tag2_;
    dirty_state_.objects = true;
    properties_changed = true;
  }

  // If nothing changed and textures exist, skip rendering
  if (!properties_changed && !dirty_state_.graphics && !dirty_state_.objects &&
      !dirty_state_.layout && !dirty_state_.textures) {
    auto& bg1_bmp = bg1_buffer_.bitmap();
    auto& bg2_bmp = bg2_buffer_.bitmap();
    if (bg1_bmp.is_active() && bg1_bmp.width() > 0 && bg2_bmp.is_active() &&
        bg2_bmp.width() > 0) {
      LOG_DEBUG("[RenderRoomGraphics]",
                "Room %d: No changes detected, skipping render", room_id_);
      return absl::OkStatus();
    }
  }

  LOG_DEBUG("[RenderRoomGraphics]",
            "Room %d: Rendering graphics (dirty_flags: g=%d o=%d l=%d t=%d)",
            room_id_, dirty_state_.graphics, dirty_state_.objects,
            dirty_state_.layout, dirty_state_.textures);

  // Capture dirty state BEFORE clearing flags (needed for floor/bg draw logic)
  bool was_graphics_dirty = dirty_state_.graphics;
  bool was_layout_dirty = dirty_state_.layout;

  // STEP 0: Load graphics if needed
  if (dirty_state_.graphics) {
    // Ensure blocks_[] array is properly initialized before copying graphics
    // LoadRoomGraphics sets up which sheets go into which blocks
    LoadRoomGraphics();
    if (!compiled_wall_profile_status_.ok()) {
      // GUI callers also stop on unsupported compiled consumers. Clear stale
      // surfaces and keep graphics dirty so correcting the header can retry.
      for (auto* buffer : {&bg1_buffer_, &bg2_buffer_, &object_bg1_buffer_,
                           &object_bg2_buffer_}) {
        buffer->EnsureBitmapInitialized();
        buffer->bitmap().Fill(255);
        buffer->ClearBuffer();
      }
      MarkCompositeDirty();
      return compiled_wall_profile_status_;
    }
    CopyRoomGraphicsToBuffer();
    dirty_state_.graphics = false;
  }

  // Debug: Log floor graphics values
  LOG_DEBUG("[RenderRoomGraphics]",
            "Room %d: floor1=%d, floor2=%d, blocks_size=%zu", room_id_,
            floor1_graphics_, floor2_graphics_, blocks_.size());

  // STEP 1: Rebuild the base tilemaps before replaying objects. Door and stair
  // routines can promote layout-owned priority outside their own raster, so
  // removing or moving one must restore the floor/layout baseline as well.
  // Reuse current_gfx16_ for object-only edits; the unchanged-room fast path
  // above still avoids all drawing work.
  bool need_floor_draw =
      was_graphics_dirty || was_layout_dirty || dirty_state_.objects;
  auto& bg1_bmp = bg1_buffer_.bitmap();
  auto& bg2_bmp = bg2_buffer_.bitmap();

  // Always draw floor if bitmaps don't exist yet (first time rendering)
  if (!bg1_bmp.is_active() || bg1_bmp.width() == 0 || !bg2_bmp.is_active() ||
      bg2_bmp.width() == 0) {
    need_floor_draw = true;
    LOG_DEBUG("[RenderRoomGraphics]",
              "Room %d: Bitmaps not created yet, forcing floor draw", room_id_);
  }

  if (need_floor_draw) {
    for (auto* buffer : {&bg1_buffer_, &bg2_buffer_}) {
      buffer->EnsureBitmapInitialized();
      buffer->bitmap().Fill(255);
      buffer->ClearBuffer();
    }
    const auto patterns = CustomObjectManager::Get().GetTilePatterns();
    const auto* source = patterns.ok() && !ignore_tile_patterns_preview_
                             ? patterns->get()
                             : nullptr;
    auto draw_floor = [&](gfx::BackgroundBuffer& buffer, uint8_t graphics) {
      const auto words = ReadRoomFloorTileWords(rom(), graphics, source,
                                                &tile_pattern_word_overrides_);
      if (words.ok())
        buffer.DrawFloor(*words);
    };
    draw_floor(bg1_buffer_, floor1_graphics_);
    draw_floor(bg2_buffer_, floor2_graphics_);
    // STEP 0 already consumed the graphics dirty flag. Keep its dependent
    // object pixels and priority/reveal writes dirty until they are replayed.
    dirty_state_.objects = true;
  }

  // STEP 2: Draw background tiles (floor pattern) to bitmap
  // This converts the floor tile buffer to pixels
  bool need_bg_draw = was_graphics_dirty || need_floor_draw;
  if (need_bg_draw) {
    bg1_buffer_.DrawBackground(std::span<uint8_t>(current_gfx16_));
    bg2_buffer_.DrawBackground(std::span<uint8_t>(current_gfx16_));
  }

  // STEP 3: Draw layout objects ON TOP of floor
  // Layout objects (walls, corners) are drawn after floor so they appear over it.
  // USDASM order (bank_01.asm LoadAndBuildRoom): floors, layout, primary object
  // stream, BG2 overlay stream (post-0xFFFF), BG1 overlay stream, then blocks/
  // torches. `RenderObjectsToBackground` runs three object-stream passes; layout
  // is emitted here before object buffers. See dungeon-object-rendering-spec.md.
  if (was_layout_dirty || need_floor_draw) {
    LoadLayoutTilesToBuffer();
    dirty_state_.layout = false;
  }

  // Get and apply palette BEFORE rendering objects (so objects use correct colors)
  if (!game_data_)
    return absl::FailedPreconditionError("Room has no game data");
  auto& dungeon_pal_group = game_data_->palette_groups.dungeon_main;
  if (dungeon_pal_group.empty())
    return absl::FailedPreconditionError("Room has no dungeon palette");

  const int palette_id = ResolveRenderPaletteId();
  const bool palette_overridden = (dungeon_palette_override_.has_value() &&
                                   !dungeon_palette_override_->empty()) ||
                                  (abyss_style_preview_ && !palette_preview_ &&
                                   !abyss_style_preview_->palette.empty()) ||
                                  HasWallKitExpandedPalette();
  auto bg1_palette = ResolveActiveDungeonPalette();

  object_bg1_buffer_.EnsureBitmapInitialized();
  object_bg2_buffer_.EnsureBitmapInitialized();

  // DEBUG: Log palette loading
  PaletteDebugger::Get().LogPaletteLoad("Room::RenderRoomGraphics", palette_id,
                                        bg1_palette);

  LOG_DEBUG("Room", "RenderRoomGraphics: Palette ID=%d, Size=%zu", palette_id,
            bg1_palette.size());
  if (!bg1_palette.empty()) {
    LOG_DEBUG("Room", "RenderRoomGraphics: First color: R=%d G=%d B=%d",
              bg1_palette[0].rom_color().red, bg1_palette[0].rom_color().green,
              bg1_palette[0].rom_color().blue);
  }

  if (bg1_palette.size() > 0) {
    std::optional<gfx::SnesPalette> hud_palette_storage;
    const gfx::SnesPalette* hud_palette = nullptr;
    if (!game_data_->palette_groups.hud.empty()) {
      hud_palette_storage = game_data_->palette_groups.hud.palette_ref(0);
      hud_palette = &*hud_palette_storage;
    }

    // Apply dungeon palette in a layout that mirrors SNES CGRAM directly.
    //
    // SNES CGRAM layout for dungeons:
    //   Rows 0-1 : HUD palette
    //   Rows 2-7 : Dungeon main, 6 banks × 15 colors = 90 colors
    //              (`PaletteLoad_UnderworldSet` copies starting at color $21)
    //
    // SDL palette (256 indices) mirrors CGRAM rows 1:1:
    //   SDL indices [bank*16 .. bank*16+15] for bank = CGRAM row 0-7.
    //   Slot 0 of each bank is still transparent to the tile renderer because
    //   source pixel value 0 is skipped, but rows 0-1 must still be populated
    //   with the HUD palette because vanilla floor and ceiling tilewords do use
    //   palette rows 0 and 1.
    //
    // Drawing formula (see ObjectDrawer): final_color = pixel + (pal * 16).
    // Where pal is the 3-bit tile palette field (0-7) and pixel is 1-15.
    // An override palette has no ROM address; leave the map empty.
    if (palette_overridden)
      rendered_palette_addresses_ = {};
    const auto render_palette = BuildDungeonRenderPalette(
        bg1_palette, hud_palette,
        palette_overridden ? nullptr : &rendered_palette_addresses_,
        palette_id);

    // Retain this room's palette context. The active presentation publishes it
    // atomically with its bitmap; auxiliary room renders must not replace the
    // pixel inspector's current canvas state.
    rendered_dungeon_palette_ = bg1_palette;
    rendered_palette_ = render_palette;

    auto set_dungeon_palette = [&](gfx::Bitmap& bmp) {
      bmp.SetPalette(render_palette);
      if (bmp.surface()) {
        // Set color key to 255 for proper alpha blending (undrawn areas)
        platform::SetSurfaceColorKey(bmp.surface(), true, 255);
        SDL_SetSurfaceBlendMode(bmp.surface(), SDL_BLENDMODE_BLEND);
      }
    };

    set_dungeon_palette(bg1_bmp);
    set_dungeon_palette(bg2_bmp);
    set_dungeon_palette(object_bg1_buffer_.bitmap());
    set_dungeon_palette(object_bg2_buffer_.bitmap());

    // DEBUG: Verify palette was applied to SDL surface
    auto* surface = bg1_bmp.surface();
    if (surface) {
      SDL_Palette* palette = platform::GetSurfacePalette(surface);
      if (palette) {
        PaletteDebugger::Get().LogPaletteApplication(
            "Room::RenderRoomGraphics (BG1)", palette_id, true);

        // Log surface state for detailed debugging
        PaletteDebugger::Get().LogSurfaceState(
            "Room::RenderRoomGraphics (after SetPalette)", surface);
      } else {
        PaletteDebugger::Get().LogPaletteApplication(
            "Room::RenderRoomGraphics", palette_id, false,
            "SDL surface has no palette!");
      }
    }

    // Apply Layer Merge effects (Transparency/Blending) to BG2
    // NOTE: These SDL blend settings are for direct SDL rendering paths.
    // RoomLayerManager::CompositeToOutput uses manual pixel compositing and
    // handles blend modes separately via its layer_blend_mode_ array.
    // NOTE: RoomLayerManager::CompositeToOutput() now handles translucent
    // blending with proper SNES color math. These SDL alpha settings are a
    // legacy fallback for direct SDL rendering paths. Consolidation would
    // remove this in favor of RoomLayerManager exclusively.
    if (layer_merging_.Layer2Translucent) {
      // Set alpha mod for translucency (50%)
      if (bg2_bmp.surface()) {
        SDL_SetSurfaceAlphaMod(bg2_bmp.surface(), 128);
      }
      if (object_bg2_buffer_.bitmap().surface()) {
        SDL_SetSurfaceAlphaMod(object_bg2_buffer_.bitmap().surface(), 128);
      }

      // Check for Addition mode (ID 0x05)
      if (layer_merging_.ID == 0x05) {
        if (bg2_bmp.surface()) {
          SDL_SetSurfaceBlendMode(bg2_bmp.surface(), SDL_BLENDMODE_ADD);
        }
        if (object_bg2_buffer_.bitmap().surface()) {
          SDL_SetSurfaceBlendMode(object_bg2_buffer_.bitmap().surface(),
                                  SDL_BLENDMODE_ADD);
        }
      }
    }
  }

  // Render objects ON TOP of background tiles (AFTER palette is set)
  // ObjectDrawer will write indexed pixel data that uses the palette we just
  // set
  const auto object_status = RenderObjectsToBackgroundChecked(art);
  if (art && object_status.ok() && !bg1_palette.empty()) {
    const auto rows =
        BuildDungeonRenderPaletteGroupFromGameData(bg1_palette, game_data_);
    for (int row = 0; row < 8; ++row)
      for (int i = 0; i < 16; ++i)
        art->colors[row][i] = rows.palette_ref(row)[i].snes();
    for (int slot = 0; slot < 10; ++slot) {
      auto& dest = art->slots[slot];
      if (slot == 8 && !resolved_animated_sheet_)
        continue;
      const int loaded = slot < 8    ? blocks_[slot]
                         : slot == 8 ? *resolved_animated_sheet_
                                     : 0x5C;
      const auto* src = GraphicsSheetSource(loaded);
      if (!src)
        continue;
      dest.sheet = loaded;
      std::copy_n(src, 4096, dest.source.begin());
      if (slot < 8 && BackgroundPaletteOffset(slot) == 8)
        dest.high = ~uint64_t{0};
      else if (slot == 6 && compiled_wall_profile_)
        dest.high = compiled_wall_profile_->slot6_high_palette;
      auto world = game_data_->RoomWindowWorld(room_id_);
      if (compiled_wall_profile_) {
        const auto& remaps = compiled_wall_profile_->sheet_window_remaps;
        if (auto it = remaps.find(loaded); it != remaps.end()) {
          auto target = static_cast<GfxSheetWindowWorld>(it->second.world);
          if (game_data_->GraphicsSheetPixels(it->second.target_sheet, target)
                  .data() == src) {
            dest.sheet = it->second.target_sheet;
            world = target;
          }
        }
      }
      if (game_data_->GraphicsSheetPixels(dest.sheet, world).data() != src)
        dest.world = -2;  // Room-specific data, not the raw table sheet.
      else if (game_data_->HasSourceWorldSheetForWorld(dest.sheet, world) ||
               (game_data_->gfx_sheet_window &&
                game_data_->gfx_sheet_window->ContainsSheet(dest.sheet)))
        dest.world = static_cast<int>(world);
      if (slot < 8) {
        std::copy_n(current_gfx16_.data() + slot * 4096, 4096,
                    dest.pixels.begin());
      } else {
        std::copy_n(src, 4096, dest.pixels.begin());
      }
    }
  }

  auto release_texture = [](gfx::Bitmap* bitmap) {
    if (bitmap->texture()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::DESTROY, bitmap);
    }
  };

  release_texture(&bg1_bmp);
  release_texture(&bg2_bmp);
  release_texture(&object_bg1_buffer_.bitmap());
  release_texture(&object_bg2_buffer_.bitmap());

  dirty_state_.textures = false;

  // IMPORTANT: Mark composite as dirty after any render work
  // This ensures GetCompositeBitmap() regenerates the merged output
  MarkCompositeDirty();

  // REMOVED: Don't process texture queue here - let it be batched!
  // Processing happens once per frame in DrawDungeonCanvas()
  // This dramatically improves performance when multiple rooms are open
  // gfx::Arena::Get().ProcessTextureQueue(nullptr);  // OLD: Caused slowdown!
  LOG_DEBUG("[RenderRoomGraphics]",
            "Texture commands queued for batch processing");
  return object_status;
}

void Room::LoadLayoutTilesToBuffer() {
  LOG_DEBUG("Room", "LoadLayoutTilesToBuffer for room %d, layout=%d", room_id_,
            layout_id_);

  if (!rom_ || !rom_->is_loaded()) {
    LOG_DEBUG("Room", "ROM not loaded, aborting");
    return;
  }

  // Rebuild only layout-owned reveal requests. Room-object masks share this
  // raw BG1 target and remain valid when just the layout is rerendered.
  bg1_buffer_.ClearBG1RevealMask(gfx::BG1RevealMaskSource::kBG2Layout);

  // Load layout tiles from ROM if not already loaded
  layout_.SetRom(rom_);
  auto layout_status = layout_.LoadLayout(layout_id_);
  if (!layout_status.ok()) {
    LOG_DEBUG("Room", "Failed to load layout %d: %s", layout_id_,
              layout_status.message().data());
    return;
  }

  const auto& layout_objects = layout_.GetObjects();
  LOG_DEBUG("Room", "Layout %d has %zu objects", layout_id_,
            layout_objects.size());
  if (layout_objects.empty()) {
    return;
  }

  // Use ObjectDrawer to render layout objects properly
  // Layout objects are the same format as room objects and need draw routines
  // to render correctly (walls, corners, etc.)
  if (!game_data_) {
    LOG_DEBUG("RenderRoomGraphics", "GameData not set, cannot render layout");
    return;
  }

  // Get palette for layout rendering
  auto& dungeon_pal_group = game_data_->palette_groups.dungeon_main;
  if (dungeon_pal_group.empty())
    return;

  auto room_palette = ResolveActiveDungeonPalette();
  gfx::PaletteGroup palette_group;
  palette_group.AddPalette(room_palette);
  // Palette chunking follows direct CGRAM row mirroring: tile palette bits
  // select SDL bank rows 0-7, and dungeon colors live in rows 2-7 with index 0
  // transparent within each bank. See the completed palette-fix plan in
  // docs/internal/archive/completed_features/dungeon-palette-fix-plan-2025-12.md.

  bool has_wall_override = false;
  std::optional<CompiledWallProfile> wall_override;
  const absl::Status wall_status =
      ResolveWallProfileOverrideForDraw(&has_wall_override, &wall_override);
  if (!wall_status.ok()) {
    LOG_DEBUG("RenderRoomGraphics",
              "Layout Draw skipped for wall profile error: %s",
              std::string(wall_status.message()).c_str());
    return;
  }

  // Draw layout objects using proper draw routines via RoomLayout
  auto status = layout_.Draw(
      room_id_, current_gfx16_.data(), bg1_buffer_, bg2_buffer_, palette_group,
      dungeon_state_.get(), floor1_graphics_, floor2_graphics_,
      has_wall_override ? &wall_override : nullptr,
      ignore_tile_patterns_preview_,
      tile_pattern_word_overrides_.empty() ? nullptr
                                           : &tile_pattern_word_overrides_);

  if (!status.ok()) {
    LOG_DEBUG(
        "RenderRoomGraphics", "Layout Draw failed: %s",
        std::string(status.message().data(), status.message().size()).c_str());
  } else {
    LOG_DEBUG("RenderRoomGraphics", "Layout rendered with %zu objects",
              layout_objects.size());
  }
}

void Room::RenderObjectsToBackground() {
  RenderObjectsToBackgroundChecked().IgnoreError();
}

absl::Status Room::RenderObjectsToBackgroundChecked() {
  return RenderObjectsToBackgroundChecked(nullptr);
}

absl::Status Room::RenderObjectsToBackgroundChecked(RoomArtTrace* art) {
  LOG_DEBUG("[RenderObjectsToBackground]",
            "Starting object rendering for room %d", room_id_);

  if (!rom_ || !rom_->is_loaded()) {
    LOG_DEBUG("[RenderObjectsToBackground]", "ROM not loaded, aborting");
    return absl::FailedPreconditionError("Room ROM not loaded");
  }

  // PERFORMANCE OPTIMIZATION: Only render objects if they have changed or if
  // graphics changed Also render if bitmaps were just created (need_floor_draw
  // was true in RenderRoomGraphics)
  auto& bg1_bmp = bg1_buffer_.bitmap();
  auto& bg2_bmp = bg2_buffer_.bitmap();
  bool bitmaps_exist = bg1_bmp.is_active() && bg1_bmp.width() > 0 &&
                       bg2_bmp.is_active() && bg2_bmp.width() > 0;

  if (!dirty_state_.objects && !dirty_state_.graphics && bitmaps_exist) {
    LOG_DEBUG("[RenderObjectsToBackground]",
              "Room %d: Objects not dirty, skipping render", room_id_);
    return absl::OkStatus();
  }

  // Handle rendering based on mode (currently using emulator-based rendering)
  // Emulator or Hybrid mode (use ObjectDrawer)
  LOG_DEBUG("[RenderObjectsToBackground]",
            "Room %d: Emulator rendering objects", room_id_);
  // Get palette group for object rendering (same lookup as other render paths).
  if (!game_data_)
    return absl::FailedPreconditionError("Room has no game data");
  auto& dungeon_pal_group = game_data_->palette_groups.dungeon_main;
  if (dungeon_pal_group.empty())
    return absl::FailedPreconditionError("Room has no dungeon palette");

  auto room_palette = ResolveActiveDungeonPalette();
  // Dungeon palettes are 90-color palettes for 3BPP graphics (8-color strides)
  // Pass the full palette to ObjectDrawer so it can handle all palette indices
  gfx::PaletteGroup palette_group;
  palette_group.AddPalette(room_palette);

  bool has_wall_override = false;
  std::optional<CompiledWallProfile> wall_override;
  const absl::Status wall_status =
      ResolveWallProfileOverrideForDraw(&has_wall_override, &wall_override);
  if (!wall_status.ok()) {
    LOG_WARN("[RenderObjectsToBackground]",
             "Room %03X: Wall-kit profile invalid: %s", room_id_,
             std::string(wall_status.message()).c_str());
    dirty_state_.objects = true;
    return wall_status;
  }

  // Use ObjectDrawer for pattern-based object rendering
  // This provides proper wall/object drawing patterns
  // Pass the room-specific graphics buffer (current_gfx16_) so objects use
  // correct tiles
  ObjectDrawer drawer(rom_, room_id_, current_gfx16_.data());
  if (expanded_catalog_ != nullptr) {
    drawer.SetExpandedEntityCatalog(expanded_catalog_);
  }
  if (has_wall_override) {
    drawer.SetCompiledWallProfileOverride(std::move(wall_override));
  }
  drawer.SetRoomGraphics(*this);
  drawer.SetIgnoreTilePatterns(ignore_tile_patterns_preview_);
  drawer.SetTilePatternWordOverrides(tile_pattern_word_overrides_.empty()
                                         ? nullptr
                                         : &tile_pattern_word_overrides_);
  drawer.SetRoomTag2(static_cast<int>(tag2_));
  drawer.SetBG1RevealMaskSource(gfx::BG1RevealMaskSource::kBG2Objects);
  // NOTE: Routines marked draws_to_both_bgs explicitly write both tilemaps.
  // Object-specific stair routing is handled inside the registered routines.
  // The room object stream is split here as primary -> BG2 overlay -> BG1
  // overlay, while the layout pass is rendered separately by RoomLayout::Draw.

  // Clear object buffers before rendering
  // IMPORTANT: Fill with 255 (transparent color key) so objects overlay correctly
  // on the floor. We use index 255 as transparent since palette has 90 colors (0-89).
  object_bg1_buffer_.EnsureBitmapInitialized();
  object_bg2_buffer_.EnsureBitmapInitialized();
  object_bg1_buffer_.bitmap().Fill(255);
  object_bg2_buffer_.bitmap().Fill(255);

  // Clear object-owned tile words, priority, and coverage. Conditional edge
  // routines use coverage to select between this object owner and the matching
  // layout owner, so none of those buffers may remain stale.
  object_bg1_buffer_.ClearTileBuffer();
  object_bg2_buffer_.ClearTileBuffer();
  object_bg1_buffer_.ClearPriorityBuffer();
  object_bg2_buffer_.ClearPriorityBuffer();
  object_bg1_buffer_.ClearCoverageBuffer();
  object_bg2_buffer_.ClearCoverageBuffer();

  // Room-object masks target both raw BG1 stacks. Clear their source bit on
  // both owners so layout-owned reveals survive an object-only rerender.
  object_bg1_buffer_.ClearBG1RevealMask(gfx::BG1RevealMaskSource::kBG2Objects);
  bg1_buffer_.ClearBG1RevealMask(gfx::BG1RevealMaskSource::kBG2Objects);

  // Log stream distribution for this room.
  // USDASM order is: main list -> BG2 overlay list -> BG1 overlay list.
  int layer0_count = 0, layer1_count = 0, layer2_count = 0;
  for (const auto& obj : tile_objects_) {
    switch (obj.GetLayerValue()) {
      case 0:
        layer0_count++;
        break;
      case 1:
        layer1_count++;
        break;
      case 2:
        layer2_count++;
        break;
    }
  }
  LOG_DEBUG(
      "Room",
      "Room %03X Object Stream Summary: Main=%d, BG2Overlay=%d, BG1Overlay=%d",
      room_id_, layer0_count, layer1_count, layer2_count);

  // Render room-object streams in USDASM order.
  // - List index 0: primary object list -> BG1 object buffer (upper tilemap)
  // - List index 1: BG2 overlay list -> BG2 object buffer
  // - List index 2: BG1 overlay list -> BG1 object buffer (BG3 enum; same draw
  //   path as BG1 in ObjectDrawer for non-BothBG objects)
  // `tile_objects_[].layer_` holds the list index (0/1/2) for save/load, not
  // the buffer name. Map with MapRoomObjectListIndexToDrawLayer before drawing.
  // BothBG routines still fan out to both buffers via DrawRoutineRegistry.
  // Pass both layout buffers because USDASM priority-only writes target one
  // physical tilemap, while Yaze temporarily splits that tilemap between its
  // layout and object owners. BG2 room objects also record deferred upper-map
  // reveal bits without mutating either bitmap.
  //
  // Three DrawObjectList passes match USDASM list order; the shared chest/
  // big-key-lock event index continues across passes (reset only on the first
  // non-empty pass).
  std::vector<std::vector<RoomObject>> by_list(3);
  for (const auto& obj : tile_objects_) {
    // Torches and pushable blocks are NOT part of the room object stream.
    // They come from the global tables and are drawn after the stream in
    // USDASM (LoadAndBuildRoom $01:873A). Draw them in a dedicated pass.
    if ((obj.options() & ObjectOption::Torch) != ObjectOption::Nothing) {
      continue;
    }
    if ((obj.options() & ObjectOption::Block) != ObjectOption::Nothing) {
      continue;
    }

    uint8_t list_index = obj.GetLayerValue();
    if (list_index > 2) {
      list_index = 2;
    }
    RoomObject render_obj = obj;
    render_obj.layer_ = MapRoomObjectListIndexToDrawLayer(list_index);
    by_list[list_index].push_back(std::move(render_obj));
  }

  absl::Status status = absl::OkStatus();
  bool reset_room_events_for_next_chunk = true;
  for (int pass = 0; pass < 3; ++pass) {
    if (by_list[pass].empty()) {
      continue;
    }
    auto chunk_status = drawer.DrawObjectListWithArt(
        by_list[pass], object_bg1_buffer_, object_bg2_buffer_, palette_group,
        dungeon_state_.get(), &bg1_buffer_, reset_room_events_for_next_chunk,
        &bg2_buffer_, art);
    reset_room_events_for_next_chunk = false;
    if (!chunk_status.ok() && status.ok()) {
      status = chunk_status;
    }
  }

  // Render doors using DoorDef struct with enum types
  // Doors are drawn to the OBJECT buffer for layer visibility control
  // This allows doors to remain visible when toggling BG1_Layout off
  for (int i = 0; i < static_cast<int>(doors_.size()); ++i) {
    const auto& door = doors_[i];
    ObjectDrawer::DoorDef door_def;
    door_def.type = door.type;
    door_def.direction = door.direction;
    door_def.position = door.position;
    // Draw doors to object buffers (not layout buffers) so they remain visible
    // when BG1_Layout is hidden. Doors are objects, not layout tiles.
    drawer.DrawDoor(door_def, i, object_bg1_buffer_, object_bg2_buffer_,
                    dungeon_state_.get(), &bg1_buffer_, &bg2_buffer_);
  }
  door_frame_terrain_cells_.clear();
  for (const auto& cell : drawer.dfr1_stamped_cells()) {
    if (cell.target == &object_bg1_buffer_) {
      door_frame_terrain_cells_.push_back(
          {cell.x, cell.y, cell.original_word, cell.stamp_word, cell.always});
    }
  }
  // RoomTag_OperateChestHoles applies its overlay after the room is drawn.
  drawer.DrawChestHoleOverlay(static_cast<int>(tag1_), static_cast<int>(tag2_),
                              dungeon_state_.get(), object_bg1_buffer_);

  // Mark object buffer as modified so texture gets updated
  if (!doors_.empty()) {
    object_bg1_buffer_.bitmap().set_modified(true);
    object_bg2_buffer_.bitmap().set_modified(true);
  }

  if (draw_item_indicators_) {
    // Render pot items
    // Pot items now have their own position from ROM data
    // No need to match to objects - each item has exact coordinates
    for (const auto& pot_item : pot_items_) {
      if (pot_item.item != 0) {  // Skip "Nothing" items
        // PotItem provides pixel coordinates, convert to tile coords
        int tile_x = pot_item.GetTileX();
        int tile_y = pot_item.GetTileY();
        drawer.DrawPotItem(pot_item.item, tile_x, tile_y, object_bg1_buffer_);
      }
    }

    // Render sprites (for key drops)
    // We don't have full sprite rendering yet, but we can visualize key drops
    for (const auto& sprite : sprites_) {
      if (sprite.key_drop() > 0) {
        // Draw key drop visualization
        // Use a special item ID or just draw a key icon
        // We can reuse DrawPotItem with a special ID for key
        // Or add DrawKeyDrop to ObjectDrawer
        // For now, let's use DrawPotItem with ID 0xFD (Small Key) or 0xFE (Big Key)
        uint8_t key_item = (sprite.key_drop() == 1) ? 0xFD : 0xFE;
        drawer.DrawPotItem(key_item, sprite.x(), sprite.y(),
                           object_bg1_buffer_);
      }
    }
  }

  // Special tables pass (USDASM-aligned):
  // - Pushable blocks: bank_01.asm RoomDraw_PushableBlock uses RoomDrawObjectData
  //   offset $0E52 (bank_00.asm #obj0E52).
  // - Lightable torches: bank_01.asm RoomDraw_LightableTorch chooses between
  //   offsets $0EC2 (unlit) and $0ECA (lit) (bank_00.asm #obj0EC2/#obj0ECA).
  constexpr uint16_t kRoomDrawObj_PushableBlock = 0x0E52;
  constexpr uint16_t kRoomDrawObj_TorchUnlit = 0x0EC2;
  constexpr uint16_t kRoomDrawObj_TorchLit = 0x0ECA;
  for (const auto& obj : tile_objects_) {
    if ((obj.options() & ObjectOption::Block) != ObjectOption::Nothing) {
      // SpecialUnderworldObjects bit 13 chooses the draw tilemap. Bit 14 is an
      // independent behavior/pit selector retained in block metadata and must
      // not affect rendering.
      (void)drawer.DrawRoomDrawObjectData2x2(
          static_cast<uint16_t>(obj.id_), obj.x_, obj.y_, obj.layer_,
          kRoomDrawObj_PushableBlock, object_bg1_buffer_, object_bg2_buffer_);
      continue;
    }
    if ((obj.options() & ObjectOption::Torch) != ObjectOption::Nothing) {
      const uint16_t off =
          obj.lit_ ? kRoomDrawObj_TorchLit : kRoomDrawObj_TorchUnlit;
      // RoomDraw_LightableTorch retains bit 13 in its masked tilemap offset,
      // so the stored draw layer selects upper/BG1 or lower/BG2. Reserved bit
      // 14 and the lit bit do not affect the draw target.
      (void)drawer.DrawRoomDrawObjectData2x2(
          static_cast<uint16_t>(obj.id_), obj.x_, obj.y_, obj.layer_, off,
          object_bg1_buffer_, object_bg2_buffer_);
      continue;
    }
  }

  if (!status.ok()) {
    LOG_WARN(
        "[RenderObjectsToBackground]",
        "Room %03X: ObjectDrawer failed: %s (objects left dirty for retry)",
        room_id_,
        std::string(status.message().data(), status.message().size()).c_str());
    // Do not scribble placeholder rectangles into layout buffers; fix the
    // underlying draw path or ROM state instead.
    dirty_state_.objects = true;
  } else {
    // Mark objects as clean after successful render
    dirty_state_.objects = false;
    LOG_DEBUG("[RenderObjectsToBackground]",
              "Room %d: Objects rendered successfully", room_id_);
  }
  return status;
}

// LoadGraphicsSheetsIntoArena() removed - using per-room graphics instead
// Room rendering no longer depends on Arena graphics sheets

void Room::LoadAnimatedGraphics() {
  resolved_animated_sheet_.reset();
  if (!rom_ || !rom_->is_loaded() || !game_data_) {
    return;
  }
  constexpr size_t kFrameBytes = 1024;
  // The runtime cycles three frames ($008703-$00870B); the current editor
  // preview defaults to frame zero unless overridden.
  if (animated_frame_ < 0 || animated_frame_ >= 3) {
    return;
  }
  bool copied_frame = false;
  const absl::Cleanup publish_revision = [this, &copied_frame] {
    if (copied_frame) {
      graphics_revision_ = NextRoomGraphicsRevision();
    }
  };
  const auto copy_frame = [&](uint8_t sheet, size_t destination) {
    const uint8_t* source = GraphicsSheetSource(sheet);
    if (source != nullptr) {
      RecordSourceSheet(sheet);
      std::copy_n(source + animated_frame_ * kFrameBytes, kFrameBytes,
                  current_gfx16_.data() + destination);
      copied_frame = true;
    }
  };

  // USDASM $00D34C loads the common sheet $5C. The NMI DMA at $008B50
  // writes the two 16-tile frame spans at VRAM $7600 (tiles $1B0-$1CF).
  // Keep decoded pixels in the left half of each tile's palette.
  copy_frame(0x5C, 0x1C0 * 64);

  if (render_animated_sheet_.has_value()) {
    resolved_animated_sheet_ = *render_animated_sheet_;
    copy_frame(*render_animated_sheet_, 0x1B0 * 64);
    return;
  }

  // gfx_animated_pointer is the PC offset of the LDA.l operand at $028275,
  // not the table address. Follow its 24-bit pointer so relocated hack tables
  // work too. The runtime indexes AnimatedTileSheets with $0AA1 (main group).
  const auto table_snes =
      rom_->ReadLong(version_constants().gfx_animated_pointer);
  if (!table_snes.ok() || (*table_snes & 0xFFFF) < 0x8000 ||
      (*table_snes >> 16) == 0x7E || (*table_snes >> 16) == 0x7F) {
    return;
  }
  const uint8_t main_group =
      resolved_main_blockset_ != 0xFF
          ? resolved_main_blockset_
          : (render_entrance_blockset_ != 0xFF ? render_entrance_blockset_
                                               : blockset_);
  const auto sheet = rom_->ReadByte(SnesToPc(*table_snes) + main_group);
  if (sheet.ok()) {
    resolved_animated_sheet_ = *sheet;
    copy_frame(*sheet, 0x1B0 * 64);
  }
}

void Room::LoadObjects() {
  LOG_DEBUG("[LoadObjects]", "Starting LoadObjects for room %d", room_id_);
  objects_loaded_ = false;
  if (rom_ == nullptr || !rom_->is_loaded()) {
    object_load_status_ = absl::FailedPreconditionError("ROM not loaded");
    return;
  }
  const auto& rom_data = rom()->vector();

  // Enhanced object loading with comprehensive validation
  int object_pointer = 0;
  const auto table_status =
      GetObjectPointerTablePc(rom_data, &object_pointer, true, room_id_);
  if (!table_status.ok()) {
    object_load_status_ = table_status;
    LOG_ERROR("[LoadObjects]", "%s", table_status.ToString().c_str());
    return;
  }

  const int objects_location =
      ReadRoomObjectAddressPc(rom_data, object_pointer, room_id_);
  if (objects_location < 0 || objects_location + 1 >= (int)rom_->size()) {
    object_load_status_ =
        absl::FailedPreconditionError("Room object stream pointer is invalid");
    return;
  }

  // Parse floor graphics and layout with validation
  if (objects_location + 1 < (int)rom_->size()) {
    if (is_floor_) {
      floor1_graphics_ =
          static_cast<uint8_t>(rom_data[objects_location] & 0x0F);
      floor2_graphics_ =
          static_cast<uint8_t>((rom_data[objects_location] >> 4) & 0x0F);
      LOG_DEBUG("[LoadObjects]",
                "Room %d: Set floor1_graphics_=%d, floor2_graphics_=%d",
                room_id_, floor1_graphics_, floor2_graphics_);
    }

    layout_id_ =
        static_cast<uint8_t>((rom_data[objects_location + 1] >> 2) & 0x07);
  }

  // Reloading object graphics must not discard unsaved contents edits. Parsing
  // annotates chest objects but never consumes these persistent records.
  if (!chests_dirty()) {
    LoadChests();
  }

  // Parse objects with enhanced error handling
  ParseObjectsFromLocation(objects_location + 2);

  // Load custom collision map if present, unless unsaved edits already exist
  // (e.g. from a multi-room collision import before the room was first opened).
  if (!custom_collision_dirty_) {
    // Custom collision pointers only cover the contiguous 0x000..0x13F rooms.
    if (room_id_ >= ContiguousRoomPointerCount(rom_->vector())) {
      custom_collision_dirty_ = false;
    } else if (auto res = LoadCustomCollisionMap(rom_, room_id_); res.ok()) {
      custom_collision_ = std::move(res.value());
    }
    custom_collision_dirty_ = false;
  }
  objects_loaded_ = true;
  object_load_status_ = absl::OkStatus();
  MarkGraphicsDirty();
  MarkLayoutDirty();
  MarkObjectsDirty();
}

void Room::LoadObjectsFromEncodedStream(
    absl::Span<const uint8_t> encoded_stream) {
  object_load_status_ = absl::OkStatus();
  // Same steps as LoadObjects(), with the stream bytes supplied by the caller
  // instead of the room's pointer-table slot. Nothing here marks the room as
  // having unsaved changes; the ROM is only read.
  if (encoded_stream.size() >= 2) {
    if (is_floor_) {
      floor1_graphics_ = static_cast<uint8_t>(encoded_stream[0] & 0x0F);
      floor2_graphics_ = static_cast<uint8_t>((encoded_stream[0] >> 4) & 0x0F);
    }
    layout_id_ = static_cast<uint8_t>((encoded_stream[1] >> 2) & 0x07);
  }

  if (!chests_dirty()) {
    LoadChests();
  }

  ParseObjectsFromBytes(encoded_stream.data(),
                        static_cast<int>(encoded_stream.size()), 2);

  if (!custom_collision_dirty_) {
    // Custom collision pointers only cover the contiguous 0x000..0x13F rooms.
    if (rom_ == nullptr || !rom_->is_loaded() ||
        room_id_ >= ContiguousRoomPointerCount(rom_->vector())) {
      custom_collision_dirty_ = false;
    } else if (auto res = LoadCustomCollisionMap(rom_, room_id_); res.ok()) {
      custom_collision_ = std::move(res.value());
    }
    custom_collision_dirty_ = false;
  }
  objects_loaded_ = true;
  MarkGraphicsDirty();
  MarkLayoutDirty();
  MarkObjectsDirty();
}

void Room::ParseObjectsFromLocation(int objects_location) {
  const auto& rom_data = rom()->vector();
  ParseObjectsFromBytes(rom_data.data(), static_cast<int>(rom_->size()),
                        objects_location);
}

void Room::ParseObjectsFromBytes(const uint8_t* data, int data_size,
                                 int objects_location) {

  // Clear existing objects before parsing to prevent accumulation on reload
  tile_objects_.clear();
  doors_.clear();
  door_marker_ = false;
  z3_staircases_.clear();
  int nbr_of_staircase = 0;

  // Without a ROM (tests, previews) five-byte $F7 records stay enabled. A ROM
  // with the OOSO table uses them. A ROM without it (an Oracle edit ROM before
  // the ASM build installs OOSO at $73:9000) uses them only when the room was
  // given a non-empty expanded catalog or an explicit build-recipe / code-folder
  // OOSO declaration; otherwise it keeps vanilla three-byte object $F7.
  const bool expanded_records =
      rom_ == nullptr || !rom_->is_loaded() ||
      expanded_object_records_enabled_ ||
      RomHasExpandedObjectTable(rom_->vector()) ||
      (expanded_catalog_ && !expanded_catalog_->objects().empty());

  int pos = objects_location;
  uint8_t b1 = 0;
  uint8_t b2 = 0;
  uint8_t b3 = 0;
  int layer = 0;
  bool door = false;
  bool end_read = false;

  // Enhanced parsing loop with bounds checking
  // ASM: Main object loop logic (implicit in structure)
  while (!end_read && pos < data_size) {
    // Check if we have enough bytes to read
    if (pos + 1 >= data_size) {
      break;
    }

    b1 = data[pos];
    b2 = data[pos + 1];

    // ASM Marker: 0xFF 0xFF - End of object list (next list in USDASM order).
    // Stored in RoomObject::layer_ as list index for EncodeObjects():
    //   0 = primary list (drawn to BG1/upper object buffer by default)
    //   1 = BG2 overlay list
    //   2 = BG1 overlay list (ObjectDrawer uses BG3 enum; still BG1 object path)
    if (b1 == 0xFF && b2 == 0xFF) {
      pos += 2;  // Jump to next layer
      layer++;
      LOG_DEBUG(
          "Room", "Room %03X: Object list transition to index %d (%s)",
          room_id_, layer,
          layer == 1 ? "BG2 overlay" : (layer == 2 ? "BG1 overlay" : "END"));
      door = false;
      if (layer == 3) {
        break;
      }
      continue;
    }

    // ASM Marker: 0xF0 0xFF - Start of Door List
    // See RoomDraw_DoorObject ($018916) logic
    if (b1 == 0xF0 && b2 == 0xFF) {
      pos += 2;  // Jump to door section
      door = true;
      door_marker_ = true;
      continue;
    }

    if (door) {
      pos += 2;
      // Handle door objects
      // ASM format (from RoomDraw_DoorObject):
      //   b1: bits 4-7 = position index, bits 0-1 = direction
      //   b2: door type (full byte)
      auto decoded_door = Door::FromRomBytes(b1, b2);
      LOG_DEBUG("Room",
                "ParseDoor: room=%d b1=0x%02X b2=0x%02X pos=%d dir=%d type=%d",
                room_id_, b1, b2, decoded_door.position,
                static_cast<int>(decoded_door.direction),
                static_cast<int>(decoded_door.type));
      doors_.push_back(decoded_door);
      continue;
    }

    // Check if we have enough bytes for 3-byte object data
    if (pos + 2 >= data_size) {
      break;
    }

    b3 = data[pos + 2];
    if (expanded_records && IsExpandedObjectRecord(b1, b3)) {
      if (pos + 4 >= data_size) {
        break;
      }
      const uint8_t b4 = data[pos + 3];
      const uint8_t b5 = data[pos + 4];
      pos += 5;

      RoomObject r = RoomObject::DecodeExpandedObjectFromBytes(
          b1, b2, b3, b4, b5, static_cast<uint8_t>(layer));
      LOG_DEBUG("Room",
                "Room %03X: Expanded object 0x%03X (param=%u flags=0x%X) at "
                "(%d,%d) stream=%d",
                room_id_, r.expanded_id_, r.size_, r.expanded_flags_, r.x_,
                r.y_, layer);
      r.SetRom(rom_);
      tile_objects_.push_back(r);
      continue;
    }

    pos += 3;

    // ASM: RoomDraw_RoomObject ($01893C)
    // Handles Subtype 1, 2, 3 parsing based on byte values
    RoomObject r = RoomObject::DecodeObjectFromBytes(
        b1, b2, b3, static_cast<uint8_t>(layer));

    LOG_DEBUG(
        "Room", "Room %03X: Object 0x%03X at (%d,%d) stream=%d (%s)", room_id_,
        r.id_, r.x_, r.y_, layer,
        layer == 0 ? "Primary" : (layer == 1 ? "BG2 overlay" : "BG1 overlay"));

    // Validate object ID before adding to the room
    // Object IDs can be up to 12-bit (0xFFF) to support Type 3 objects
    if (r.id_ >= 0 && r.id_ <= 0xFFF) {
      r.SetRom(rom_);
      tile_objects_.push_back(r);

      // Handle special object types (staircases, chests, etc.)
      HandleSpecialObjects(r.id_, r.x(), r.y(), nbr_of_staircase);
    }
  }
}

// ============================================================================
// Object Saving Implementation (Phase 1, Task 1.3)
// ============================================================================

std::vector<uint8_t> Room::EncodeObjects() const {
  std::vector<uint8_t> bytes;

  // Organize objects by ROM object-stream index (0=primary, 1=BG2 overlay,
  // 2=BG1 overlay), stored in RoomObject::layer_ / GetLayerValue().
  std::vector<RoomObject> layer0_objects;
  std::vector<RoomObject> layer1_objects;
  std::vector<RoomObject> layer2_objects;

  // IMPORTANT: Torches and pushable blocks are stored in global per-dungeon
  // tables (see USDASM: LoadAndBuildRoom $01:873A). They are drawn after the
  // room object stream passes, so they must never be encoded into the room
  // object stream.
  for (const auto& obj : tile_objects_) {
    if ((obj.options() & ObjectOption::Torch) != ObjectOption::Nothing) {
      continue;
    }
    if ((obj.options() & ObjectOption::Block) != ObjectOption::Nothing) {
      continue;
    }
    switch (obj.GetLayerValue()) {
      case 0:
        layer0_objects.push_back(obj);
        break;
      case 1:
        layer1_objects.push_back(obj);
        break;
      case 2:
        layer2_objects.push_back(obj);
        break;
    }
  }

  // Object stream format (USDASM bank_01.asm LoadAndBuildRoom / RoomDraw_DrawAllObjects):
  // - List index 0 (primary) terminated by $FFFF
  // - List index 1 (BG2 overlay) terminated by $FFFF
  // - List index 2 (BG1 overlay) ends with door marker $FFF0 (bytes F0 FF), then
  //   2-byte door entries, and finally $FFFF which terminates both the door
  //   list and the third object list.
  //
  // The door marker is emitted whenever there are doors, and for a doorless
  // room unless its loaded stream omitted it (some ROM rooms end list 2 with a
  // bare $FFFF). Keeping that form lets an unchanged room re-encode exactly.

  auto append_encoded_object = [&bytes](const RoomObject& obj) {
    if (obj.is_expanded_) {
      const auto encoded = obj.EncodeExpandedObjectToBytes();
      bytes.push_back(encoded.b1);
      bytes.push_back(encoded.b2);
      bytes.push_back(encoded.b3);
      bytes.push_back(encoded.b4);
      bytes.push_back(encoded.b5);
      return;
    }
    const auto encoded = obj.EncodeObjectToBytes();
    bytes.push_back(encoded.b1);
    bytes.push_back(encoded.b2);
    bytes.push_back(encoded.b3);
  };

  // Encode list index 0 (primary)
  for (const auto& obj : layer0_objects) {
    append_encoded_object(obj);
  }
  bytes.push_back(0xFF);
  bytes.push_back(0xFF);

  // Encode list index 1 (BG2 overlay)
  for (const auto& obj : layer1_objects) {
    append_encoded_object(obj);
  }
  bytes.push_back(0xFF);
  bytes.push_back(0xFF);

  // Encode list index 2 (BG1 overlay)
  for (const auto& obj : layer2_objects) {
    append_encoded_object(obj);
  }

  // ASM marker 0xF0 0xFF - start of door list (RoomDraw_DrawAllObjects checks
  // for word $FFF0).
  if (door_marker_ || !doors_.empty()) {
    bytes.push_back(0xF0);
    bytes.push_back(0xFF);
  }
  for (const auto& door : doors_) {
    auto [b1, b2] = door.EncodeBytes();
    bytes.push_back(b1);
    bytes.push_back(b2);
  }

  // Door list terminator (word $FFFF). This is also the list-2 terminator.
  bytes.push_back(0xFF);
  bytes.push_back(0xFF);

  return bytes;
}

std::vector<uint8_t> Room::EncodeSprites() const {
  std::vector<uint8_t> bytes;

  for (const auto& sprite : sprites_) {
    uint8_t b1, b2, b3;

    // b3 is simply the ID
    b3 = sprite.id();

    // b2 = (X & 0x1F) | ((Flags & 0x07) << 5)
    // Flags 0-2 come from b2 5-7
    b2 = (sprite.x() & 0x1F) | ((sprite.subtype() & 0x07) << 5);

    // b1 = (Y & 0x1F) | ((Flags & 0x18) << 2) | ((Layer & 1) << 7)
    // Flags 3-4 come from b1 5-6. (0x18 is 00011000)
    // Layer bit 0 comes from b1 7
    b1 = (sprite.y() & 0x1F) | ((sprite.subtype() & 0x18) << 2) |
         ((sprite.layer() & 0x01) << 7);

    bytes.push_back(b1);
    bytes.push_back(b2);
    bytes.push_back(b3);

    // Key drops are stored as hidden marker sprites immediately after the
    // sprite that owns the drop. Keep these bytes in sync with LoadSprites().
    if (sprite.key_drop() == 1) {
      bytes.insert(bytes.end(),
                   {kSmallKeyDropYAndFlags, 0x00, kKeyDropSpriteId});
    } else if (sprite.key_drop() == 2) {
      bytes.insert(bytes.end(), {kBigKeyDropYAndFlags, 0x00, kKeyDropSpriteId});
    }
  }

  // Terminator
  bytes.push_back(0xFF);

  return bytes;
}

namespace {

int FindMaxUsedSpriteAddressInData(const std::vector<uint8_t>& rom_data) {
  int sprite_pointer = 0;
  if (!GetSpritePointerTablePc(rom_data, &sprite_pointer).ok()) {
    return kSpritesDataEndExclusive;
  }

  const int hard_end =
      std::min(static_cast<int>(rom_data.size()), kSpritesDataEndExclusive);
  if (hard_end <= 0) {
    return kSpritesDataEndExclusive;
  }

  const auto room_layout = ResolveDungeonRoomLayout(rom_data);
  const int room_count =
      room_layout.ok() ? room_layout->room_count : kNumberOfRooms;
  const int sprite_table_end = sprite_pointer + (kNumberOfRooms * 2);
  int ext_spr_table_begin = -1;
  int ext_spr_table_end = -1;
  if (room_layout.ok() && room_layout->is_expanded() &&
      room_layout->extra_room_count() > 0 &&
      room_layout->extended_sprite_pointer_pc > 0) {
    ext_spr_table_begin =
        static_cast<int>(room_layout->extended_sprite_pointer_pc);
    ext_spr_table_end =
        ext_spr_table_begin + (room_layout->extra_room_count() * 2);
  }
  int v2_spr_table_begin = -1;
  int v2_spr_table_end = -1;
  if (room_layout.ok() && room_layout->has_v2_tables()) {
    v2_spr_table_begin = static_cast<int>(room_layout->v2_sprite_pointer_pc);
    v2_spr_table_end = v2_spr_table_begin + (kOosrV2ExtraRoomCount * 2);
  }
  const auto in_pointer_table = [&](int addr) {
    if (addr >= sprite_pointer && addr < sprite_table_end) {
      return true;
    }
    if (v2_spr_table_begin >= 0 && addr >= v2_spr_table_begin &&
        addr < v2_spr_table_end) {
      return true;
    }
    return ext_spr_table_begin >= 0 && addr >= ext_spr_table_begin &&
           addr < ext_spr_table_end;
  };

  int max_used = std::min(hard_end, std::max(kSpritesData, sprite_table_end));
  if (ext_spr_table_begin >= kSpritesDataEmptyRoom &&
      ext_spr_table_begin < hard_end) {
    max_used = std::max(max_used, std::min(hard_end, ext_spr_table_end));
  }
  if (v2_spr_table_begin >= kSpritesDataEmptyRoom &&
      v2_spr_table_begin < hard_end) {
    max_used = std::max(max_used, std::min(hard_end, v2_spr_table_end));
  }
  std::unordered_set<int> visited_addresses;
  for (int room_id = 0; room_id < room_count; ++room_id) {
    const int sprite_address =
        ReadRoomSpriteAddressPc(rom_data, sprite_pointer, room_id);
    if (sprite_address < 0 || sprite_address >= hard_end ||
        in_pointer_table(sprite_address)) {
      continue;
    }
    if (!visited_addresses.insert(sprite_address).second) {
      continue;
    }

    const int stream_size =
        MeasureSpriteStreamSize(rom_data, sprite_address, hard_end);
    const int stream_end = sprite_address + stream_size;
    if (stream_end > max_used) {
      max_used = stream_end;
    }
  }

  return max_used;
}

}  // namespace

int FindMaxUsedSpriteAddress(Rom* rom) {
  if (!rom || !rom->is_loaded()) {
    return kSpritesDataEndExclusive;
  }
  return FindMaxUsedSpriteAddressInData(rom->vector());
}

absl::StatusOr<SpriteRelocationPlan> PlanBank09SpriteRelocation(
    const std::vector<uint8_t>& rom_data, int room_id,
    const std::vector<uint8_t>& encoded_bytes,
    bool require_inhabited_vanilla_region) {
  ASSIGN_OR_RETURN(const auto room_layout, ResolveDungeonRoomLayout(rom_data));
  if (room_id < 0 || room_id >= room_layout.room_count) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  if (encoded_bytes.empty() || encoded_bytes.back() != 0xFF ||
      (encoded_bytes.size() % 3) != 1) {
    return absl::InvalidArgumentError(
        "Encoded sprite payload must be N*3 bytes plus 0xFF terminator");
  }

  int sprite_pointer = 0;
  RETURN_IF_ERROR(GetSpritePointerTablePc(rom_data, &sprite_pointer));
  const int sprite_table_end = sprite_pointer + (kNumberOfRooms * 2);
  int ext_spr_table_begin = -1;
  int ext_spr_table_end = -1;
  if (room_layout.is_expanded() && room_layout.extra_room_count() > 0 &&
      room_layout.extended_sprite_pointer_pc > 0) {
    ext_spr_table_begin =
        static_cast<int>(room_layout.extended_sprite_pointer_pc);
    ext_spr_table_end =
        ext_spr_table_begin + (room_layout.extra_room_count() * 2);
  }
  int v2_spr_table_begin = -1;
  int v2_spr_table_end = -1;
  if (room_layout.has_v2_tables()) {
    v2_spr_table_begin = static_cast<int>(room_layout.v2_sprite_pointer_pc);
    v2_spr_table_end = v2_spr_table_begin + (kOosrV2ExtraRoomCount * 2);
  }
  const auto in_pointer_table = [&](int addr) {
    if (addr >= sprite_pointer && addr < sprite_table_end) {
      return true;
    }
    if (v2_spr_table_begin >= 0 && addr >= v2_spr_table_begin &&
        addr < v2_spr_table_end) {
      return true;
    }
    return ext_spr_table_begin >= 0 && addr >= ext_spr_table_begin &&
           addr < ext_spr_table_end;
  };
  constexpr int kBank09PcStart = 0x48000;
  constexpr int kBank09PcEnd = 0x50000;
  if (sprite_pointer < kBank09PcStart || sprite_table_end > kBank09PcEnd) {
    return absl::FailedPreconditionError(
        "Sprite pointer table crosses LoROM bank $09 bounds");
  }

  const int old_sprite_address =
      ReadRoomSpriteAddressPc(rom_data, sprite_pointer, room_id);
  if (old_sprite_address < 0 ||
      old_sprite_address >= static_cast<int>(rom_data.size()) ||
      in_pointer_table(old_sprite_address)) {
    return absl::OutOfRangeError("Sprite address out of range");
  }

  if (require_inhabited_vanilla_region) {
    const int hard_end =
        std::min(static_cast<int>(rom_data.size()), kSpritesDataEndExclusive);
    bool inhabited = old_sprite_address >= kSpritesDataEmptyRoom &&
                     old_sprite_address < hard_end;
    if (!inhabited) {
      for (int r = 0; r < room_layout.room_count; ++r) {
        const int addr = ReadRoomSpriteAddressPc(rom_data, sprite_pointer, r);
        if (addr < 0 || addr >= hard_end || in_pointer_table(addr)) {
          continue;
        }
        const int stream_end =
            addr + MeasureSpriteStreamSize(rom_data, addr, hard_end);
        if (stream_end > kSpritesData) {
          inhabited = true;
          break;
        }
      }
    }
    if (!inhabited) {
      return absl::ResourceExhaustedError(absl::StrFormat(
          "Room %d sprite stream at PC 0x%06X uses storage outside bank-$09 "
          "vanilla bounds without --manifest; repacking is required",
          room_id, old_sprite_address));
    }
  }

  const uint8_t sort_mode = rom_data[old_sprite_address];
  int write_pos = FindMaxUsedSpriteAddressInData(rom_data);
  const size_t required_size = 1u + encoded_bytes.size();
  const int hard_end =
      std::min(static_cast<int>(rom_data.size()), kSpritesDataEndExclusive);
  // On OOSR expanded ROMs, the split sprite pointer table ($09:EABC) and its
  // reserved bank-$09 sprite pool can sit before a trailing vanilla room near
  // kSpritesDataEndExclusive (e.g., room $00F7 at $09:EC88). When the tail
  // cannot fit the stream, fall back to the first verified zero-filled gap
  // after the OOSR v1 split pointer table that avoids all live sprite streams
  // and split pointer tables.
  if (room_layout.is_expanded() && ext_spr_table_end >= kSpritesData &&
      ext_spr_table_end >= sprite_table_end && ext_spr_table_end < hard_end &&
      (write_pos < kSpritesData || write_pos < sprite_table_end ||
       static_cast<size_t>(write_pos) + required_size >
           static_cast<size_t>(hard_end))) {
    std::vector<std::pair<int, int>> occupied;
    if (v2_spr_table_begin >= ext_spr_table_end &&
        v2_spr_table_begin < hard_end) {
      occupied.emplace_back(v2_spr_table_begin,
                            std::min(hard_end, v2_spr_table_end));
    }
    std::unordered_set<int> visited;
    for (int r = 0; r < room_layout.room_count; ++r) {
      const int addr = ReadRoomSpriteAddressPc(rom_data, sprite_pointer, r);
      if (addr < 0 || addr >= hard_end || in_pointer_table(addr)) {
        continue;
      }
      if (!visited.insert(addr).second) {
        continue;
      }
      const int end = std::min(
          hard_end, addr + MeasureSpriteStreamSize(rom_data, addr, hard_end));
      if (end > ext_spr_table_end) {
        occupied.emplace_back(std::max(ext_spr_table_end, addr), end);
      }
    }
    std::sort(occupied.begin(), occupied.end());
    std::vector<std::pair<int, int>> merged;
    for (const auto& interval : occupied) {
      if (merged.empty() || interval.first > merged.back().second) {
        merged.push_back(interval);
      } else {
        merged.back().second = std::max(merged.back().second, interval.second);
      }
    }
    auto find_zero_run = [&](int gap_begin, int gap_end) -> int {
      size_t run = 0;
      for (int pos = gap_begin; pos < gap_end; ++pos) {
        if (rom_data[pos] == 0x00) {
          ++run;
          if (run >= required_size) {
            return pos - static_cast<int>(required_size) + 1;
          }
        } else {
          run = 0;
        }
      }
      return -1;
    };
    int cursor = ext_spr_table_end;
    int gap_pos = -1;
    for (const auto& interval : merged) {
      if (interval.first > cursor) {
        gap_pos = find_zero_run(cursor, interval.first);
        if (gap_pos >= 0) {
          break;
        }
      }
      cursor = std::max(cursor, interval.second);
    }
    if (gap_pos < 0 && cursor < hard_end) {
      gap_pos = find_zero_run(cursor, hard_end);
    }
    if (gap_pos >= 0) {
      write_pos = gap_pos;
    }
  }
  if (write_pos < kSpritesData || write_pos < sprite_table_end ||
      static_cast<size_t>(write_pos) + required_size >
          static_cast<size_t>(kSpritesDataEndExclusive)) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Not enough sprite data space. Need %d bytes at 0x%06X, "
        "region ends at 0x%06X; repacking is required",
        static_cast<int>(required_size), write_pos, kSpritesDataEndExclusive));
  }
  if (static_cast<size_t>(write_pos) + required_size > rom_data.size()) {
    const int required_end = write_pos + static_cast<int>(required_size);
    return absl::OutOfRangeError(
        absl::StrFormat("ROM too small for sprite relocation write (need "
                        "end=0x%06X, size=0x%06X)",
                        required_end, static_cast<int>(rom_data.size())));
  }

  if (require_inhabited_vanilla_region) {
    for (size_t i = 0; i < required_size; ++i) {
      const uint8_t byte = rom_data[write_pos + i];
      if (byte != 0x00 && byte != 0xFF) {
        return absl::PermissionDeniedError(absl::StrFormat(
            "Sprite relocation target 0x%06X-0x%06X overlaps non-empty ROM "
            "bytes at PC 0x%06X; repacking is required",
            write_pos, static_cast<int>(write_pos + required_size),
            static_cast<int>(write_pos + i)));
      }
    }
  }

  const uint32_t target_snes = PcToSnes(static_cast<uint32_t>(write_pos));
  const uint32_t target_end_snes =
      PcToSnes(static_cast<uint32_t>(write_pos + required_size - 1));
  if ((target_snes >> 16) != 0x09u || (target_snes & 0xFFFFu) < 0x8000u ||
      (target_end_snes >> 16) != 0x09u) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Sprite relocation target PC 0x%06X crosses LoROM bank $09 bounds",
        write_pos));
  }

  ASSIGN_OR_RETURN(const auto ptr_slot, ResolveRoomSpritePointerSlot(
                                            rom_data, sprite_pointer, room_id));
  const int ptr_off = static_cast<int>(ptr_slot.slot_pc);
  const uint32_t source_snes =
      (static_cast<uint32_t>(ptr_slot.bank) << 16) |
      static_cast<uint32_t>(rom_data[ptr_off]) |
      (static_cast<uint32_t>(rom_data[ptr_off + 1]) << 8);

  SpriteRelocationPlan plan;
  plan.source_data_pc = static_cast<uint32_t>(old_sprite_address);
  plan.target_data_pc = static_cast<uint32_t>(write_pos);
  plan.source_snes_address = source_snes;
  plan.target_snes_address = target_snes;
  plan.pointer_slot_pc = static_cast<uint32_t>(ptr_off);
  plan.relocated_stream.reserve(required_size);
  plan.relocated_stream.push_back(sort_mode);
  plan.relocated_stream.insert(plan.relocated_stream.end(),
                               encoded_bytes.begin(), encoded_bytes.end());
  plan.pointer_bytes = {static_cast<uint8_t>(target_snes & 0xFFu),
                        static_cast<uint8_t>((target_snes >> 8) & 0xFFu)};
  plan.write_ranges = {
      {plan.target_data_pc,
       plan.target_data_pc + static_cast<uint32_t>(required_size)},
      {plan.pointer_slot_pc, plan.pointer_slot_pc + 2u},
  };
  return plan;
}

absl::Status RelocateSpriteData(Rom* rom, int room_id,
                                const std::vector<uint8_t>& encoded_bytes) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(auto plan, PlanBank09SpriteRelocation(
                                  rom->vector(), room_id, encoded_bytes,
                                  /*require_inhabited_vanilla_region=*/false));
  ScopedRomTransaction transaction(*rom);
  RETURN_IF_ERROR(rom->WriteVector(static_cast<int>(plan.target_data_pc),
                                   std::move(plan.relocated_stream)));
  RETURN_IF_ERROR(rom->WriteByte(static_cast<int>(plan.pointer_slot_pc),
                                 plan.pointer_bytes[0]));
  RETURN_IF_ERROR(rom->WriteByte(static_cast<int>(plan.pointer_slot_pc + 1),
                                 plan.pointer_bytes[1]));
  transaction.Commit();
  return absl::OkStatus();
}

std::vector<std::pair<uint32_t, uint32_t>> Room::StreamSavePlan::write_ranges()
    const {
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  const auto add = [&](uint32_t address, size_t size) {
    ranges.emplace_back(address, address + static_cast<uint32_t>(size));
  };
  for (const auto& [address, bytes] : direct_writes) {
    add(address, bytes.size());
  }
  if (direct_long_write.has_value()) {
    add(direct_long_write->first, 3);
  }
  if (relocation.has_value()) {
    for (const auto& write : relocation->payload_writes) {
      add(write.address, write.bytes.size());
    }
    for (const auto& write : relocation->pointer_writes) {
      add(write.address, write.bytes.size());
    }
    for (const auto& write : relocation->auxiliary_pointer_writes) {
      add(write.address, write.bytes.size());
    }
  }
  return ranges;
}

absl::Status Room::ApplyStreamSavePlan(const StreamSavePlan& plan) {
  if (rom_ && rom::IsNativeSpecialOverworldLayout(rom_->InspectLyraLayout())) {
    const auto baseline = rom_->vector();
    auto candidate = baseline;
    ASSIGN_OR_RETURN(auto ranges, StageStreamSavePlan(plan, candidate));
    return rom_->CommitNativeNonOverworldImage(baseline, std::move(candidate),
                                               ranges);
  }
  if (plan.relocation.has_value()) {
    return ApplyDungeonStreamWritePlan(rom_, *plan.relocation);
  }
  for (const auto& [address, bytes] : plan.direct_writes) {
    RETURN_IF_ERROR(rom_->WriteVector(address, bytes));
  }
  if (plan.direct_long_write.has_value()) {
    RETURN_IF_ERROR(rom_->WriteLong(plan.direct_long_write->first,
                                    plan.direct_long_write->second));
  }
  return absl::OkStatus();
}

absl::StatusOr<Room::StagedRanges> Room::StageStreamSavePlan(
    const StreamSavePlan& plan, std::vector<uint8_t>& image) const {
  if (rom_ == nullptr || image.size() != rom_->vector().size()) {
    return absl::InvalidArgumentError(
        "Staging image must be a same-size copy of the room's ROM");
  }
  if (plan.relocation.has_value()) {
    RETURN_IF_ERROR(
        StageDungeonStreamWritePlan(*rom_, *plan.relocation, image));
    return plan.write_ranges();
  }
  const auto stage = [&image](uint32_t address,
                              const std::vector<uint8_t>& bytes) {
    if (static_cast<uint64_t>(address) + bytes.size() > image.size()) {
      return absl::OutOfRangeError("Staged room write is outside the ROM");
    }
    std::copy(bytes.begin(), bytes.end(), image.begin() + address);
    return absl::OkStatus();
  };
  for (const auto& [address, bytes] : plan.direct_writes) {
    RETURN_IF_ERROR(stage(address, bytes));
  }
  if (plan.direct_long_write.has_value()) {
    const uint32_t value = plan.direct_long_write->second;
    RETURN_IF_ERROR(stage(plan.direct_long_write->first,
                          {static_cast<uint8_t>(value & 0xFF),
                           static_cast<uint8_t>((value >> 8) & 0xFF),
                           static_cast<uint8_t>((value >> 16) & 0xFF)}));
  }
  return plan.write_ranges();
}

absl::StatusOr<Room::StagedRanges> Room::StageObjectSave(
    const DungeonStreamLayout* layout, std::vector<uint8_t>& image) const {
  ASSIGN_OR_RETURN(const StreamSavePlan plan, PlanObjectSave(layout));
  return StageStreamSavePlan(plan, image);
}

absl::StatusOr<Room::StagedRanges> Room::StageSpriteSave(
    const DungeonStreamLayout* layout, std::vector<uint8_t>& image) const {
  ASSIGN_OR_RETURN(const StreamSavePlan plan, PlanSpriteSave(layout));
  return StageStreamSavePlan(plan, image);
}

absl::StatusOr<Room::StagedRanges> Room::StageObjectStreamHeaderSave(
    const DungeonStreamLayout* layout, std::vector<uint8_t>& image) const {
  ASSIGN_OR_RETURN(const StreamSavePlan plan,
                   PlanObjectStreamHeaderSave(layout));
  return StageStreamSavePlan(plan, image);
}

absl::StatusOr<Room::StagedRanges> Room::StageRoomHeaderSave(
    std::vector<uint8_t>& image) const {
  ASSIGN_OR_RETURN(const StreamSavePlan plan, PlanRoomHeaderSave());
  return StageStreamSavePlan(plan, image);
}

absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
ExchangeRoomObjectSlots(Rom* rom,
                        const std::vector<RoomObjectSlotRequest>& requests,
                        const DungeonStreamLayout* layout) {
  struct Slot {
    int room_id = 0;
    size_t need = 0;
    size_t capacity = 0;
    uint32_t address = 0;
    uint32_t door_offset = 0;
    bool movable = false;
    bool overflows() const { return movable && need > capacity; }
  };
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  if (rom == nullptr)
    return absl::InvalidArgumentError("ROM pointer is null");
  if (requests.size() < 2)
    return ranges;

  const auto baseline = rom->vector();
  std::vector<Slot> slots;
  for (const auto& request : requests) {
    Slot slot{.room_id = request.room_id, .need = request.bytes};
    if (request.room_id >= 0 && request.room_id < kMaxOosrV1DungeonRooms) {
      const auto info = GetObjectStreamInfo(baseline, request.room_id);
      if (info.ok() && !info->shared && info->capacity() > 2) {
        slot.address = info->address;
        slot.capacity = info->capacity();
        slot.movable = true;
      }
    }
    slots.push_back(slot);
  }
  if (std::none_of(slots.begin(), slots.end(),
                   [](const Slot& slot) { return slot.overflows(); }))
    return ranges;

  for (auto& slot : slots) {
    if (!slot.movable)
      continue;
    slot.movable = false;
    const auto source = ReadDungeonObjectStream(*rom, slot.room_id);
    const auto door_pointer = rom->ReadLong(kDoorPointers + slot.room_id * 3);
    if (!source.ok() || source->data_pc != slot.address || !door_pointer.ok() ||
        *door_pointer == 0)
      continue;
    const auto offset = DungeonObjectDoorListOffset(source->encoded_stream);
    if (!offset.ok())
      continue;
    // A separate door list stays with its room. One pointing just before its
    // own list is a known stale pointer, corrected by the save that follows.
    const uint32_t doors = SnesToPc(*door_pointer);
    if (doors != slot.address + *offset && doors + 2 != slot.address + *offset)
      continue;
    slot.door_offset = *offset;
    slot.movable = true;
  }

  const auto fits = [&](const Slot& room,
                        const Slot& slot) -> absl::StatusOr<bool> {
    if (!room.movable || !slot.movable || room.need > slot.capacity)
      return false;
    if (!layout)
      return true;
    ASSIGN_OR_RETURN(const bool blocked,
                     DungeonStreamRequiresCopyOnWrite(
                         *rom, slot.room_id, DungeonStreamKind::kObject,
                         *layout, room.need));
    return !blocked;
  };

  // owner[slot] is the request that will use that slot. Each pass finds the
  // shortest cycle that gives one overflowing room a slot and still fits every
  // room it displaces, so a chain of swaps resolves as well as a single pair.
  std::vector<size_t> owner(slots.size());
  std::iota(owner.begin(), owner.end(), size_t{0});
  for (size_t start = 0; start < slots.size(); ++start) {
    if (!slots[owner[start]].movable ||
        slots[owner[start]].need <= slots[start].capacity)
      continue;
    constexpr size_t kUnseen = std::numeric_limits<size_t>::max();
    std::vector<size_t> previous(slots.size(), kUnseen);
    std::vector<size_t> queue{start};
    std::optional<size_t> last;
    for (size_t head = 0; head < queue.size() && !last; ++head) {
      const size_t from = queue[head];
      for (size_t to = 0; to < slots.size(); ++to) {
        if (to == from || (to != start && previous[to] != kUnseen))
          continue;
        ASSIGN_OR_RETURN(const bool ok, fits(slots[owner[from]], slots[to]));
        if (!ok)
          continue;
        if (to == start) {
          last = from;
          break;
        }
        previous[to] = from;
        queue.push_back(to);
      }
    }
    if (!last)
      continue;
    const size_t displaced = owner[*last];
    for (size_t at = *last; at != start; at = previous[at])
      owner[at] = owner[previous[at]];
    owner[start] = displaced;
  }

  int table_pc = 0;
  RETURN_IF_ERROR(GetObjectPointerTablePc(baseline, &table_pc));
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> writes;
  for (size_t i = 0; i < slots.size(); ++i) {
    if (owner[i] == i)
      continue;
    const Slot& slot = slots[i];
    const Slot& room = slots[owner[i]];
    const auto pointer = [&](uint32_t entry_pc, uint32_t destination) {
      // Keep the room's own slow or fast bank mirror.
      const uint32_t snes =
          PcToSnes(destination) | ((baseline[entry_pc + 2] & 0x80u) << 16);
      writes.emplace_back(
          entry_pc, std::vector<uint8_t>{static_cast<uint8_t>(snes),
                                         static_cast<uint8_t>(snes >> 8),
                                         static_cast<uint8_t>(snes >> 16)});
    };
    pointer(table_pc + room.room_id * 3, slot.address);
    pointer(kDoorPointers + room.room_id * 3, slot.address + slot.door_offset);
    // Floors and layout belong to the room. The header save that may follow
    // only changes the fields that were edited.
    std::vector<uint8_t> header(baseline.begin() + room.address,
                                baseline.begin() + room.address + 2);
    RETURN_IF_ERROR(CheckDungeonObjectWriteDoors(*rom, slot.room_id,
                                                 slot.address, header, true));
    writes.emplace_back(slot.address, std::move(header));
  }
  for (const auto& [address, bytes] : writes)
    ranges.emplace_back(address, address + bytes.size());
  if (writes.empty())
    return ranges;
  if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
    auto candidate = baseline;
    for (const auto& [address, bytes] : writes)
      std::copy(bytes.begin(), bytes.end(), candidate.begin() + address);
    RETURN_IF_ERROR(rom->CommitNativeNonOverworldImage(
        baseline, std::move(candidate), ranges));
  } else {
    for (const auto& [address, bytes] : writes)
      RETURN_IF_ERROR(rom->WriteVector(address, bytes));
  }
  return ranges;
}

absl::StatusOr<Room::StreamSavePlan> Room::PlanObjectSave(
    const DungeonStreamLayout* layout) const {
  StreamSavePlan plan;
  if (rom_ == nullptr) {
    return absl::InvalidArgumentError("ROM pointer is null");
  }
  if (!object_stream_dirty()) {
    return plan;
  }
  for (const auto& object : tile_objects_) {
    if (UsesRoomObjectStream(object)) {
      RETURN_IF_ERROR(ValidateRoomObjectStreamEntryForSave(object));
    }
  }

  const auto& rom_data = rom_->vector();
  const auto encoded_bytes = EncodeObjects();
  const auto stream_info_or = GetObjectStreamInfo(rom_data, room_id_);
  if (!stream_info_or.ok()) {
    if (layout != nullptr && room_id_ >= kMaxOosrV1DungeonRooms &&
        room_id_ < ResolveRoomCount(rom_data)) {
      std::vector<uint8_t> replacement = {
          static_cast<uint8_t>((floor1_graphics_ & 0x0F) |
                               ((floor2_graphics_ & 0x0F) << 4)),
          static_cast<uint8_t>((layout_id_ & 0x07) << 2)};
      replacement.insert(replacement.end(), encoded_bytes.begin(),
                         encoded_bytes.end());
      ASSIGN_OR_RETURN(
          auto relocation,
          PlanRelocateDungeonStream(*rom_, room_id_, DungeonStreamKind::kObject,
                                    *layout, std::move(replacement)));
      plan.relocation = std::move(relocation);
      return plan;
    }
    return stream_info_or.status();
  }
  const PhysicalStreamInfo stream_info = *stream_info_or;
  bool requires_copy_on_write = false;
  if (layout != nullptr) {
    ASSIGN_OR_RETURN(requires_copy_on_write,
                     DungeonStreamRequiresCopyOnWrite(
                         *rom_, room_id_, DungeonStreamKind::kObject, *layout,
                         encoded_bytes.size() + 2u));
  }
  const int write_pos = stream_info.address + 2;
  const int door_list_offset = static_cast<int>(encoded_bytes.size()) -
                               static_cast<int>(doors_.size()) * 2 - 2;
  if (door_list_offset < 0) {
    return absl::FailedPreconditionError("Invalid encoded door list offset");
  }
  int door_pointer_slot = kDoorPointers + (room_id_ * 3);
  if (room_id_ >= kMaxOosrV1DungeonRooms) {
    const auto door_layout = ResolveDungeonRoomLayout(rom_data);
    const auto v2_door_slot =
        door_layout.ok() ? ResolveV2RoomDoorSlotPc(*door_layout, room_id_)
                         : std::nullopt;
    if (!v2_door_slot.has_value()) {
      return absl::OutOfRangeError("Door pointer slot is out of range");
    }
    door_pointer_slot = static_cast<int>(*v2_door_slot);
  }
  if (door_pointer_slot < 0 ||
      door_pointer_slot + 2 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Door pointer slot is out of range");
  }
  ASSIGN_OR_RETURN(const uint32_t source_door_pointer,
                   rom_->ReadLong(door_pointer_slot));
  // Preserve the source slow/fast bank mirror when updating the door pointer.
  uint32_t encoded_door_pointer = PcToSnes(write_pos + door_list_offset);
  encoded_door_pointer |= source_door_pointer & 0x800000u;

  const auto source = ReadDungeonObjectStream(*rom_, room_id_);
  if (!source.ok() && source_door_pointer != 0 && !layout) {
    return source.status();
  }
  bool keep_detached_doors = false;
  if (source_door_pointer != 0 && source.ok()) {
    ASSIGN_OR_RETURN(keep_detached_doors,
                     KeepDetachedDungeonDoors(
                         *source, source_door_pointer,
                         std::span(encoded_bytes).subspan(door_list_offset)));
  }
  if (keep_detached_doors)
    encoded_door_pointer = source_door_pointer;
  if (source_door_pointer == encoded_door_pointer && source.ok() &&
      source->data_pc == static_cast<uint32_t>(stream_info.address) &&
      source->encoded_stream.size() == encoded_bytes.size() + 2u &&
      std::equal(encoded_bytes.begin(), encoded_bytes.end(),
                 source->encoded_stream.begin() + 2)) {
    return plan;
  }
  const auto relocate = [&]() -> absl::StatusOr<StreamSavePlan> {
    if (stream_info.address + 2 > static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("Object stream header is out of range");
    }
    std::vector<uint8_t> replacement = {rom_data[stream_info.address],
                                        rom_data[stream_info.address + 1]};
    replacement.insert(replacement.end(), encoded_bytes.begin(),
                       encoded_bytes.end());
    ASSIGN_OR_RETURN(
        auto relocation,
        PlanRelocateDungeonStream(*rom_, room_id_, DungeonStreamKind::kObject,
                                  *layout, std::move(replacement)));
    plan.relocation = std::move(relocation);
    return plan;
  };
  if (stream_info.shared || requires_copy_on_write) {
    if (layout != nullptr) {
      return relocate();
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room %d object stream at PC 0x%06X is shared; repacking is required",
        room_id_, stream_info.address));
  }
  if (stream_info.capacity() <= 2) {
    if (layout != nullptr) {
      return relocate();
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room %d object stream has no safe physical boundary", room_id_));
  }

  const int available_payload_size = stream_info.capacity() - 2;
  if (encoded_bytes.size() > static_cast<size_t>(available_payload_size)) {
    if (layout != nullptr) {
      return relocate();
    }
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Not enough ROM space: %d bytes short. Room %d object data too "
        "large: needs %d, available %d",
        static_cast<int>(encoded_bytes.size()) - available_payload_size,
        room_id_, static_cast<int>(encoded_bytes.size()),
        available_payload_size));
  }

  const auto door_status = CheckDungeonObjectWriteDoors(
      *rom_, room_id_, write_pos, encoded_bytes, keep_detached_doors);
  if (!door_status.ok()) {
    if (layout)
      return relocate();
    return door_status;
  }
  plan.direct_writes.emplace_back(write_pos, encoded_bytes);
  if (!keep_detached_doors) {
    plan.direct_long_write = std::make_pair(
        static_cast<uint32_t>(door_pointer_slot), encoded_door_pointer);
  }
  return plan;
}

absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
Room::GetObjectSaveWriteRanges(const DungeonStreamLayout* layout) const {
  ASSIGN_OR_RETURN(const StreamSavePlan plan, PlanObjectSave(layout));
  return plan.write_ranges();
}

absl::Status Room::SaveObjects(const DungeonStreamLayout* layout) {
  ASSIGN_OR_RETURN(const StreamSavePlan plan, PlanObjectSave(layout));
  RETURN_IF_ERROR(ApplyStreamSavePlan(plan));
  if (object_stream_dirty()) {
    ClearObjectStreamDirty();
  }
  return absl::OkStatus();
}

absl::StatusOr<Room::StreamSavePlan> Room::PlanObjectStreamHeaderSave(
    const DungeonStreamLayout* layout) const {
  StreamSavePlan plan;
  if (rom_ == nullptr) {
    return absl::InvalidArgumentError("ROM pointer is null");
  }
  if (!object_stream_header_dirty()) {
    return plan;
  }
  if (floor1_graphics_ > 0x0F || floor2_graphics_ > 0x0F) {
    return absl::InvalidArgumentError(
        "Dungeon floor graphics values must be in range 0..15");
  }
  if (layout_id_ > 0x07) {
    return absl::InvalidArgumentError(
        "Dungeon layout ID must be in range 0..7");
  }

  const auto& rom_data = rom_->vector();
  ASSIGN_OR_RETURN(const PhysicalStreamInfo stream_info,
                   GetObjectStreamInfo(rom_data, room_id_));
  if (stream_info.address < 0 ||
      stream_info.address + 1 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Object stream header is out of range");
  }

  const uint8_t dirty_mask = save_dirty_state_.object_stream_header;
  auto patch_header = [&](std::vector<uint8_t>* stream) -> absl::Status {
    if (stream == nullptr || stream->size() < 2) {
      return absl::DataLossError(
          "Object stream is missing its two-byte header");
    }
    if ((dirty_mask & kObjectHeaderFloor1Dirty) != 0) {
      (*stream)[0] = static_cast<uint8_t>(((*stream)[0] & 0xF0) |
                                          (floor1_graphics_ & 0x0F));
    }
    if ((dirty_mask & kObjectHeaderFloor2Dirty) != 0) {
      (*stream)[0] =
          static_cast<uint8_t>(((*stream)[0] & 0x0F) | (floor2_graphics_ << 4));
    }
    if ((dirty_mask & kObjectHeaderLayoutDirty) != 0) {
      (*stream)[1] = static_cast<uint8_t>(((*stream)[1] & 0xE3) |
                                          ((layout_id_ & 0x07) << 2));
    }
    return absl::OkStatus();
  };

  bool requires_copy_on_write = stream_info.shared;
  std::vector<uint8_t> replacement;
  if (layout != nullptr) {
    if (layout->kind != DungeonStreamKind::kObject) {
      return absl::InvalidArgumentError(
          "Object-stream header save requires an object stream layout");
    }
    ASSIGN_OR_RETURN(const DungeonStreamInventory inventory,
                     InventoryDungeonStreams(*rom_, *layout));
    if (!inventory.ok()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Dungeon stream inventory has %zu issue(s); refusing object "
          "header save",
          inventory.issues.size()));
    }
    const DungeonStreamRecord* header_record = nullptr;
    if (room_id_ >= 0 &&
        static_cast<size_t>(room_id_) < inventory.streams.size()) {
      header_record = &inventory.streams[room_id_];
    } else if (room_id_ >= 0) {
      for (const auto& reserved : inventory.reserved_streams) {
        if (reserved.room_id == static_cast<uint32_t>(room_id_) &&
            reserved.valid) {
          header_record = &reserved;
          break;
        }
      }
    }
    if (header_record == nullptr) {
      return absl::OutOfRangeError(
          "Room ID is outside the dungeon stream layout");
    }
    replacement = header_record->encoded_stream;
    bool layout_requires_copy_on_write = false;
    ASSIGN_OR_RETURN(layout_requires_copy_on_write,
                     DungeonStreamRequiresCopyOnWrite(
                         *rom_, room_id_, DungeonStreamKind::kObject, *layout,
                         replacement.size()));
    requires_copy_on_write =
        requires_copy_on_write || layout_requires_copy_on_write;
  }

  std::vector<uint8_t> header = {rom_data[stream_info.address],
                                 rom_data[stream_info.address + 1]};
  RETURN_IF_ERROR(patch_header(&header));
  if (header[0] == rom_data[stream_info.address] &&
      header[1] == rom_data[stream_info.address + 1]) {
    return plan;
  }

  // Header edits never own door data, including their own independent list.
  const auto door_status = CheckDungeonObjectWriteDoors(
      *rom_, room_id_, stream_info.address, header, true);
  if (!door_status.ok() && !layout)
    return door_status;
  if (requires_copy_on_write || !door_status.ok()) {
    if (layout == nullptr) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room %d object stream at PC 0x%06X is shared; a copy-on-write "
          "manifest is required to save its header",
          room_id_, stream_info.address));
    }
    RETURN_IF_ERROR(patch_header(&replacement));
    ASSIGN_OR_RETURN(
        auto relocation,
        PlanRelocateDungeonStream(*rom_, room_id_, DungeonStreamKind::kObject,
                                  *layout, std::move(replacement)));
    plan.relocation = std::move(relocation);
    return plan;
  }

  plan.direct_writes.emplace_back(stream_info.address, std::move(header));
  return plan;
}

absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
Room::GetObjectStreamHeaderSaveWriteRanges(
    const DungeonStreamLayout* layout) const {
  ASSIGN_OR_RETURN(const StreamSavePlan plan,
                   PlanObjectStreamHeaderSave(layout));
  return plan.write_ranges();
}

absl::Status Room::SaveObjectStreamHeader(const DungeonStreamLayout* layout) {
  ASSIGN_OR_RETURN(const StreamSavePlan plan,
                   PlanObjectStreamHeaderSave(layout));
  RETURN_IF_ERROR(ApplyStreamSavePlan(plan));
  if (object_stream_header_dirty()) {
    ClearObjectStreamHeaderDirty();
  }
  return absl::OkStatus();
}

absl::StatusOr<Room::StreamSavePlan> Room::PlanSpriteSave(
    const DungeonStreamLayout* layout) const {
  StreamSavePlan plan;
  if (rom_ == nullptr) {
    return absl::InvalidArgumentError("ROM pointer is null");
  }
  if (!sprites_dirty()) {
    return plan;
  }

  const auto& rom_data = rom_->vector();
  if (room_id_ < 0 || room_id_ >= ResolveRoomCount(rom_data)) {
    return absl::OutOfRangeError("Room ID out of range");
  }

  ASSIGN_OR_RETURN(const PhysicalStreamInfo stream_info,
                   GetSpriteStreamInfo(rom_data, room_id_));
  const auto encoded_bytes = EncodeSprites();
  bool requires_copy_on_write = false;
  if (layout != nullptr) {
    ASSIGN_OR_RETURN(requires_copy_on_write,
                     DungeonStreamRequiresCopyOnWrite(
                         *rom_, room_id_, DungeonStreamKind::kSprite, *layout,
                         encoded_bytes.size() + 1u));
  }
  // Undo can restore a stream byte-for-byte while leaving its dirty bit set.
  // A no-op needs neither a new allocation nor an in-place write. Parse the
  // complete live stream first so a matching prefix in a longer or malformed
  // stream cannot be mistaken for an unchanged payload.
  const uint64_t source_payload_address =
      static_cast<uint64_t>(stream_info.address) + 1u;
  if (source_payload_address <= rom_data.size() &&
      encoded_bytes.size() <= rom_data.size() - source_payload_address) {
    const auto source = ReadDungeonSpriteStream(*rom_, room_id_);
    if (source.ok() &&
        source->data_pc == static_cast<uint32_t>(stream_info.address) &&
        source->encoded_stream.size() == encoded_bytes.size() + 1u &&
        std::equal(encoded_bytes.begin(), encoded_bytes.end(),
                   source->encoded_stream.begin() + 1)) {
      return plan;
    }
  }
  const auto relocate = [&]() -> absl::StatusOr<StreamSavePlan> {
    std::vector<uint8_t> replacement = {rom_data[stream_info.address]};
    replacement.insert(replacement.end(), encoded_bytes.begin(),
                       encoded_bytes.end());
    ASSIGN_OR_RETURN(
        auto relocation,
        PlanRelocateDungeonStream(*rom_, room_id_, DungeonStreamKind::kSprite,
                                  *layout, std::move(replacement)));
    plan.relocation = std::move(relocation);
    return plan;
  };
  if (stream_info.shared || requires_copy_on_write) {
    if (layout != nullptr) {
      return relocate();
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room %d sprite stream at PC 0x%06X is shared; repacking is required",
        room_id_, stream_info.address));
  }
  if (stream_info.capacity() <= 1) {
    if (layout != nullptr) {
      return relocate();
    }
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room %d sprite stream has no safe physical boundary", room_id_));
  }

  const int available_payload_size = stream_info.capacity() - 1;
  const int payload_address = stream_info.address + 1;
  if (payload_address < 0 ||
      payload_address >= static_cast<int>(rom_->size())) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Room %d has invalid sprite payload address", room_id_));
  }

  if (static_cast<int>(encoded_bytes.size()) > available_payload_size) {
    if (layout != nullptr) {
      return relocate();
    }
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Not enough ROM space: %d bytes short. Room %d sprite data too "
        "large: needs %d, available %d; repacking is required",
        static_cast<int>(encoded_bytes.size()) - available_payload_size,
        room_id_, static_cast<int>(encoded_bytes.size()),
        available_payload_size));
  }

  plan.direct_writes.emplace_back(payload_address, encoded_bytes);
  return plan;
}

absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
Room::GetSpriteSaveWriteRanges(const DungeonStreamLayout* layout) const {
  ASSIGN_OR_RETURN(const StreamSavePlan plan, PlanSpriteSave(layout));
  return plan.write_ranges();
}

absl::Status Room::SaveSprites(const DungeonStreamLayout* layout) {
  ASSIGN_OR_RETURN(const StreamSavePlan plan, PlanSpriteSave(layout));
  RETURN_IF_ERROR(ApplyStreamSavePlan(plan));
  if (sprites_dirty()) {
    ClearSpritesDirty();
  }
  return absl::OkStatus();
}

absl::Status Room::SaveRoomHeader() {
  ASSIGN_OR_RETURN(const StreamSavePlan plan, PlanRoomHeaderSave());
  RETURN_IF_ERROR(ApplyStreamSavePlan(plan));
  ClearHeaderDirty();
  return absl::OkStatus();
}

absl::StatusOr<Room::StreamSavePlan> Room::PlanRoomHeaderSave() const {
  if (rom_ == nullptr) {
    return absl::InvalidArgumentError("ROM pointer is null");
  }

  const auto& rom_data = rom()->vector();
  if (IsCompiledSplitTableRom(rom_data)) {
    return absl::FailedPreconditionError(
        "OOSR v2 compiled headers are read-only; edit the project's authoring "
        "ROM");
  }
  if (room_id_ < 0 || room_id_ >= ResolveRoomCount(rom_data)) {
    return absl::OutOfRangeError("Room ID out of range");
  }
  int header_location = 0;
  const auto room_layout = ResolveDungeonRoomLayout(rom_data);
  if (room_layout.ok() &&
      room_layout->version >= kExpandedRoomMetadataVersionV2) {
    // Staged OOSR v2: rooms 0x140.. index the split header table.
    ASSIGN_OR_RETURN(const uint32_t header_pc,
                     ResolveRoomHeaderPc(rom_data, room_id_));
    header_location = static_cast<int>(header_pc);
  } else {
    if (kRoomHeaderPointer < 0 ||
        kRoomHeaderPointer + 2 >= static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("Room header pointer out of range");
    }
    if (kRoomHeaderPointerBank < 0 ||
        kRoomHeaderPointerBank >= static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("Room header pointer bank out of range");
    }

    int header_pointer = (rom_data[kRoomHeaderPointer + 2] << 16) +
                         (rom_data[kRoomHeaderPointer + 1] << 8) +
                         rom_data[kRoomHeaderPointer];
    header_pointer = SnesToPc(header_pointer);

    int table_offset = header_pointer + (room_id_ * 2);
    if (table_offset < 0 ||
        table_offset + 1 >= static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("Room header table offset out of range");
    }

    const uint16_t header_word =
        static_cast<uint16_t>(rom_data[table_offset]) |
        (static_cast<uint16_t>(rom_data[table_offset + 1]) << 8);
    if (room_id_ >= kNumberOfRooms && header_word < 0x8000) {
      return absl::OutOfRangeError("Room header pointer is null or invalid");
    }
    int address = (rom_data[kRoomHeaderPointerBank] << 16) + header_word;
    header_location = SnesToPc(address);

    if (header_location < 0 ||
        header_location + 13 >= static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("Room header location out of range");
    }
  }

  // Build 14-byte header to match LoadRoomHeaderFromRom layout. The high
  // three bits are the BG2/layer mode; bit 0 is the dark-room flag. DarkRoom
  // is an editor enum value, not a raw high-bit value.
  uint8_t layer2_mode_for_save = layer2_mode_ & 0x07;
  if (bg2() != background2::DarkRoom) {
    layer2_mode_for_save = static_cast<uint8_t>(bg2()) & 0x07;
  }
  const bool dark_room =
      IsLight() || is_dark_ || bg2() == background2::DarkRoom;
  uint8_t byte0 = static_cast<uint8_t>(
      (layer2_mode_for_save << 5) |
      ((static_cast<uint8_t>(collision()) & 0x07) << 2) |
      (rom_data[header_location] & 0x02) | (dark_room ? 1 : 0));
  // Preserve the full palette set ID byte (USDASM LoadRoomHeader uses 8-bit).
  uint8_t byte1 = palette_;
  // Byte 7 stores the pit target layer in bits 0-1 followed by the first
  // three staircase target layers in consecutive two-bit fields.
  uint8_t byte7 =
      (pits_.target_layer & 0x03) | ((staircase_plane(0) & 0x03) << 2) |
      ((staircase_plane(1) & 0x03) << 4) | ((staircase_plane(2) & 0x03) << 6);
  const uint8_t byte8 = static_cast<uint8_t>(
      (rom_data[header_location + 8] & 0xFC) | (staircase_plane(3) & 0x03));

  ASSIGN_OR_RETURN(const uint32_t msg_addr,
                   ResolveRoomMessageIdPc(rom_data, room_id_));

  StreamSavePlan plan;
  plan.direct_writes.emplace_back(
      static_cast<uint32_t>(header_location),
      std::vector<uint8_t>{
          byte0, byte1, blockset_, spriteset_, static_cast<uint8_t>(effect()),
          static_cast<uint8_t>(tag1()), static_cast<uint8_t>(tag2()), byte7,
          byte8, holewarp_, staircase_room(0), staircase_room(1),
          staircase_room(2), staircase_room(3)});
  plan.direct_writes.emplace_back(
      static_cast<uint32_t>(msg_addr),
      std::vector<uint8_t>{static_cast<uint8_t>(message_id_ & 0xFF),
                           static_cast<uint8_t>((message_id_ >> 8) & 0xFF)});
  return plan;
}

// ============================================================================
// Object Manipulation Methods (Phase 3)
// ============================================================================

absl::Status Room::AddObject(const RoomObject& object) {
  // Validate object
  if (!ValidateObject(object)) {
    return absl::InvalidArgumentError("Invalid object parameters");
  }

  // Add to internal list
  tile_objects_.push_back(object);
  objects_loaded_ = true;
  MarkSaveDirtyForTileObject(object);

  return absl::OkStatus();
}

absl::Status Room::RemoveObject(size_t index) {
  if (index >= tile_objects_.size()) {
    return absl::OutOfRangeError("Object index out of range");
  }

  MarkSaveDirtyForTileObject(tile_objects_[index]);
  tile_objects_.erase(tile_objects_.begin() + index);
  objects_loaded_ = true;
  MarkObjectsDirty();

  return absl::OkStatus();
}

absl::Status Room::UpdateObject(size_t index, const RoomObject& object) {
  if (index >= tile_objects_.size()) {
    return absl::OutOfRangeError("Object index out of range");
  }

  if (!ValidateObject(object)) {
    return absl::InvalidArgumentError("Invalid object parameters");
  }

  MarkSaveDirtyForTileObject(tile_objects_[index]);
  tile_objects_[index] = object;
  objects_loaded_ = true;
  MarkSaveDirtyForTileObject(object);

  return absl::OkStatus();
}

absl::StatusOr<size_t> Room::FindObjectAt(int x, int y, int layer) const {
  for (size_t i = 0; i < tile_objects_.size(); i++) {
    const auto& obj = tile_objects_[i];
    if (obj.x() == x && obj.y() == y && obj.GetLayerValue() == layer) {
      return i;
    }
  }
  return absl::NotFoundError("No object found at position");
}

bool Room::ValidateObject(const RoomObject& object) const {
  if (object.is_expanded_) {
    return ValidateRoomObjectStreamEntryForSave(object).ok();
  }

  // Validate position (0-63 for both X and Y)
  if (object.x() < 0 || object.x() > 63)
    return false;
  if (object.y() < 0 || object.y() > 63)
    return false;

  // Validate layer (0-2)
  if (object.GetLayerValue() < 0 || object.GetLayerValue() > 2)
    return false;

  // Validate object ID range
  if (object.id_ < 0 || object.id_ > 0xFFF)
    return false;

  // Validate size for Type 1 objects
  if (object.id_ < 0x100 && object.size() > 15)
    return false;

  return true;
}

void Room::HandleSpecialObjects(short oid, uint8_t posX, uint8_t posY,
                                int& nbr_of_staircase) {
  // The public C staircase record borrows its label. Keep destination labels
  // alive independently of Room copies, moves, reloads, and destruction.
  static const auto kStaircaseLabels = [] {
    std::array<std::string, 256> labels;
    for (size_t room = 0; room < labels.size(); ++room) {
      labels[room] = absl::StrCat("To ", room);
    }
    return labels;
  }();

  // Handle staircase objects
  for (short stair : kStairsObjects) {
    if (stair == oid) {
      if (nbr_of_staircase < 4) {
        tile_objects_.back().set_options(ObjectOption::Stairs |
                                         tile_objects_.back().options());
        z3_staircases_.push_back(
            {posX, posY,
             kStaircaseLabels[staircase_rooms_[nbr_of_staircase]].c_str()});
        nbr_of_staircase++;
      } else {
        tile_objects_.back().set_options(ObjectOption::Stairs |
                                         tile_objects_.back().options());
        z3_staircases_.push_back({posX, posY, "To ???"});
      }
      break;
    }
  }

  // Handle chest objects
  if (IsStatefulChestObjectId(oid)) {
    tile_objects_.back().set_options(ObjectOption::Chest |
                                     tile_objects_.back().options());
  }
}

void Room::LoadSprites(bool resolve_names) {
  const auto& rom_data = rom()->vector();
  // Avoid duplicate entries if callers reload sprite data on the same room.
  sprites_.clear();
  sprites_loaded_ = false;
  if (room_id_ < 0 || room_id_ >= ResolveRoomCount(rom_data)) {
    return;
  }

  int sprite_pointer = 0;
  if (!GetSpritePointerTablePc(rom_data, &sprite_pointer).ok()) {
    return;
  }

  int sprite_address =
      ReadRoomSpriteAddressPc(rom_data, sprite_pointer, room_id_);
  if (sprite_address < 0 ||
      sprite_address + 1 >= static_cast<int>(rom_data.size())) {
    return;
  }

  // First byte is the SortSprites mode (0 or 1), not sprite data.
  const int bank_end =
      std::min<int>(rom_data.size(), (sprite_address | 0x7FFF) + 1);
  sprite_address += 1;

  while (sprite_address < bank_end) {
    uint8_t b1 = rom_data[sprite_address];
    if (b1 == 0xFF) {
      sprites_loaded_ = true;
      return;
    }
    if (bank_end - sprite_address < 3)
      break;
    uint8_t b2 = rom_data[sprite_address + 1];
    uint8_t b3 = rom_data[sprite_address + 2];

    // A marker modifies its carrier. A leading marker has no carrier and
    // remains an ordinary stream entry so it can round-trip without data loss.
    if (!sprites_.empty() && b3 == kKeyDropSpriteId && b2 == 0 &&
        (b1 == kSmallKeyDropYAndFlags || b1 == kBigKeyDropYAndFlags)) {
      sprites_.back().set_key_drop(b1 == kSmallKeyDropYAndFlags ? 1 : 2);
    } else {
      sprites_.emplace_back(b3, (b2 & 0x1F), (b1 & 0x1F),
                            ((b2 & 0xE0) >> 5) + ((b1 & 0x60) >> 2),
                            (b1 & 0x80) >> 7, resolve_names);
    }

    sprite_address += 3;
  }

  sprites_.clear();
}

void Room::LoadChests() {
  chests_in_room_.clear();
  chests_loaded_ = false;
  if (!rom_ || !rom_->is_loaded()) {
    return;
  }
  const auto& rom_data = rom()->vector();
  if (kChestsDataPointer1 + 2 >= static_cast<int>(rom_data.size()) ||
      kChestsLengthPointer + 1 >= static_cast<int>(rom_data.size())) {
    return;
  }
  const auto expanded = rom::InspectExpandedTables(rom_data);
  if (!expanded.ok()) {
    return;
  }
  const size_t capacity_records =
      (expanded->has_value() && (*expanded)->has_chests_512())
          ? static_cast<size_t>((*expanded)->chest_capacity)
          : static_cast<size_t>(kChestTableCapacityRecords);

  const int cpos = static_cast<int>(SnesToPc(
      (static_cast<uint32_t>(rom_data[kChestsDataPointer1 + 2]) << 16) |
      (static_cast<uint32_t>(rom_data[kChestsDataPointer1 + 1]) << 8) |
      rom_data[kChestsDataPointer1]));
  const size_t byte_length =
      (static_cast<size_t>(rom_data[kChestsLengthPointer + 1]) << 8) |
      rom_data[kChestsLengthPointer];
  const size_t bounded_byte_length = std::min<size_t>(
      byte_length, cpos >= 0 && cpos < static_cast<int>(rom_data.size())
                       ? rom_data.size() - static_cast<size_t>(cpos)
                       : 0);
  const size_t record_count = std::min<size_t>(
      bounded_byte_length / kChestTableRecordSize, capacity_records);

  for (size_t i = 0; i < record_count; ++i) {
    const size_t offset =
        static_cast<size_t>(cpos) + (i * kChestTableRecordSize);
    if ((((rom_data[offset + 1] << 8) + rom_data[offset]) & 0x7FFF) ==
        room_id_) {
      // There's a chest in that room !
      bool big = false;
      if ((((rom_data[offset + 1] << 8) + rom_data[offset]) & 0x8000) ==
          0x8000) {
        big = true;
      }

      chests_in_room_.emplace_back(chest_data{rom_data[offset + 2], big});
    }
  }
  chests_loaded_ = true;
}

void Room::LoadDoors() {
  auto rom_data = rom()->vector();

  // Doors are loaded as part of the object stream in LoadObjects()
  // When the parser encounters 0xF0 0xFF, it enters door mode
  // Door objects have format: b1 (position/direction), b2 (type)
  // Door encoding: b1 = (door_pos << 4) | (door_dir & 0x03)
  //                     position in bits 4-7, direction in bits 0-1
  //                b2 = door_type (full byte, values 0x00, 0x02, 0x04, etc.)
  // This is already handled in ParseObjectsFromLocation()

  LOG_DEBUG("Room",
            "LoadDoors for room %d - doors are loaded via object stream",
            room_id_);
}

// The legacy torch loader has no status result and accepts a segment ending
// at the declared table length. Verify its framing before trusting a new load.
absl::Status ValidateDungeonTorchTable(const Rom& rom, int room_id) {
  ASSIGN_OR_RETURN(const auto length, rom.ReadWord(kTorchesLengthPointer));
  constexpr uint16_t kMaxTorchTableBytes = 0x120;
  if (length > kMaxTorchTableBytes || (length & 1) != 0 ||
      static_cast<uint64_t>(kTorchData) + length > rom.size()) {
    return absl::FailedPreconditionError(
        "Torch table has an invalid length or lies outside the ROM");
  }
  size_t offset = 0;
  bool found_room = false;
  while (offset < length) {
    ASSIGN_OR_RETURN(const auto segment_room,
                     rom.ReadWord(kTorchData + offset));
    offset += 2;
    // Standalone end markers are tolerated by the existing table reader.
    if (segment_room == 0xFFFF)
      continue;
    if (segment_room >= ResolveRoomCount(rom.vector())) {
      return absl::FailedPreconditionError(
          "Torch table has an invalid room ID");
    }
    if (segment_room == room_id) {
      if (found_room) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Torch table contains duplicate segments for room %03X", room_id));
      }
      found_room = true;
    }
    bool terminated = false;
    while (offset < length) {
      ASSIGN_OR_RETURN(const auto entry, rom.ReadWord(kTorchData + offset));
      offset += 2;
      if (entry == 0xFFFF) {
        terminated = true;
        break;
      }
    }
    if (!terminated) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Torch segment for room %03X has no end marker", segment_room));
    }
  }
  return absl::OkStatus();
}

void Room::LoadTorches() {
  auto rom_data = rom()->vector();

  // Read torch data length
  int bytes_count = (rom_data[kTorchesLengthPointer + 1] << 8) |
                    rom_data[kTorchesLengthPointer];

  LOG_DEBUG("Room", "LoadTorches: room_id=%d, bytes_count=%d", room_id_,
            bytes_count);

  // Avoid duplication if LoadTorches is called multiple times.
  tile_objects_.erase(
      std::remove_if(tile_objects_.begin(), tile_objects_.end(),
                     [](const RoomObject& obj) {
                       return (obj.options() & ObjectOption::Torch) !=
                              ObjectOption::Nothing;
                     }),
      tile_objects_.end());

  // Iterate through torch data to find torches for this room
  for (int i = 0; i < bytes_count; i += 2) {
    if (i + 1 >= bytes_count)
      break;

    uint8_t b1 = rom_data[kTorchData + i];
    uint8_t b2 = rom_data[kTorchData + i + 1];

    // Skip 0xFFFF markers
    if (b1 == 0xFF && b2 == 0xFF) {
      continue;
    }

    // Check if this entry is for our room
    uint16_t torch_room_id = (b2 << 8) | b1;
    if (torch_room_id == room_id_) {
      // Found torches for this room, read them
      i += 2;
      while (i < bytes_count) {
        if (i + 1 >= bytes_count)
          break;

        b1 = rom_data[kTorchData + i];
        b2 = rom_data[kTorchData + i + 1];

        // End of torch list for this room
        if (b1 == 0xFF && b2 == 0xFF) {
          break;
        }

        const LightableTorchEntry entry = DecodeLightableTorchEntry({b1, b2});

        // Create torch object (ID 0x150)
        RoomObject torch_obj(0x150, entry.px, entry.py, 0, entry.draw_layer);
        torch_obj.SetRom(rom_);
        torch_obj.set_options(ObjectOption::Torch);
        torch_obj.set_torch_reserved_bit(entry.reserved);
        torch_obj.lit_ = entry.lit;

        tile_objects_.push_back(torch_obj);

        LOG_DEBUG(
            "Room", "Loaded torch at (%d,%d) draw_layer=%d reserved=%d lit=%d",
            entry.px, entry.py, entry.draw_layer, entry.reserved, entry.lit);

        i += 2;
      }
      break;  // Found and processed our room's torches
    } else {
      // Skip to next room's torches
      i += 2;
      while (i < bytes_count) {
        if (i + 1 >= bytes_count)
          break;
        b1 = rom_data[kTorchData + i];
        b2 = rom_data[kTorchData + i + 1];
        if (b1 == 0xFF && b2 == 0xFF) {
          break;
        }
        i += 2;
      }
    }
  }
  torches_loaded_ = true;
}

namespace {

constexpr int kTorchesMaxSize = 0x120;  // ZScream Constants.TorchesMaxSize

struct TorchSegment {
  uint16_t room_id = 0;
  std::vector<uint8_t> bytes;
};

// Parse current ROM torch blob in authoring order for preserve-merge.
std::vector<TorchSegment> ParseRomTorchSegments(
    const std::vector<uint8_t>& rom_data, int bytes_count, int max_room_count) {
  std::vector<TorchSegment> segments;
  int i = 0;
  while (i + 1 < bytes_count && i < kTorchesMaxSize) {
    uint8_t b1 = rom_data[kTorchData + i];
    uint8_t b2 = rom_data[kTorchData + i + 1];
    if (b1 == 0xFF && b2 == 0xFF) {
      // Vanilla contains standalone $FFFF padding between two authored room
      // segments. Keep it as an unowned pass-through segment so a no-op save
      // remains byte-identical instead of compacting the table.
      TorchSegment padding;
      padding.room_id = 0xFFFF;
      padding.bytes = {0xFF, 0xFF};
      segments.push_back(std::move(padding));
      i += 2;
      continue;
    }
    uint16_t room_id = (b2 << 8) | b1;
    if (room_id >= max_room_count) {
      i += 2;
      continue;
    }
    TorchSegment seg;
    seg.room_id = room_id;
    seg.bytes.push_back(b1);
    seg.bytes.push_back(b2);
    i += 2;
    while (i + 1 < bytes_count && i < kTorchesMaxSize) {
      b1 = rom_data[kTorchData + i];
      b2 = rom_data[kTorchData + i + 1];
      if (b1 == 0xFF && b2 == 0xFF) {
        seg.bytes.push_back(0xFF);
        seg.bytes.push_back(0xFF);
        i += 2;
        break;
      }
      seg.bytes.push_back(b1);
      seg.bytes.push_back(b2);
      i += 2;
    }
    segments.push_back(std::move(seg));
  }
  return segments;
}

std::vector<uint8_t> EncodeTorchSegmentForRoom(int room_id, const Room& room) {
  std::vector<uint8_t> bytes;
  for (const auto& obj : room.GetTileObjects()) {
    if ((obj.options() & ObjectOption::Torch) == ObjectOption::Nothing) {
      continue;
    }
    if (bytes.empty()) {
      bytes.push_back(room_id & 0xFF);
      bytes.push_back((room_id >> 8) & 0xFF);
    }
    const LightableTorchBytes encoded = EncodeLightableTorchEntry({
        .px = static_cast<uint8_t>(obj.x()),
        .py = static_cast<uint8_t>(obj.y()),
        .draw_layer = static_cast<uint8_t>(obj.GetLayerValue() & 1),
        .reserved = obj.torch_reserved_bit(),
        .lit = obj.lit_,
    });
    bytes.push_back(encoded.low);
    bytes.push_back(encoded.high);
  }
  if (!bytes.empty()) {
    bytes.push_back(0xFF);
    bytes.push_back(0xFF);
  }
  return bytes;
}

absl::Status ValidateSpecialObjectDrawLayerSelector(const RoomObject& object,
                                                    int room_id,
                                                    const char* object_type) {
  const uint8_t selector = object.GetLayerValue();
  if (selector <= 1) {
    return absl::OkStatus();
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "%s in room 0x%03X has invalid special draw-layer selector %d; "
      "expected 0 "
      "(upper/BG1) or 1 (lower/BG2)",
      object_type, room_id, selector));
}

absl::Status ValidateLightableTorchForSave(const RoomObject& object,
                                           int room_id) {
  RETURN_IF_ERROR(
      ValidateSpecialObjectDrawLayerSelector(object, room_id, "Torch"));
  if (object.x() <= 0x3E && object.y() <= 0x3E) {
    return absl::OkStatus();
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "Torch in room 0x%03X has invalid position (%d,%d); expected x/y in "
      "range 0..62",
      room_id, object.x(), object.y()));
}

}  // namespace

namespace {

struct TorchSavePlan {
  std::vector<uint8_t> bytes;
  int room_limit = 0;
  bool any_owned_room = false;
  bool needs_write = false;
};

// Not a template: AppleClang 17 rejects absl errors built inside range-for
// loops of a function template instantiation (absl SourceLocation PrivateTag).
absl::StatusOr<TorchSavePlan> BuildTorchSavePlan(
    const Rom* rom, int room_count,
    const std::function<const Room*(int)>& room_lookup) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }

  const bool native =
      rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout());
  const auto& rom_data = rom->vector();
  const int max_room_count = ResolveRoomCount(rom_data);
  const int room_limit = std::clamp(room_count, 0, max_room_count);
  if (native) {
    bool dirty = false;
    for (int id = 0; id < room_limit; ++id) {
      const Room* room = room_lookup(id);
      if (room && room->torches_dirty()) {
        dirty = true;
        break;
      }
    }
    if (!dirty)
      return TorchSavePlan{};
  }
  if (kTorchesLengthPointer < 0 ||
      kTorchesLengthPointer + 1 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Torch length pointer is out of range");
  }
  int existing_count = (rom_data[kTorchesLengthPointer + 1] << 8) |
                       rom_data[kTorchesLengthPointer];
  if (native && (existing_count > kTorchesMaxSize || existing_count % 2)) {
    return absl::DataLossError(
        "Native dungeon torch table has an invalid length");
  }
  if (existing_count > kTorchesMaxSize) {
    existing_count = kTorchesMaxSize;
  }
  if (kTorchData < 0 ||
      static_cast<uint64_t>(kTorchData) + existing_count > rom_data.size()) {
    return absl::OutOfRangeError("Torch data is out of range");
  }
  auto rom_segments =
      ParseRomTorchSegments(rom_data, existing_count, max_room_count);

  TorchSavePlan plan;
  auto& bytes = plan.bytes;
  plan.room_limit = room_limit;
  std::vector<bool> owned_rooms(room_limit, false);
  std::vector<bool> seen_original_room(room_limit, false);
  std::vector<bool> emitted_owned_room(room_limit, false);
  std::vector<std::vector<uint8_t>> replacements(room_limit);
  bool any_owned_room = false;
  for (int room_id = 0; room_id < room_limit; ++room_id) {
    const Room* room = room_lookup(room_id);
    const bool room_owned =
        room != nullptr &&
        (room->torches_dirty() || (!native && room->AreTorchesLoaded()));
    if (!room_owned) {
      continue;
    }
    for (const auto& object : room->GetTileObjects()) {
      if ((object.options() & ObjectOption::Torch) != ObjectOption::Nothing) {
        RETURN_IF_ERROR(ValidateLightableTorchForSave(object, room_id));
      }
    }
    owned_rooms[room_id] = true;
    any_owned_room = true;
    replacements[room_id] = EncodeTorchSegmentForRoom(room_id, *room);
  }

  if (!any_owned_room) {
    return plan;
  }
  plan.any_owned_room = true;

  if (native) {
    size_t parsed = 0;
    for (const auto& segment : rom_segments) {
      const auto& data = segment.bytes;
      if (data.size() < 2 || data[data.size() - 2] != 0xFF ||
          data.back() != 0xFF) {
        return absl::DataLossError(
            "Native dungeon torch table has an unterminated segment");
      }
      parsed += data.size();
    }
    if (parsed != static_cast<size_t>(existing_count)) {
      return absl::DataLossError(
          "Native dungeon torch table contains an invalid room");
    }
  }

  for (const auto& segment : rom_segments) {
    if (segment.room_id < room_limit) {
      if (native && owned_rooms[segment.room_id] &&
          seen_original_room[segment.room_id]) {
        return absl::DataLossError(
            "Edited room has duplicate torch table segments");
      }
      seen_original_room[segment.room_id] = true;
      if (owned_rooms[segment.room_id]) {
        if (!emitted_owned_room[segment.room_id]) {
          bytes.insert(bytes.end(), replacements[segment.room_id].begin(),
                       replacements[segment.room_id].end());
          emitted_owned_room[segment.room_id] = true;
        }
        continue;
      }
    }
    bytes.insert(bytes.end(), segment.bytes.begin(), segment.bytes.end());
  }

  for (int room_id = 0; room_id < room_limit; ++room_id) {
    if (owned_rooms[room_id] && !seen_original_room[room_id] &&
        !replacements[room_id].empty()) {
      bytes.insert(bytes.end(), replacements[room_id].begin(),
                   replacements[room_id].end());
    }
  }

  if (bytes.size() > kTorchesMaxSize) {
    return absl::ResourceExhaustedError(
        absl::StrFormat("Torch data too large: %d bytes (max %d)", bytes.size(),
                        kTorchesMaxSize));
  }
  if (static_cast<uint64_t>(kTorchData) + bytes.size() > rom_data.size()) {
    return absl::OutOfRangeError("Torch save data is out of range");
  }

  const uint16_t current_len =
      static_cast<uint16_t>(rom_data[kTorchesLengthPointer]) |
      (static_cast<uint16_t>(rom_data[kTorchesLengthPointer + 1]) << 8);
  plan.needs_write =
      current_len != bytes.size() ||
      !std::equal(bytes.begin(), bytes.end(), rom_data.begin() + kTorchData);
  return plan;
}

// Compare both fields independently so an unrelated protected byte in the
// shared table cannot block a torch edit. Shrinking the table leaves its
// inactive tail untouched, just as the runtime length operand specifies.
Room::StagedRanges NativeTorchWriteRanges(const Rom& rom,
                                          const TorchSavePlan& plan) {
  Room::StagedRanges ranges;
  auto compare = [&](uint32_t offset, auto bytes) {
    for (size_t i = 0; i < bytes.size();) {
      if (rom.data()[offset + i] == bytes[i]) {
        ++i;
        continue;
      }
      const size_t begin = i++;
      while (i < bytes.size() && rom.data()[offset + i] != bytes[i])
        ++i;
      ranges.emplace_back(offset + begin, offset + i);
    }
  };
  const std::array<uint8_t, 2> length{
      static_cast<uint8_t>(plan.bytes.size()),
      static_cast<uint8_t>(plan.bytes.size() >> 8)};
  compare(kTorchesLengthPointer, length);
  compare(kTorchData, absl::MakeConstSpan(plan.bytes));
  return ranges;
}

template <typename RoomLookup>
absl::Status SaveAllTorchesImpl(Rom* rom, int room_count,
                                RoomLookup&& room_lookup) {
  ASSIGN_OR_RETURN(auto plan, BuildTorchSavePlan(rom, room_count, room_lookup));
  if (!plan.any_owned_room) {
    return absl::OkStatus();
  }

  if (plan.needs_write) {
    if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
      auto candidate = rom->vector();
      std::copy(plan.bytes.begin(), plan.bytes.end(),
                candidate.begin() + kTorchData);
      candidate[kTorchesLengthPointer] =
          static_cast<uint8_t>(plan.bytes.size());
      candidate[kTorchesLengthPointer + 1] =
          static_cast<uint8_t>(plan.bytes.size() >> 8);
      RETURN_IF_ERROR(rom->CommitNativeNonOverworldImage(
          rom->vector(), std::move(candidate),
          NativeTorchWriteRanges(*rom, plan)));
    } else {
      RETURN_IF_ERROR(rom->WriteWord(kTorchesLengthPointer,
                                     static_cast<uint16_t>(plan.bytes.size())));
      RETURN_IF_ERROR(rom->WriteVector(kTorchData, plan.bytes));
    }
  }
  for (int room_id = 0; room_id < plan.room_limit; ++room_id) {
    if (const Room* room = room_lookup(room_id);
        room != nullptr && room->torches_dirty()) {
      const_cast<Room*>(room)->ClearTorchesDirty();
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status SaveAllTorches(Rom* rom, absl::Span<const Room> rooms) {
  return SaveAllTorchesImpl(rom, static_cast<int>(rooms.size()),
                            [&rooms](int room_id) { return &rooms[room_id]; });
}

absl::Status SaveAllTorches(
    Rom* rom, int room_count,
    const std::function<const Room*(int)>& room_lookup) {
  return SaveAllTorchesImpl(rom, room_count, room_lookup);
}

absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
GetTorchSaveWriteRanges(const Rom* rom, int room_count,
                        const std::function<const Room*(int)>& room_lookup) {
  ASSIGN_OR_RETURN(const auto plan,
                   BuildTorchSavePlan(rom, room_count, room_lookup));
  if (!plan.needs_write) {
    return std::vector<std::pair<uint32_t, uint32_t>>{};
  }
  if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
    return NativeTorchWriteRanges(*rom, plan);
  }
  return std::vector<std::pair<uint32_t, uint32_t>>{
      {kTorchesLengthPointer, kTorchesLengthPointer + 2},
      {kTorchData, kTorchData + static_cast<uint32_t>(plan.bytes.size())}};
}

// Save only an explicit membership edit. Room destinations are saved in headers.
absl::Status SaveAllPits(Rom* rom) {
  return SaveAllPits(rom, nullptr);
}

absl::Status SaveAllPits(Rom* rom, PitDamageTable* pit_damage_table) {
  if (pit_damage_table != nullptr && pit_damage_table->dirty()) {
    RETURN_IF_ERROR(pit_damage_table->SaveToRom(rom));
    pit_damage_table->ClearDirty();
    return absl::OkStatus();
  }
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  // No pending edit means no writes. Re-encoding the "preserved" opcode
  // operands would treat arbitrary bytes in a custom handler as a table.
  return absl::OkStatus();
}

namespace {

constexpr int kBlocksRegionSize = 0x80;
constexpr std::array<int, 4> kBlocksPointerSlots = {
    kBlocksPointer1, kBlocksPointer2, kBlocksPointer3, kBlocksPointer4};

bool HalfOpenRangesOverlap(int first_begin, int first_end, int second_begin,
                           int second_end) {
  return first_begin < second_end && second_begin < first_end;
}

absl::Status ValidateBlocksLoaderPointerOperand(
    const std::vector<uint8_t>& rom_data, int operand_pc) {
  if (operand_pc <= 0 || operand_pc + 5 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Blocks pointer operand out of range");
  }
  // The block table pointers are the 3-byte operands in the US USDASM
  // bank_02 loader shape (#_02DAF9..#_02DB12):
  //   BF ll hh bb  LDA.l table+N*0x80,X
  //   9D ll hh     STA.w $7EF940+N*0x80,X
  // The data table starts at bank_04's
  // SpecialUnderworldObjects_pushable_block (#_04F1DE). Pinned against a real
  // vanilla ROM by
  // DungeonSaveRegionTest.BlocksLoaderPointerOperandsMatchUsdasmShape.
  //
  // Guard both sides before dereferencing or future repointing so a bad
  // constant or already-patched ROM cannot make the saver treat unrelated
  // instruction bytes as data pointers.
  if (rom_data[operand_pc - 1] != 0xBF || rom_data[operand_pc + 3] != 0x9D) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Blocks pointer operand at PC 0x%05X is not in the expected "
        "LDA.l ...,X / STA.w loader sequence",
        operand_pc));
  }
  return absl::OkStatus();
}

absl::Status PreflightBlocksLoaderDestinations(
    const std::vector<uint8_t>& rom_data, std::array<int, 4>* destination_pcs) {
  if (kBlocksLength < 0 ||
      kBlocksLength + 1 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Blocks length out of range");
  }

  for (size_t page = 0; page < kBlocksPointerSlots.size(); ++page) {
    const int operand_pc = kBlocksPointerSlots[page];
    RETURN_IF_ERROR(ValidateBlocksLoaderPointerOperand(rom_data, operand_pc));
    const int snes = (rom_data[operand_pc + 2] << 16) |
                     (rom_data[operand_pc + 1] << 8) | rom_data[operand_pc];
    const int data_pc = SnesToPc(snes);
    if (data_pc < 0 ||
        data_pc + kBlocksRegionSize > static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Blocks data region out of range for loader page %d", page + 1));
    }
    (*destination_pcs)[page] = data_pc;
  }

  constexpr int kLengthMetadataEnd = kBlocksLength + 2;
  for (size_t page = 0; page < destination_pcs->size(); ++page) {
    const int page_begin = (*destination_pcs)[page];
    const int page_end = page_begin + kBlocksRegionSize;
    if (HalfOpenRangesOverlap(page_begin, page_end, kBlocksLength,
                              kLengthMetadataEnd)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Blocks data page %d at PC [0x%05X, 0x%05X) overlaps block-table "
          "length metadata [0x%05X, 0x%05X)",
          page + 1, page_begin, page_end, kBlocksLength, kLengthMetadataEnd));
    }

    for (size_t loader = 0; loader < kBlocksPointerSlots.size(); ++loader) {
      // Each destination operand is embedded in a seven-byte loader
      // instruction: BF ll hh bb 9D ll hh. Treat the complete instruction as
      // metadata so a table write cannot corrupt either opcode or operand.
      const int loader_begin = kBlocksPointerSlots[loader] - 1;
      const int loader_end = kBlocksPointerSlots[loader] + 6;
      if (HalfOpenRangesOverlap(page_begin, page_end, loader_begin,
                                loader_end)) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Blocks data page %d at PC [0x%05X, 0x%05X) overlaps loader %d "
            "opcode/operand metadata [0x%05X, 0x%05X)",
            page + 1, page_begin, page_end, loader + 1, loader_begin,
            loader_end));
      }
    }

    for (size_t previous = 0; previous < page; ++previous) {
      const int previous_begin = (*destination_pcs)[previous];
      const int previous_end = previous_begin + kBlocksRegionSize;
      if (HalfOpenRangesOverlap(page_begin, page_end, previous_begin,
                                previous_end)) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Blocks data pages %d and %d overlap at PC ranges [0x%05X, "
            "0x%05X) and [0x%05X, 0x%05X)",
            previous + 1, page + 1, previous_begin, previous_end, page_begin,
            page_end));
      }
    }
  }

  return absl::OkStatus();
}

// Loader pages describe a 0x200-byte WRAM buffer, not 0x200 bytes of owned
// ROM storage. USDASM bank_04 places the vanilla block table at $04F1DE
// (PC 0x271DE) and the torch table at $04F36A (PC 0x2736A): only 99 four-byte
// block records fit. The fourth 128-byte loader read deliberately includes
// unused torch bytes; writes must stop before those bytes. Repointed block
// pages retain the full WRAM capacity only when their actual payload spans
// avoid the fixed torch allocation ($04F36A..$04F48A) and its length operand.
absl::Status PreflightBlocksPayloadDestinations(
    const std::array<int, 4>& destination_pcs, int byte_length) {
  if (byte_length < 0 || byte_length > 4 * kBlocksRegionSize ||
      byte_length % 4 != 0) {
    return absl::FailedPreconditionError(
        "Pushable-block length must contain whole four-byte records within "
        "the 0x200-byte WRAM buffer");
  }
  for (size_t page = 0; page < destination_pcs.size(); ++page) {
    const int offset = static_cast<int>(page) * kBlocksRegionSize;
    const int length = std::min(kBlocksRegionSize, byte_length - offset);
    if (length <= 0)
      break;
    const int begin = destination_pcs[page];
    const int end = begin + length;
    if (HalfOpenRangesOverlap(begin, end, kTorchData,
                              kTorchData + kTorchesMaxSize)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Pushable-block ROM capacity exceeded: loader page %d payload "
          "[0x%05X, 0x%05X) overlaps torch data [0x%05X, 0x%05X). "
          "Repoint the block data to independent ROM storage before growing "
          "this table.",
          page + 1, begin, end, kTorchData, kTorchData + kTorchesMaxSize));
    }
    if (HalfOpenRangesOverlap(begin, end, kTorchesLengthPointer,
                              kTorchesLengthPointer + 2)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Blocks loader page %d payload overlaps torch length metadata",
          page + 1));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status SaveAllBlocks(Rom* rom) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();
  if (kBlocksLength + 1 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Blocks length out of range");
  }
  int blocks_count =
      (rom_data[kBlocksLength + 1] << 8) | rom_data[kBlocksLength];
  std::array<int, 4> destination_pcs{};
  RETURN_IF_ERROR(
      PreflightBlocksLoaderDestinations(rom_data, &destination_pcs));
  RETURN_IF_ERROR(
      PreflightBlocksPayloadDestinations(destination_pcs, blocks_count));
  if (blocks_count <= 0) {
    return absl::OkStatus();
  }
  for (int r = 0; r < 4; ++r) {
    const int pc = destination_pcs[r];
    int off = r * kBlocksRegionSize;
    int len = std::min(kBlocksRegionSize, blocks_count - off);
    if (len <= 0)
      break;
    std::vector<uint8_t> chunk(rom_data.begin() + pc,
                               rom_data.begin() + pc + len);
    RETURN_IF_ERROR(rom->WriteVector(pc, chunk));
  }
  RETURN_IF_ERROR(
      rom->WriteWord(kBlocksLength, static_cast<uint16_t>(blocks_count)));
  return absl::OkStatus();
}

namespace {

struct BlockWriteDestination {
  int pc;
  int output_offset;
  int length;
};

struct BlockSavePlan {
  std::vector<uint8_t> bytes;
  std::vector<BlockWriteDestination> destinations;
  std::vector<std::pair<const RoomObject*, int>> load_order_updates;
};

// Native layouts may share the unused tail with torches. Only encode the two
// position/layer bytes of an existing block in its original room and slot.
absl::StatusOr<std::vector<DungeonStreamWrite>> NativeBlockMoves(
    const Rom& rom, int room_count,
    const std::function<const Room*(int)>& room_lookup) {
  std::vector<DungeonStreamWrite> writes;
  std::array<int, 4> pcs{};
  const auto& data = rom.vector();
  bool checked = false;
  int length = 0;
  for (int id = 0; id < room_count; ++id) {
    const Room* room = room_lookup(id);
    if (!room || !room->blocks_dirty())
      continue;
    if (!room->AreBlocksLoaded() || room->id() != id || room->rom() != &rom)
      return absl::FailedPreconditionError("Reload the room's block table");
    if (!checked) {
      RETURN_IF_ERROR(PreflightBlocksLoaderDestinations(data, &pcs));
      ASSIGN_OR_RETURN(length, rom.ReadWord(kBlocksLength));
      RETURN_IF_ERROR(PreflightBlocksPayloadDestinations(pcs, length));
      checked = true;
    }
    std::unordered_set<int> slots;
    const auto address = [&](int offset) {
      return pcs[offset / kBlocksRegionSize] + offset % kBlocksRegionSize;
    };
    for (int offset = 0; offset < length; offset += 4) {
      const int pc = address(offset);
      if ((data[pc] | (data[pc + 1] << 8)) == id)
        slots.insert(offset / 4);
    }
    for (const auto& obj : room->GetTileObjects()) {
      if ((obj.options() & ObjectOption::Block) == ObjectOption::Nothing)
        continue;
      if (!slots.erase(obj.block_load_order()))
        return absl::FailedPreconditionError(
            "Move an existing pushable block. This layout keeps fixed slots.");
      const int pc = address(obj.block_load_order() * 4) + 2;
      if (obj.GetLayerValue() > 1 || obj.block_behavior_layer() > 1)
        return absl::InvalidArgumentError("Invalid block layer");
      const int word = (obj.x() << 1) | (obj.y() << 7) |
                       (obj.GetLayerValue() << 13) |
                       (obj.block_behavior_layer() << 14);
      const int original = data[pc] | (data[pc + 1] << 8);
      // Preserve legacy edge slots, but never let an oversized coordinate
      // alias the next row or the layer bit.
      if (obj.x() < 64 && obj.y() < 64 && word == (original & 0x7FFE))
        continue;
      if (obj.x() > 62 || obj.y() > 62)
        return absl::OutOfRangeError("Keep the full 2x2 block inside the room");
      const int encoded = word | (original & 0x8001);
      DungeonStreamWrite write;
      write.address = pc;
      write.bytes = {static_cast<uint8_t>(encoded),
                     static_cast<uint8_t>(encoded >> 8)};
      writes.push_back(std::move(write));
    }
    if (!slots.empty())
      return absl::FailedPreconditionError(
          "This layout keeps fixed pushable block slots. Move the block "
          "instead.");
  }
  return writes;
}

absl::StatusOr<BlockSavePlan> BuildBlockSavePlan(
    const Rom* rom, int room_count,
    const std::function<const Room*(int)>& room_lookup) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();
  if (kBlocksLength + 1 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Blocks length out of range");
  }

  std::array<int, 4> destination_pcs{};
  RETURN_IF_ERROR(
      PreflightBlocksLoaderDestinations(rom_data, &destination_pcs));

  // Read the original block buffer by dereferencing the four pointer
  // slots. We need this so unmaterialized / header-only rooms can have
  // their entries preserved verbatim — only rooms whose blocks were
  // actually loaded into memory get re-encoded from `tile_objects_`.
  // This prevents the editor migration from silently dropping vanilla
  // blocks for any room the user hasn't materialized yet.
  const int original_count_word =
      (rom_data[kBlocksLength + 1] << 8) | rom_data[kBlocksLength];
  const int original_byte_len = original_count_word;
  RETURN_IF_ERROR(
      PreflightBlocksPayloadDestinations(destination_pcs, original_byte_len));
  std::vector<uint8_t> original_buffer(original_byte_len, 0);
  for (int r = 0; r < 4; ++r) {
    const int pc = destination_pcs[r];
    const int off = r * kBlocksRegionSize;
    const int len = std::min(kBlocksRegionSize, original_byte_len - off);
    if (len <= 0)
      break;
    std::copy_n(rom_data.begin() + pc, len, original_buffer.begin() + off);
  }
  const int original_slot_count = original_byte_len / 4;

  // Build:
  //   - `slot_replacements`: for each existing slot whose room_id is
  //     "owned" by an editor-loaded room, the re-encoded bytes (or
  //     absent if the block was deleted in memory).
  //   - `owned_room_ids`: the set of room_ids whose blocks were
  //     materialized (so unmaterialized / header-only rooms can be
  //     preserved verbatim from `original_buffer`).
  //   - `appended`: blocks with `load_order == kBlockLoadOrderNew`,
  //     appended to the end in creation order.
  struct EncodedBlock {
    PushableBlockBytes bytes;
    const RoomObject* source_object;
  };
  std::unordered_set<uint16_t> owned_room_ids;
  std::unordered_map<int, EncodedBlock> slot_replacements;
  std::vector<EncodedBlock> appended;
  for (int rid = 0; rid < room_count; ++rid) {
    const Room* room = room_lookup(rid);
    if (room == nullptr)
      continue;
    if (!room->AreBlocksLoaded()) {
      if (room->blocks_dirty()) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Room 0x%03X has unsaved pushable-block edits, but its block "
            "table is not loaded. Load the room's blocks before saving.",
            rid));
      }
      continue;  // Header-only — preserve its slots verbatim from ROM.
    }
    owned_room_ids.insert(static_cast<uint16_t>(rid));
    // Historical slots are only identities within their original room. Undo
    // may restore a slot now occupied by another room after table compaction.
    // Still reject two blocks in this room claiming the same historical slot.
    std::unordered_set<int> claimed_load_orders;
    for (const auto& obj : room->GetTileObjects()) {
      if ((obj.options() & ObjectOption::Block) != ObjectOption::Block)
        continue;
      RETURN_IF_ERROR(
          ValidateSpecialObjectDrawLayerSelector(obj, rid, "Pushable block"));
      PushableBlockEntry encoded_entry;
      encoded_entry.room_id = static_cast<uint16_t>(rid);
      encoded_entry.px = obj.x();
      encoded_entry.py = obj.y();
      encoded_entry.draw_layer = obj.GetLayerValue();
      encoded_entry.behavior_layer = obj.block_behavior_layer();
      const PushableBlockBytes encoded =
          EncodePushableBlockEntry(encoded_entry);
      const EncodedBlock encoded_block{encoded, &obj};
      const int load_order = obj.block_load_order();
      if (load_order >= 0 && !claimed_load_orders.insert(load_order).second) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Room 0x%03X has multiple pushable blocks claiming non-new "
            "load-order slot %d",
            rid, load_order));
      }
      if (load_order == RoomObject::kBlockLoadOrderNew) {
        appended.push_back(encoded_block);
      } else if (load_order >= 0 && load_order < original_slot_count) {
        const int original_offset = load_order * 4;
        const uint16_t original_room_id =
            static_cast<uint16_t>(original_buffer[original_offset] |
                                  (original_buffer[original_offset + 1] << 8));
        if (original_room_id != static_cast<uint16_t>(rid)) {
          // Undo/redo snapshots can restore the load order that was valid
          // before a prior save compacted the global table. Never let that
          // stale identity replace a different room's entry; preserve the
          // object by appending it as a newly reconciled entry instead.
          appended.push_back(encoded_block);
          continue;
        }
        slot_replacements.emplace(load_order, encoded_block);
      } else {
        // load_order points outside the original buffer (e.g. ROM
        // changed under us). Treat as new.
        appended.push_back(encoded_block);
      }
    }
  }

  // Walk the original buffer slot-by-slot, replacing entries owned by
  // materialized rooms and preserving the rest verbatim.
  std::vector<uint8_t> output;
  output.reserve(original_byte_len + appended.size() * 4);
  std::vector<std::pair<const RoomObject*, int>> load_order_updates;
  load_order_updates.reserve(slot_replacements.size() + appended.size());
  const auto append_encoded_block =
      [&output, &load_order_updates](const EncodedBlock& block) {
        const int output_slot = static_cast<int>(output.size() / 4);
        output.push_back(block.bytes.b1);
        output.push_back(block.bytes.b2);
        output.push_back(block.bytes.b3);
        output.push_back(block.bytes.b4);
        load_order_updates.emplace_back(block.source_object, output_slot);
      };
  for (int slot = 0; slot < original_slot_count; ++slot) {
    const uint8_t b1 = original_buffer[slot * 4 + 0];
    const uint8_t b2 = original_buffer[slot * 4 + 1];
    const uint16_t slot_room_id = static_cast<uint16_t>(b1 | (b2 << 8));
    if (owned_room_ids.contains(slot_room_id)) {
      const auto it = slot_replacements.find(slot);
      if (it == slot_replacements.end()) {
        // The block at this slot was deleted in memory. Skip it,
        // shrinking the output.
        continue;
      }
      append_encoded_block(it->second);
    } else {
      // Unmaterialized / header-only room: keep the original bytes.
      output.push_back(b1);
      output.push_back(b2);
      output.push_back(original_buffer[slot * 4 + 2]);
      output.push_back(original_buffer[slot * 4 + 3]);
    }
  }
  // Append newly-added blocks (load_order == kBlockLoadOrderNew) at the
  // tail in creation order. Anything in slot_replacements that didn't
  // match a slot was already routed to `appended` above.
  for (const auto& block : appended) {
    append_encoded_block(block);
  }

  // LoadAndBuildRoom's block scan is a do-while loop: it always reads the
  // entry at $7EF940 before adding four and comparing against this byte
  // length. A zero limit can therefore never terminate at the first boundary;
  // the 16-bit index walks beyond the 0x200-byte WRAM table until it wraps.
  // Fail before the first ROM write and keep edited rooms dirty rather than
  // emitting a runtime-unsafe empty table.
  if (output.empty()) {
    return absl::FailedPreconditionError(
        "Pushable-block table cannot be empty: ALTTP's runtime scan reads one "
        "entry before comparing the byte-length limit. Keep at least one "
        "pushable block, or patch the runtime loop before removing the last "
        "entry.");
  }

  // The runtime buffer has 128 slots; the ROM layout may have fewer.
  const int kMaxEntries = (4 * kBlocksRegionSize) / 4;
  if (static_cast<int>(output.size() / 4) > kMaxEntries) {
    return absl::FailedPreconditionError(absl::StrCat(
        "Pushable-block table overflow: ", output.size() / 4,
        " entries exceeds the runtime WRAM cap of ", kMaxEntries,
        " (a larger table requires runtime buffer and loader changes)."));
  }

  // Build the write plan from the four destinations preflighted above. Doing
  // the topology check before encoding means direct callers that do not wrap
  // this public API in a transaction cannot discover a bad later page only
  // after an earlier page has already been written.
  const int total_bytes = static_cast<int>(output.size());
  RETURN_IF_ERROR(
      PreflightBlocksPayloadDestinations(destination_pcs, total_bytes));
  BlockSavePlan plan;
  auto& write_destinations = plan.destinations;
  write_destinations.reserve(4);
  for (int r = 0; r < 4; ++r) {
    const int off = r * kBlocksRegionSize;
    const int len = std::min(kBlocksRegionSize, total_bytes - off);
    if (len <= 0)
      break;
    write_destinations.push_back({destination_pcs[r], off, len});
  }

  plan.bytes = std::move(output);
  plan.load_order_updates = std::move(load_order_updates);
  return plan;
}

}  // namespace

absl::StatusOr<BlockTableUsage> GetBlockTableUsage(const Rom& rom) {
  std::array<int, 4> pcs{};
  RETURN_IF_ERROR(PreflightBlocksLoaderDestinations(rom.vector(), &pcs));
  ASSIGN_OR_RETURN(const auto length, rom.ReadWord(kBlocksLength));
  RETURN_IF_ERROR(PreflightBlocksPayloadDestinations(pcs, length));
  int capacity = length;
  while (capacity < 4 * kBlocksRegionSize &&
         PreflightBlocksPayloadDestinations(pcs, capacity + 4).ok())
    capacity += 4;
  return BlockTableUsage{length / 4, capacity / 4};
}

absl::Status SaveAllBlocks(Rom* rom, int room_count,
                           const std::function<const Room*(int)>& room_lookup) {
  if (rom && rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
    ASSIGN_OR_RETURN(auto moves,
                     NativeBlockMoves(*rom, room_count, room_lookup));
    if (!moves.empty()) {
      const auto& base = rom->vector();
      auto candidate = base;
      Room::StagedRanges ranges;
      for (const auto& move : moves) {
        std::copy(move.bytes.begin(), move.bytes.end(),
                  candidate.begin() + move.address);
        ranges.emplace_back(move.address, move.address + 2);
      }
      RETURN_IF_ERROR(rom->CommitNativeNonOverworldImage(
          base, std::move(candidate), ranges));
    }
    for (int id = 0; id < room_count; ++id) {
      if (const auto* room = room_lookup(id); room && room->blocks_dirty())
        const_cast<Room*>(room)->ClearBlocksDirty();
    }
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(auto plan, BuildBlockSavePlan(rom, room_count, room_lookup));

  // Write each prevalidated region. We do not relocate the data — the four
  // operand slots keep pointing at their existing SNES addresses.
  for (const auto& destination : plan.destinations) {
    std::vector<uint8_t> chunk(
        plan.bytes.begin() + destination.output_offset,
        plan.bytes.begin() + destination.output_offset + destination.length);
    RETURN_IF_ERROR(rom->WriteVector(destination.pc, chunk));
  }

  RETURN_IF_ERROR(
      rom->WriteWord(kBlocksLength, static_cast<uint16_t>(plan.bytes.size())));

  // Deleting an entry compacts every following slot. Rebase each loaded
  // object's identity to its committed output slot so a later no-op save does
  // not try to replace the stale pre-compaction slot and silently drop it.
  // This metadata stays untouched until every ROM write succeeds, matching
  // the dirty-state failure contract below.
  for (const auto& [object, load_order] : plan.load_order_updates) {
    const_cast<RoomObject*>(object)->set_block_load_order(load_order);
  }
  for (int room_id = 0; room_id < room_count; ++room_id) {
    if (const Room* room = room_lookup(room_id);
        room != nullptr && room->AreBlocksLoaded() && room->blocks_dirty()) {
      const_cast<Room*>(room)->ClearBlocksDirty();
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
GetBlockSaveWriteRanges(const Rom* rom, int room_count,
                        const std::function<const Room*(int)>& room_lookup) {
  if (rom && rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
    ASSIGN_OR_RETURN(auto moves,
                     NativeBlockMoves(*rom, room_count, room_lookup));
    Room::StagedRanges ranges;
    for (const auto& move : moves)
      ranges.emplace_back(move.address, move.address + 2);
    return ranges;
  }
  ASSIGN_OR_RETURN(const auto plan,
                   BuildBlockSavePlan(rom, room_count, room_lookup));
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  ranges.reserve(plan.destinations.size() + 1);
  for (const auto& destination : plan.destinations) {
    ranges.emplace_back(destination.pc, destination.pc + destination.length);
  }
  ranges.emplace_back(kBlocksLength, kBlocksLength + 2);
  return ranges;
}

template <typename RoomLookup>
absl::Status SaveAllCollisionImpl(Rom* rom, int room_count,
                                  RoomLookup&& room_lookup) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }

  // If the custom collision region doesn't exist (vanilla ROM), treat as a noop
  // only when there are no pending custom collision edits. This avoids silently
  // dropping user-authored collision changes on ROMs that don't support the
  // expanded collision bank.
  const auto& rom_data = rom->vector();
  // The custom collision pointer table is contiguous and holds 0x000..0x13F;
  // OOSR v2 rooms have no slot in it.
  const int max_room_count = ContiguousRoomPointerCount(rom_data);
  const int ptrs_size = max_room_count * 3;
  const bool has_ptr_table =
      HasCustomCollisionPointerTable(rom_data.size(), max_room_count);
  const bool has_data_region = HasCustomCollisionDataRegion(rom_data.size());

  if (!has_ptr_table) {
    for (int room_id = 0; room_id < room_count; ++room_id) {
      const Room* room = room_lookup(room_id);
      if (room != nullptr && room->custom_collision_dirty()) {
        return absl::FailedPreconditionError(
            "Custom collision region not present in this ROM");
      }
    }
    return absl::OkStatus();
  }

  if (!has_data_region) {
    for (int room_id = 0; room_id < room_count; ++room_id) {
      const Room* room = room_lookup(room_id);
      if (room != nullptr && room->custom_collision_dirty()) {
        return absl::FailedPreconditionError(
            "Custom collision data region not present in this ROM");
      }
    }
    return absl::OkStatus();
  }

  // Save-time guardrails: custom collision writes must never clobber the
  // reserved WaterFill tail region (Oracle of Secrets).
  yaze::rom::WriteFence fence;
  RETURN_IF_ERROR(fence.Allow(
      static_cast<uint32_t>(kCustomCollisionRoomPointers),
      static_cast<uint32_t>(kCustomCollisionRoomPointers + ptrs_size),
      "CustomCollisionPointers"));
  RETURN_IF_ERROR(
      fence.Allow(static_cast<uint32_t>(kCustomCollisionDataPosition),
                  static_cast<uint32_t>(kCustomCollisionDataSoftEnd),
                  "CustomCollisionData"));
  yaze::rom::ScopedWriteFence scope(rom, &fence);

  const int room_limit = std::min(room_count, max_room_count);
  for (int room_id = room_limit; room_id < room_count; ++room_id) {
    const Room* room = room_lookup(room_id);
    if (room != nullptr && room->custom_collision_dirty()) {
      return absl::FailedPreconditionError(
          "Custom collision pointer table has no slot for this room");
    }
  }
  for (int room_id = 0; room_id < room_limit; ++room_id) {
    const Room* room = room_lookup(room_id);
    if (room == nullptr || !room->custom_collision_dirty()) {
      continue;
    }

    const int actual_room_id = room->id();
    if (actual_room_id < 0 || actual_room_id >= max_room_count) {
      return absl::FailedPreconditionError(
          "Custom collision pointer table has no slot for this room");
    }
    const int ptr_offset = kCustomCollisionRoomPointers + (actual_room_id * 3);
    if (ptr_offset + 2 >= static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("Custom collision pointer out of range");
    }

    // A floor-only map is populated; only absent overrides disable the room.
    if (!room->has_custom_collision() ||
        !room->custom_collision().HasOverrides()) {
      if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
        const auto baseline = rom->vector();
        auto candidate = baseline;
        std::fill_n(candidate.begin() + ptr_offset, 3, 0);
        const std::array<std::pair<uint32_t, uint32_t>, 1> ranges = {
            {{static_cast<uint32_t>(ptr_offset),
              static_cast<uint32_t>(ptr_offset + 3)}}};
        RETURN_IF_ERROR(rom->CommitNativeNonOverworldImage(
            baseline, std::move(candidate), ranges));
      } else {
        RETURN_IF_ERROR(rom->WriteByte(ptr_offset, 0));
        RETURN_IF_ERROR(rom->WriteByte(ptr_offset + 1, 0));
        RETURN_IF_ERROR(rom->WriteByte(ptr_offset + 2, 0));
      }
      const_cast<Room*>(room)->ClearCustomCollisionDirty();
      continue;
    }

    RETURN_IF_ERROR(
        WriteTrackCollision(rom, actual_room_id, room->custom_collision()));
    const_cast<Room*>(room)->ClearCustomCollisionDirty();
  }

  return absl::OkStatus();
}

absl::Status SaveAllCollision(Rom* rom, absl::Span<Room> rooms) {
  return SaveAllCollisionImpl(
      rom, static_cast<int>(rooms.size()),
      [&rooms](int room_id) { return &rooms[room_id]; });
}

absl::Status SaveAllCollision(Rom* rom, int room_count,
                              const std::function<Room*(int)>& room_lookup) {
  return SaveAllCollisionImpl(rom, room_count, room_lookup);
}

namespace {

// Exclusive PC end of the 32 KiB LoROM bank that contains `pc`.
int LoRomBankEndPc(int pc) {
  constexpr int kLoRomBankSize = 0x8000;
  return ((pc / kLoRomBankSize) + 1) * kLoRomBankSize;
}

// True when `data_bank` maps onto the PC range of vanilla bank $01, where the
// pot-item streams sit between the pointer table and RevealPotItem's code.
bool IsVanillaRoomItemsDataBank(uint8_t data_bank) {
  return (data_bank & 0x7F) == kRoomItemsVanillaDataBank;
}

// `data_bank` is the bank RevealPotItem loads (ResolveRoomItemsDataBank).
// Returns -1 for a null pointer word, a bank that is not ROM-backed, or a PC
// offset outside the ROM image.
int ReadRoomPotItemAddressPc(const std::vector<uint8_t>& rom_data, int room_id,
                             uint8_t data_bank) {
  if (room_id < 0 || room_id >= ContiguousRoomPointerCount(rom_data)) {
    return -1;
  }
  if (!IsRoomItemsDataBankReadable(data_bank)) {
    return -1;
  }
  const int ptr_off = kRoomItemsPointers + (room_id * 2);
  if (ptr_off < 0 || ptr_off + 1 >= static_cast<int>(rom_data.size())) {
    return -1;
  }
  const uint16_t item_ptr =
      (static_cast<uint16_t>(rom_data[ptr_off + 1]) << 8) | rom_data[ptr_off];
  if (item_ptr < 0x8000) {
    return -1;
  }
  const uint32_t item_snes =
      (static_cast<uint32_t>(data_bank) << 16) | item_ptr;
  const uint32_t item_addr = SnesToPc(item_snes);
  return item_addr < rom_data.size() ? static_cast<int>(item_addr) : -1;
}

absl::StatusOr<PhysicalStreamInfo> GetPotItemStreamInfo(
    const std::vector<uint8_t>& rom_data, int room_id) {
  const int max_room_count = ContiguousRoomPointerCount(rom_data);
  if (kRoomItemsPointers + (max_room_count * 2) >
      static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Room items pointer table out of range");
  }
  if (room_id < 0 || room_id >= max_room_count) {
    return absl::OutOfRangeError("Room ID out of range");
  }

  const uint8_t data_bank = ResolveRoomItemsDataBank(rom_data);
  std::vector<int> addresses(max_room_count, -1);
  for (int id = 0; id < max_room_count; ++id) {
    addresses[id] = ReadRoomPotItemAddressPc(rom_data, id, data_bank);
  }
  // Vanilla bank $01 shares its bank with code, so streams must end before
  // RevealPotItem. A relocated data bank is bounded by its own LoROM bank.
  int hard_end = static_cast<int>(rom_data.size());
  if (IsVanillaRoomItemsDataBank(data_bank)) {
    hard_end = std::min(hard_end, kRoomItemsDataEnd);
  } else if (addresses[room_id] >= 0) {
    hard_end = std::min(hard_end, LoRomBankEndPc(addresses[room_id]));
  }
  PhysicalStreamInfo info = AnalyzePhysicalStream(addresses, room_id, hard_end);
  if (info.address < 0 || info.address >= hard_end) {
    return absl::FailedPreconditionError(
        "Room pot item pointer is null, invalid, or outside the item region");
  }
  return info;
}

}  // namespace

// Native ROMs publish a staged image. Keep moves in place when possible and
// detach a stream only when its records are shared or it needs more space.
absl::StatusOr<std::vector<DungeonStreamWrite>> PlanNativePotItemWrites(
    const Rom& rom, int room_count,
    const std::function<const Room*(int)>& room_lookup,
    const DungeonStreamLayout* declared_layout) {
  std::vector<DungeonStreamReplacement> replacements;
  for (int id = 0; id < room_count; ++id) {
    const Room* room = room_lookup(id);
    if (!room || !room->pot_items_dirty())
      continue;
    DungeonStreamReplacement replacement{static_cast<uint32_t>(id), {}};
    for (const auto& item : room->GetPotItems()) {
      if (item.position == 0xFFFF)
        return absl::InvalidArgumentError("Pot item position is a terminator");
      replacement.encoded_stream.push_back(item.position & 0xFF);
      replacement.encoded_stream.push_back(item.position >> 8);
      replacement.encoded_stream.push_back(item.item);
    }
    replacement.encoded_stream.insert(replacement.encoded_stream.end(),
                                      {0xFF, 0xFF});
    replacements.push_back(std::move(replacement));
  }

  std::vector<DungeonStreamWrite> writes;
  if (replacements.empty())
    return writes;
  ASSIGN_OR_RETURN(const auto rooms, ResolveDungeonRoomLayout(rom.vector()));
  // Pot-item pointers never cover the OOSR v2 split rooms (0x140..0x14F).
  const uint32_t count = static_cast<uint32_t>(rooms.pot_item_room_count());
  const uint8_t bank = ResolveRoomItemsDataBank(rom.vector());
  const uint32_t bank_begin = SnesToPc((bank << 16) | 0x8000);
  const uint32_t bank_end = bank_begin + 0x8000;
  DungeonStreamLayout layout;
  if (declared_layout) {
    layout = *declared_layout;
    // Old projects declare the vanilla table and reserve the last bank word
    // as a shared empty list for every expansion slot. Prove those aliases
    // before extending the *read* inventory. Never extend the allocation.
    if (layout.pointer_count == kNumberOfRooms &&
        layout.pointer_count < count) {
      ASSIGN_OR_RETURN(auto terminator, rom.ReadWord(bank_end - 2));
      if (terminator != 0xFFFF)
        return absl::FailedPreconditionError(
            "Invalid expanded pot-list sentinel");
      for (uint32_t id = layout.pointer_count; id < count; ++id) {
        ASSIGN_OR_RETURN(auto word, rom.ReadWord(kRoomItemsPointers + 2 * id));
        if (word != 0xFFFE)
          return absl::FailedPreconditionError(
              "Expanded pot table has live entries absent from the manifest");
      }
      const bool covered = std::any_of(
          layout.data_ranges.begin(), layout.data_ranges.end(),
          [&](auto range) {
            return range.begin <= bank_end - 2 && range.end >= bank_end;
          });
      if (!covered)
        layout.data_ranges.push_back({bank_end - 2, bank_end});
      layout.pointer_count = count;
    }
    if (layout.kind != DungeonStreamKind::kPotItem ||
        layout.pointer_count != count)
      return absl::FailedPreconditionError(
          "Manifest must cover the live pot-item table");
  } else {
    layout.kind = DungeonStreamKind::kPotItem;
    layout.pointer_table_pc = kRoomItemsPointers;
    layout.pointer_count = count;
    layout.pointer_encoding = DungeonPointerEncoding::kFixedBank16;
    layout.pointer_bank = bank;
    if (IsVanillaRoomItemsDataBank(bank)) {
      layout.data_ranges.push_back(
          {kRoomItemsPointers + 2 * count, kRoomItemsDataEnd});
    } else {
      layout.data_ranges.push_back({bank_begin, bank_end});
    }
  }

  ASSIGN_OR_RETURN(const auto inventory, InventoryDungeonStreams(rom, layout));
  if (!inventory.ok()) {
    const auto& issue = inventory.issues.front();
    return absl::FailedPreconditionError(
        absl::StrFormat("Pot-item list for room 0x%03X is invalid: %s",
                        issue.room_id, issue.message));
  }
  std::vector<DungeonStreamReplacement> relocate;
  for (auto& replacement : replacements) {
    if (replacement.room_id >= inventory.streams.size())
      return absl::OutOfRangeError(
          "Dirty pot-item room is outside the runtime table");
    const auto& record = inventory.streams[replacement.room_id];
    const auto& bytes = replacement.encoded_stream;
    if (record.encoded_stream == bytes)
      continue;
    if (declared_layout &&
        replacement.room_id >= declared_layout->pointer_count)
      return absl::FailedPreconditionError(
          "Pot item room is outside the manifest table");
    const bool shared =
        std::any_of(inventory.streams.begin(), inventory.streams.end(),
                    [&](const auto& other) {
                      return other.room_id != record.room_id &&
                             record.data_pc < other.logical_end_pc &&
                             other.data_pc < record.logical_end_pc;
                    });
    if (shared || bytes.size() > record.size()) {
      relocate.push_back(std::move(replacement));
      continue;
    }
    // A unique list can stay at its existing pointer. Only changed bytes
    // enter the ROM write fence and project manifest conflict check.
    for (size_t at = 0; at < bytes.size();) {
      if (bytes[at] == record.encoded_stream[at]) {
        ++at;
        continue;
      }
      const size_t start = at++;
      while (at < bytes.size() && bytes[at] != record.encoded_stream[at])
        ++at;
      writes.push_back({record.room_id,
                        record.data_pc + static_cast<uint32_t>(start),
                        {bytes.begin() + start, bytes.begin() + at}});
    }
  }
  if (!relocate.empty()) {
    ASSIGN_OR_RETURN(auto plan, PlanDungeonStreamWrites(inventory, relocate));
    for (auto& write : plan.payload_writes)
      writes.push_back(std::move(write));
    for (auto& write : plan.pointer_writes)
      writes.push_back(std::move(write));
  }
  return writes;
}

template <typename RoomLookup>
absl::Status SaveAllPotItemsImpl(
    Rom* rom, int room_count, RoomLookup&& room_lookup,
    const DungeonStreamLayout* repack_layout = nullptr) {
  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();
  const int max_room_count = ContiguousRoomPointerCount(rom_data);
  if (kRoomItemsPointers + (max_room_count * 2) >
      static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError("Room items pointer table out of range");
  }

  const int room_limit = std::min(room_count, max_room_count);
  if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
    ASSIGN_OR_RETURN(
        const auto writes,
        PlanNativePotItemWrites(*rom, room_count, room_lookup, repack_layout));
    if (!writes.empty()) {
      auto candidate = rom_data;
      Room::StagedRanges ranges;
      for (const auto& write : writes) {
        std::copy(write.bytes.begin(), write.bytes.end(),
                  candidate.begin() + write.address);
        ranges.emplace_back(
            write.address,
            write.address + static_cast<uint32_t>(write.bytes.size()));
      }
      RETURN_IF_ERROR(rom->CommitNativeNonOverworldImage(
          rom_data, std::move(candidate), ranges));
    }
    for (int id = 0; id < room_limit; ++id) {
      if (const Room* room = room_lookup(id); room && room->pot_items_dirty())
        const_cast<Room*>(room)->ClearPotItemsDirty();
    }
    return absl::OkStatus();
  }
  if (repack_layout != nullptr) {
    std::vector<DungeonStreamReplacement> replacements;
    for (int room_id = 0; room_id < room_limit; ++room_id) {
      const Room* room = room_lookup(room_id);
      if (room == nullptr || !room->pot_items_dirty()) {
        continue;
      }

      DungeonStreamReplacement replacement;
      replacement.room_id = static_cast<uint32_t>(room_id);
      replacement.encoded_stream.reserve(room->GetPotItems().size() * 3 + 2);
      for (const PotItem& item : room->GetPotItems()) {
        replacement.encoded_stream.push_back(item.position & 0xFF);
        replacement.encoded_stream.push_back((item.position >> 8) & 0xFF);
        replacement.encoded_stream.push_back(item.item);
      }
      replacement.encoded_stream.push_back(0xFF);
      replacement.encoded_stream.push_back(0xFF);
      replacements.push_back(std::move(replacement));
    }
    if (replacements.empty()) {
      return absl::OkStatus();
    }

    ASSIGN_OR_RETURN(const DungeonStreamInventory inventory,
                     InventoryDungeonStreams(*rom, *repack_layout));
    ASSIGN_OR_RETURN(const DungeonStreamWritePlan plan,
                     PlanDungeonStreamRepack(inventory, replacements));
    RETURN_IF_ERROR(ApplyDungeonStreamWritePlan(rom, plan));
    for (const DungeonStreamReplacement& replacement : replacements) {
      if (const Room* room = room_lookup(replacement.room_id);
          room != nullptr) {
        const_cast<Room*>(room)->ClearPotItemsDirty();
      }
    }
    return absl::OkStatus();
  }

  struct PendingPotItemWrite {
    int room_id = -1;
    int address = -1;
    std::vector<uint8_t> bytes;
  };

  // Build and validate every dirty write before touching the ROM. A later
  // shared/overfull stream must not leave earlier rooms partially written.
  std::vector<PendingPotItemWrite> pending_writes;
  for (int room_id = 0; room_id < room_limit; ++room_id) {
    const Room* room = room_lookup(room_id);
    if (room == nullptr || !room->pot_items_dirty()) {
      continue;
    }

    ASSIGN_OR_RETURN(const PhysicalStreamInfo stream_info,
                     GetPotItemStreamInfo(rom_data, room_id));
    if (stream_info.shared) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room %d pot item stream at PC 0x%06X is shared; repacking is "
          "required",
          room_id, stream_info.address));
    }
    if (stream_info.capacity() <= 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room %d pot item stream has no safe physical boundary", room_id));
    }

    PendingPotItemWrite pending;
    pending.room_id = room_id;
    pending.address = stream_info.address;
    for (const auto& pi : room->GetPotItems()) {
      pending.bytes.push_back(pi.position & 0xFF);
      pending.bytes.push_back((pi.position >> 8) & 0xFF);
      pending.bytes.push_back(pi.item);
    }
    pending.bytes.push_back(0xFF);
    pending.bytes.push_back(0xFF);
    if (static_cast<int>(pending.bytes.size()) > stream_info.capacity()) {
      return absl::ResourceExhaustedError(absl::StrFormat(
          "Not enough ROM space: %d bytes short. Room %d pot item data too "
          "large: needs %d, available %d",
          static_cast<int>(pending.bytes.size()) - stream_info.capacity(),
          room_id, static_cast<int>(pending.bytes.size()),
          stream_info.capacity()));
    }
    pending_writes.push_back(std::move(pending));
  }

  for (const auto& pending : pending_writes) {
    const bool data_changed =
        !std::equal(pending.bytes.begin(), pending.bytes.end(),
                    rom_data.begin() + pending.address);
    if (data_changed) {
      RETURN_IF_ERROR(rom->WriteVector(pending.address, pending.bytes));
    }
  }

  for (const auto& pending : pending_writes) {
    if (const Room* room = room_lookup(pending.room_id); room != nullptr) {
      const_cast<Room*>(room)->ClearPotItemsDirty();
    }
  }
  return absl::OkStatus();
}

absl::Status SaveAllPotItems(Rom* rom, absl::Span<const Room> rooms) {
  return SaveAllPotItemsImpl(rom, static_cast<int>(rooms.size()),
                             [&rooms](int room_id) { return &rooms[room_id]; });
}

absl::Status SaveAllPotItems(Rom* rom, absl::Span<const Room> rooms,
                             const DungeonStreamLayout* repack_layout) {
  return SaveAllPotItemsImpl(
      rom, static_cast<int>(rooms.size()),
      [&rooms](int room_id) { return &rooms[room_id]; }, repack_layout);
}

absl::Status SaveAllPotItems(
    Rom* rom, int room_count,
    const std::function<const Room*(int)>& room_lookup) {
  return SaveAllPotItemsImpl(rom, room_count, room_lookup);
}

absl::Status SaveAllPotItems(Rom* rom, int room_count,
                             const std::function<const Room*(int)>& room_lookup,
                             const DungeonStreamLayout* repack_layout) {
  return SaveAllPotItemsImpl(rom, room_count, room_lookup, repack_layout);
}

void Room::LoadBlocks() {
  const auto& rom_data = rom()->vector();

  // Read blocks length
  int blocks_count =
      (rom_data[kBlocksLength + 1] << 8) | rom_data[kBlocksLength];

  LOG_DEBUG("Room", "LoadBlocks: room_id=%d, blocks_count=%d", room_id_,
            blocks_count);

  // Load block data from the four data regions.
  //
  // `kBlocksPointer1..4` are 3-byte SNES long-address operand slots
  // embedded in bank_02's LDA.l instructions (`$02:DAF9..$02:DB2E`),
  // not inline data offsets. Each operand encodes
  // `data_base + region_offset` where data_base is the SNES address
  // of `SpecialUnderworldObjects_pushable_block` ($04:F1DE in vanilla)
  // and region_offset is `r * 0x80`. The previous code read directly
  // from the operand slots, so it was decoding the LDA.l opcode
  // operand bytes as block data — silently corrupting every block on
  // load. `SaveAllBlocks` has always dereferenced these correctly;
  // load now matches.
  const int kRegionSize = 0x80;
  const int kPointerSlots[4] = {kBlocksPointer1, kBlocksPointer2,
                                kBlocksPointer3, kBlocksPointer4};
  std::vector<uint8_t> blocks_data(blocks_count, 0);
  for (int r = 0; r < 4; ++r) {
    const int slot = kPointerSlots[r];
    if (slot + 2 >= static_cast<int>(rom_data.size())) {
      LOG_WARN("Room", "LoadBlocks: pointer slot %d out of range", r);
      return;
    }
    const absl::Status operand_status =
        ValidateBlocksLoaderPointerOperand(rom_data, slot);
    if (!operand_status.ok()) {
      LOG_WARN("Room", "LoadBlocks: %s",
               std::string(operand_status.message()).c_str());
      return;
    }
    const int snes =
        (rom_data[slot + 2] << 16) | (rom_data[slot + 1] << 8) | rom_data[slot];
    const int pc = SnesToPc(snes);
    const int off = r * kRegionSize;
    const int len = std::min(kRegionSize, blocks_count - off);
    if (len <= 0)
      break;
    if (pc < 0 || pc + len > static_cast<int>(rom_data.size())) {
      LOG_WARN("Room", "LoadBlocks: region %d data out of range", r);
      return;
    }
    std::copy_n(rom_data.begin() + pc, len, blocks_data.begin() + off);
  }

  // Avoid duplication if LoadBlocks is called multiple times. Do this only
  // after the ROM pointer operands and data regions are known-good so a guard
  // failure cannot make existing in-memory block objects vanish.
  tile_objects_.erase(
      std::remove_if(tile_objects_.begin(), tile_objects_.end(),
                     [](const RoomObject& obj) {
                       return (obj.options() & ObjectOption::Block) !=
                              ObjectOption::Nothing;
                     }),
      tile_objects_.end());

  // Parse blocks for this room (4 bytes per block entry).
  //
  // Vanilla scan (bank_01.asm:1162) walks the flat 396-byte table linearly
  // matching on room_id; there is no per-room 0xFFFF terminator. The
  // previous "break on b3==0xFF && b4==0xFF after room_id match" guard was
  // a phantom — it never fired in vanilla and would have prematurely
  // truncated a room's block list if a future tombstone happened to share
  // its room_id. Removed alongside the decoder fix.
  for (int i = 0; i + 3 < blocks_count; i += 4) {
    PushableBlockBytes bytes{blocks_data[i], blocks_data[i + 1],
                             blocks_data[i + 2], blocks_data[i + 3]};
    const PushableBlockEntry entry = DecodePushableBlockEntry(bytes);
    if (entry.room_id != room_id_)
      continue;

    RoomObject block_obj(0x0E00, entry.px, entry.py, 0, entry.draw_layer);
    block_obj.SetRom(rom_);
    block_obj.set_options(ObjectOption::Block);
    block_obj.set_block_behavior_layer(entry.behavior_layer);
    // Capture the entry's slot index in the global buffer so
    // SaveAllBlocks can emit entries in vanilla authoring order
    // (interleaved across rooms; sorting by room_id would reshuffle
    // bytes and break byte equality on no-op saves).
    block_obj.set_block_load_order(i / 4);
    tile_objects_.push_back(block_obj);

    LOG_DEBUG("Room", "Loaded block at (%d,%d) draw_layer=%d behavior_layer=%d",
              entry.px, entry.py, entry.draw_layer, entry.behavior_layer);
  }
  blocks_loaded_ = true;
}

void Room::LoadPotItems() {
  if (!rom_ || !rom_->is_loaded())
    return;
  auto rom_data = rom()->vector();
  pot_items_.clear();
  pot_items_loaded_ = false;

  // Load pot items
  // Format per ASM analysis (bank_01.asm, RevealPotItem $01:E6B2):
  //   - Pointer table at kRoomItemsPointers (PC 0xDB69, SNES $01:DB69)
  //   - Each room has a 16-bit pointer to item data
  //   - The data bank is the `LDA.w #$00xx` operand at $01:E6C7: vanilla
  //     $01, or the bank a hack relocated the streams to
  //   - Item data format: 3 bytes per item
  //     - 2 bytes: position word (Y_hi, X_lo encoding)
  //     - 1 byte: item type
  //   - Terminated by 0xFFFF position word

  // OOSR v2 split rooms (0x140..0x14F) have no pot-item pointers: the game
  // hook resolves them to an empty list, so never index past the table.
  if (room_id_ < 0 || room_id_ >= ContiguousRoomPointerCount(rom_data)) {
    pot_items_loaded_ = true;
    return;
  }

  int table_addr = kRoomItemsPointers;  // PC 0xDB69

  // Read pointer for this room
  int ptr_addr = table_addr + (room_id_ * 2);
  if (ptr_addr + 1 >= static_cast<int>(rom_data.size()))
    return;

  uint16_t item_ptr = (rom_data[ptr_addr + 1] << 8) | rom_data[ptr_addr];

  // A WRAM bank has no ROM bytes to read; the room loads with no pot items,
  // the same result as a pointer outside the ROM image.
  const uint8_t data_bank = ResolveRoomItemsDataBank(rom_data);
  if (!IsRoomItemsDataBankReadable(data_bank)) {
    pot_items_loaded_ = true;
    return;
  }

  // Convert to a PC address in the resolved data bank. The CPU address after
  // $xx:FFFF is $xx+1:0000, which LoROM does not map to ROM, so a stream
  // cannot continue there: parsing stops at the end of this LoROM bank (or
  // the ROM image, whichever comes first).
  const uint32_t item_pc =
      SnesToPc((static_cast<uint32_t>(data_bank) << 16) | item_ptr);
  if (item_pc >= rom_data.size()) {
    pot_items_loaded_ = true;
    return;
  }
  int item_addr = static_cast<int>(item_pc);
  const int stream_limit =
      std::min(static_cast<int>(rom_data.size()), LoRomBankEndPc(item_addr));

  // Read 3-byte entries until 0xFFFF terminator
  while (item_addr + 2 < stream_limit) {
    // Read position word (little endian)
    uint16_t position = (rom_data[item_addr + 1] << 8) | rom_data[item_addr];

    // Check for terminator
    if (position == 0xFFFF)
      break;

    // Read item type (3rd byte)
    uint8_t item_type = rom_data[item_addr + 2];

    PotItem pot_item;
    pot_item.position = position;
    pot_item.item = item_type;
    pot_items_.push_back(pot_item);

    item_addr += 3;  // Move to next entry
  }

  pot_items_loaded_ = true;
}

void Room::LoadPits() {
  // The per-room pit DESTINATION (where Link goes when falling through
  // a non-damaging pit) is unrelated to the global RoomsWithPitDamage
  // table. It lives in the room header and was loaded into
  // `pits_` (target room + target_layer) by `LoadRoomFromRom`. The
  // round-trip for that state goes through the room header save path,
  // not `SaveAllPits`.
  LOG_DEBUG("Room", "Per-room pit destination: target=%d, target_layer=%d",
            pits_.target, pits_.target_layer);
}

// ============================================================================
// Object Limit Counting (ZScream Feature Parity)
// ============================================================================

std::map<DungeonLimit, int> Room::GetLimitedObjectCounts() const {
  auto counts = CreateLimitCounter();

  // Count sprites
  counts[DungeonLimit::kSprites] = static_cast<int>(sprites_.size());

  // Count overlords (sprites with ID > 0x40 are overlords in ALTTP)
  for (const auto& sprite : sprites_) {
    if (sprite.IsOverlord()) {
      counts[DungeonLimit::Overlords]++;
    }
  }

  // Count chests
  counts[DungeonLimit::kChests] = static_cast<int>(chests_in_room_.size());

  // Count doors (total and special)
  counts[DungeonLimit::kDoors] = static_cast<int>(doors_.size());
  for (const auto& door : doors_) {
    // Special doors: shutters and key-locked doors.
    const bool is_special = [&]() -> bool {
      switch (door.type) {
        case DoorType::SmallKeyDoor:
        case DoorType::BigKeyDoor:
        case DoorType::UnopenableBigKeyDoor:
        case DoorType::DoubleSidedShutter:
        case DoorType::UnusedDoubleSidedShutter:
        case DoorType::DoubleSidedShutterLower:
        case DoorType::BottomSidedShutter:
        case DoorType::TopSidedShutter:
        case DoorType::BottomShutterLower:
        case DoorType::TopShutterLower:
        case DoorType::UnusableBottomShutter:
        case DoorType::NormalDoorOneSidedShutter:
        case DoorType::CurtainDoor:
        case DoorType::EyeWatchDoor:
          return true;
        default:
          return false;
      }
    }();
    if (is_special) {
      counts[DungeonLimit::SpecialDoors]++;
    }
  }

  // Count stairs
  counts[DungeonLimit::StairsTransition] =
      static_cast<int>(z3_staircases_.size());

  // Count objects with specific options
  for (const auto& obj : tile_objects_) {
    auto options = obj.options();

    // Count blocks
    if ((options & ObjectOption::Block) != ObjectOption::Nothing) {
      counts[DungeonLimit::Blocks]++;
    }

    // Count torches
    if ((options & ObjectOption::Torch) != ObjectOption::Nothing) {
      counts[DungeonLimit::Torches]++;
    }

    // Count star tiles (object IDs 0x11E and 0x11F)
    if (obj.id_ == 0x11E || obj.id_ == 0x11F) {
      counts[DungeonLimit::StarTiles]++;
    }

    // Count somaria paths (object IDs in 0xF83-0xF8F range)
    if (obj.id_ >= 0xF83 && obj.id_ <= 0xF8F) {
      counts[DungeonLimit::SomariaLine]++;
    }

    // Count staircase objects based on direction
    if ((options & ObjectOption::Stairs) != ObjectOption::Nothing) {
      // North-facing stairs: IDs 0x130-0x135
      if ((obj.id_ >= 0x130 && obj.id_ <= 0x135) || obj.id_ == 0x139 ||
          obj.id_ == 0x13A || obj.id_ == 0x13B) {
        counts[DungeonLimit::StairsNorth]++;
      }
      // South-facing stairs: IDs 0x13B-0x13D
      else if (obj.id_ >= 0x13C && obj.id_ <= 0x13F) {
        counts[DungeonLimit::StairsSouth]++;
      }
    }

    // Count general manipulable objects
    if ((options & ObjectOption::Block) != ObjectOption::Nothing ||
        (options & ObjectOption::Chest) != ObjectOption::Nothing ||
        (options & ObjectOption::Torch) != ObjectOption::Nothing) {
      counts[DungeonLimit::GeneralManipulable]++;
    }
  }

  return counts;
}

bool Room::HasExceededLimits() const {
  auto counts = GetLimitedObjectCounts();
  return yaze::zelda3::HasExceededLimits(counts);
}

std::vector<DungeonLimitInfo> Room::GetExceededLimitDetails() const {
  auto counts = GetLimitedObjectCounts();
  return GetExceededLimits(counts);
}

}  // namespace zelda3
}  // namespace yaze
