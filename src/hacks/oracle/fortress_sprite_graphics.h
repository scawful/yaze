#ifndef YAZE_HACKS_ORACLE_FORTRESS_SPRITE_GRAPHICS_H_
#define YAZE_HACKS_ORACLE_FORTRESS_SPRITE_GRAPHICS_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::zelda3::fortress {

// These compressed graphics are loaded directly, outside the ordinary
// SpriteBlockset sheet table. Check the exact ranges before decoding a PNG.
struct Payload {
  uint32_t address;
  size_t size;
  std::string_view sha256;
};

inline constexpr Payload kPair = {
    0x698400, 0x3F0,
    "6814c1d20aa821efb54a6796146ec13b53b0765cab63e94c5833fc80692feb20"};
inline constexpr Payload kGhost = {
    0x70A966, 0x554,
    "4ae33b1d40d783b4e29271746d842ca449395e8a3c48d9eea67a063f5c0491a0"};
inline constexpr Payload kKnightDonor = {
    0x709A0E, 0x50B,
    "846c843910c9629be015763a87f046be73e8b5e1e280a937e5c6847048babbd4"};

// Other occupied slots in the same three rooms can have an Abyss
// replacement too. Reading the base table here would show the wrong switch.
struct Resident {
  uint8_t sheet;
  const char* name;
  Payload payload;
};

inline constexpr Resident kResidents[] = {
    {0x91,
     "AbyssGbcSpr_Sheet_91",
     {0x699409, 0x51A,
      "5763bd064c656824bd0d9872947e3d0733f3f64335e1165ea91b60324916ac56"}},
    {0x9B,
     "AbyssGbcEnm_Sheet_9B",
     {0x709F19, 0x568,
      "297626064cfc00c051075a854c52f039160e2d80889169edf28c19431f824e44"}},
    {0x9F,
     "AbyssGbcSpr_Sheet_9F",
     {0x69AA9B, 0x4DC,
      "9e452326cabdfc8c7c5a796fcebfbd12f47185fa51eef2c8e039f6216745d660"}},
    {0xC5,
     "AbyssGbcSpr_Sheet_C5",
     {0x72FA0E, 0x4A5,
      "a45e581560d5b6b37fbae0c08963f85dc59329aab5a9de9ce11983bfcfd8ece9"}},
};

// Match the same qualified 65816 reads as the Oracle build checker in
// Scripts/Build/dungeon_enemy_art.py. Permit a moved routine by comparing
// its local operands relative to the routine, never by skipping the bytes.
inline bool MatchesBlock(const Rom& rom, Payload block,
                         std::initializer_list<size_t> relocations = {}) {
  const auto bank = block.address >> 16;
  const auto pc = SnesToPc(block.address);
  if (bank > 0xFF || bank == 0x7E || bank == 0x7F ||
      !(block.address & 0x8000) ||
      (block.address & 0xFFFF) + block.size > 0x10000 ||
      pc + block.size > rom.size())
    return false;
  std::string_view data(reinterpret_cast<const char*>(rom.data() + pc),
                        block.size);
  if (relocations.size() == 0)
    return core::ComputeSourceArtifactSha256(data) == block.sha256;
  std::string normalized(data);
  for (const auto pos : relocations) {
    if (pos + 1 >= data.size())
      return false;
    const auto operand = static_cast<uint8_t>(data[pos]) |
                         (static_cast<uint8_t>(data[pos + 1]) << 8);
    const uint16_t relative = static_cast<uint16_t>(operand - block.address);
    normalized[pos] = static_cast<char>(relative & 0xFF);
    normalized[pos + 1] = static_cast<char>(relative >> 8);
  }
  return core::ComputeSourceArtifactSha256(normalized) == block.sha256;
}

// Restoring the two forest sword tiles shortens the compressed $8E
// by 13 bytes. Authenticate the full loader and its pointers as one unit,
// then resolve the catalog's logical sheets against that exact layout.
struct AbyssLayout {
  Payload ghost;
  Payload knight;
  uint32_t sheet_9b;
  Payload Resolve(Payload catalog) const {
    if (catalog.address == kGhost.address)
      return ghost;
    if (catalog.address == kKnightDonor.address)
      return knight;
    if (catalog.address == 0x709F19)
      catalog.address = sheet_9b;
    return catalog;
  }
};

inline std::optional<AbyssLayout> ReadAbyssLayout(const Rom& rom) {
  if (MatchesBlock(
          rom,
          {0x708000, 0x9E,
           "c603b1fb820e9d4bca8940d23c8f6ddf5379abe6a3dc6cee8b8c1a6e8c725f98"}))
    return AbyssLayout{
        {0x70A959, kGhost.size, kGhost.sha256},
        {0x709A0E, 1278,
         "599cc5d742817d180800dacae101458b1dbc363784468dba737ba241e36ce989"},
        0x709F0C};
  if (MatchesBlock(
          rom,
          {0x708000, 0x9E,
           "1bae2aed2f23d571c51b6d86e96822143db9b3e08a0e4d171ec6ffde17400c61"}))
    return AbyssLayout{kGhost, kKnightDonor, 0x709F19};
  return std::nullopt;
}

inline std::optional<Payload> VerifiedPayload(const Rom& rom,
                                              uint32_t catalog_address) {
  const auto layout = ReadAbyssLayout(rom);
  if (!layout)
    return std::nullopt;
  for (const auto& item : {kPair, kGhost, kKnightDonor}) {
    if (item.address == catalog_address) {
      const auto payload = layout->Resolve(item);
      if (MatchesBlock(rom, payload))
        return payload;
      return std::nullopt;
    }
  }
  for (const auto& [sheet, name, item] : kResidents) {
    if (item.address == catalog_address) {
      const auto payload = layout->Resolve(item);
      if (MatchesBlock(rom, payload))
        return payload;
      return std::nullopt;
    }
  }
  return std::nullopt;
}

// The ordered roster matters. Filters in the editor can omit special
// entries, so check the raw stream as well as the callers' placements.
template <size_t N>
inline bool RosterMatches(const Rom& rom, int room,
                          std::span<const uint8_t> placements,
                          const uint8_t (&expected)[N],
                          bool castle_key_drop = false) {
  // Castle $72 has a small-key marker following the spear soldier.
  // The marker is in the raw stream but does not consume an actor index.
  if (placements.size() + (castle_key_drop ? 1 : 0) != N)
    return false;
  const auto table = rom.ReadWord(kRoomsSpritePointer);
  if (!table.ok() || *table < 0x8000)
    return false;
  const auto slot = ResolveRoomSpritePointerSlot(
      rom.vector(), SnesToPc(0x090000 | *table), room);
  if (!slot.ok())
    return false;
  const auto ptr = rom.ReadWord(slot->slot_pc);
  if (!ptr.ok() || *ptr < 0x8000 || *ptr + 3 * N + 1 >= 0x10000)
    return false;
  const size_t start = SnesToPc((slot->bank << 16) | *ptr) + 1;
  if (start + 3 * N >= rom.size())
    return false;
  const auto* bytes = rom.data() + start;
  size_t actor = 0;
  for (const uint8_t id : expected) {
    if (castle_key_drop && id == 0xE4) {
      if (bytes[0] != 0xFE || bytes[1] != 0 || bytes[2] != id)
        return false;
    } else if (actor >= placements.size() || placements[actor++] != id ||
               (bytes[0] | bytes[1]) >= 32 || bytes[2] != id) {
      return false;
    }
    bytes += 3;
  }
  return actor == placements.size() && bytes[0] == 0xFF;
}

inline std::optional<uint8_t> PairSlot(const Rom& rom, int room, uint8_t group,
                                       const std::array<uint8_t, 4>& sheets,
                                       std::span<const uint8_t> placements) {
  using Row = std::array<uint8_t, 4>;
  if (room == 0x06D && group == 0x63 && sheets == Row{0x92, 0x9F, 0x9B, 0xA4} &&
      RosterMatches(rom, room, placements,
                    {0x1D, 0x1D, 0xCD, 0xCD, 0x2C, 0x2C, 0x61, 0x61, 0xA6}))
    return 3;
  if (room == 0x07C && group == 0x53 && sheets == Row{0x92, 0x91, 0xA1, 0xC5} &&
      RosterMatches(rom, room, placements,
                    {0x1E, 0x1D, 0x1D, 0xCD, 0xCD, 0x2C, 0x2C}))
    return 2;
  if (room == 0x08C && group == 0x5A && sheets == Row{0x92, 0x82, 0xA7, 0xC5} &&
      RosterMatches(rom, room, placements,
                    {0x1E, 0x1D, 0x1D, 0xCD, 0xCD, 0xCD, 0x2C, 0x2C, 0x2C}))
    return 2;
  return std::nullopt;
}

// The candidate must also have matching full and scroll loaders, both
// compressed payloads, and the corresponding actor drawings.
std::optional<uint8_t> VerifiedPairSlot(const Rom& rom, int room, uint8_t group,
                                        const std::array<uint8_t, 4>& sheets,
                                        std::span<const uint8_t> placements);

}  // namespace yaze::zelda3::fortress
#endif  // YAZE_HACKS_ORACLE_FORTRESS_SPRITE_GRAPHICS_H_
