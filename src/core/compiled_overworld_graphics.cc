#include "core/compiled_overworld_graphics.h"

#include <algorithm>
#include <array>
#include <utility>

#include "absl/strings/str_format.h"
#include "rom/snes.h"
#include "util/macro.h"

namespace yaze::core {
namespace {

using Bytes = std::span<const uint8_t>;
constexpr int kFirst = 0x80;
constexpr int kPageCount = 64;
constexpr int kBgBaseWord = 0x2000;
constexpr int kAnimationWord = 0x3C00;
constexpr int kCharacterCount = 512;
constexpr int kAnimationStart = (kAnimationWord - kBgBaseWord) / 16;
constexpr int kAnimationCount = 32;
constexpr int kStaticCount = kCharacterCount - kAnimationCount;

// Oracle special_overworld_resident_abi.py v1. Each directory, profile,
// character run and lookup leaf is bank-local. Reject wrapping pointers.
absl::StatusOr<Bytes> Slice(Bytes rom, uint32_t address, size_t length) {
  const auto bank = address >> 16;
  const auto offset = address & 0xFFFF;
  const size_t pc = SnesToPc(address);
  if (bank > 0xFF || bank == 0x7E || bank == 0x7F || offset < 0x8000 ||
      length > 0x10000 - offset || pc > rom.size() ||
      length > rom.size() - pc) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Invalid resident graphics span at $%06X (%d bytes)", address, length));
  }
  return rom.subspan(pc, length);
}

uint16_t Word(Bytes data) {
  return data[0] | data[1] << 8;
}
uint32_t Long(Bytes data) {
  return Word(data) | data[2] << 16;
}
bool Empty(Bytes data) {
  return std::all_of(data.begin(), data.end(),
                     [](uint8_t b) { return b == 0; });
}

absl::Status ReadCharacters(Bytes rom, Bytes transfers, uint32_t directory,
                            Bytes animation, zelda3::AreaGraphicsPreview& tiles,
                            CompiledOverworldGraphics& result) {
  const auto bank = directory & 0xFF0000;
  ASSIGN_OR_RETURN(const auto header, Slice(rom, bank | Word(transfers), 22));
  const int runs = Word(header);
  // Oracle splits transfers to share identical character data across areas.
  // Each run must fill at least one distinct, non-animated character slot.
  if (header[5] != 3 || runs > kStaticCount ||
      Word(header.subspan(13)) != runs) {
    return absl::FailedPreconditionError(
        "Unsupported resident transfer profile");
  }
  if (runs) {
    ASSIGN_OR_RETURN(const auto records,
                     Slice(rom, bank | Word(header.subspan(2)), runs * 7));
    for (int i = 0; i < runs; ++i) {
      const auto row = records.subspan(i * 7, 7);
      ASSIGN_OR_RETURN(const auto data,
                       Slice(rom, Long(row), Word(row.subspan(5))));
      ASSIGN_OR_RETURN(auto decoded,
                       zelda3::DecodeGraphicsPreviewTransfer(
                           data, Word(row.subspan(3)), kBgBaseWord));
      if (decoded.empty()) {
        return absl::FailedPreconditionError("Empty resident character run");
      }
      for (const auto& [id, pixels] : decoded) {
        if (id >= kCharacterCount ||
            (id >= kAnimationStart && id < kAnimationStart + kAnimationCount) ||
            !tiles.emplace(id, pixels).second) {
          return absl::FailedPreconditionError(
              "Invalid static resident character slot");
        }
      }
    }
  }
  result.static_characters = static_cast<int>(tiles.size());
  // Static review uses the first frame. There is no claim about animation
  // timing or which frame is visible on a particular in-game tick.
  const int bytes = Word(animation.subspan(9));
  if (bytes) {
    if (bytes > kAnimationCount * 32) {
      return absl::FailedPreconditionError("Invalid resident animation extent");
    }
    ASSIGN_OR_RETURN(const auto frame, Slice(rom, Long(animation), bytes));
    ASSIGN_OR_RETURN(auto decoded, zelda3::DecodeGraphicsPreviewTransfer(
                                       frame, kAnimationWord, kBgBaseWord));
    result.animation_characters = static_cast<int>(decoded.size());
    tiles.merge(decoded);
  }
  return absl::OkStatus();
}

// A nonzero 32-Tile16 block index selects a 32-byte leaf. Each nonzero
// leaf entry names one four-word row. Zero is reserved at both levels.
absl::Status ReadRows(Bytes rom, Bytes record,
                      const zelda3::AreaGraphicsPreview& tiles,
                      zelda3::AreaGraphicsDisplayOverride& display) {
  const auto index = Long(record);
  const auto rows = Long(record.subspan(3));
  const int count = record[7];
  ASSIGN_OR_RETURN(const auto directory, Slice(rom, index, 128));
  const int blocks = *std::max_element(directory.begin(), directory.end());
  if (!count || !blocks || blocks > 128) {
    return absl::FailedPreconditionError("Invalid resident Tile16 directory");
  }
  ASSIGN_OR_RETURN(const auto leaves, Slice(rom, index, 128 + blocks * 32));
  ASSIGN_OR_RETURN(const auto words, Slice(rom, rows, 8 * (count + 1)));
  for (int block = 0; block < 128; ++block) {
    if (!directory[block])
      continue;
    const auto leaf = leaves.subspan(128 + (directory[block] - 1) * 32, 32);
    for (int offset = 0; offset < 32; ++offset) {
      const int row = leaf[offset];
      if (!row)
        continue;
      if (row > count) {
        return absl::FailedPreconditionError("Invalid resident Tile16 row");
      }
      std::array<uint16_t, 4> value;
      for (int i = 0; i < 4; ++i) {
        value[i] = Word(words.subspan(8 * row + 2 * i));
        if (!tiles.contains(value[i] & 0x3FF)) {
          return absl::FailedPreconditionError(
              "Resident Tile16 references an unloaded character");
        }
      }
      const auto [it, inserted] =
          display.display_words.emplace(block * 32 + offset, value);
      if (!inserted && it->second != value) {
        return absl::FailedPreconditionError(
            "Resident terrain and background require different Tile16 "
            "drawings");
      }
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<CompiledOverworldGraphics> DecodeCompiledOverworldGraphics(
    Bytes rom, const ResidentGraphicsTables& tables, int page) {
  CompiledOverworldGraphics result;
  if (!tables.pages || page < kFirst || page >= kFirst + kPageCount)
    return result;
  ASSIGN_OR_RETURN(const auto pages, Slice(rom, tables.pages, kPageCount * 8));
  const auto requested = pages.subspan((page - kFirst) * 8, 8);
  if (Empty(requested))
    return result;
  ASSIGN_OR_RETURN(const auto palettes,
                   Slice(rom, tables.palettes, kPageCount * 3));
  ASSIGN_OR_RETURN(const auto animations,
                   Slice(rom, tables.animations, kPageCount * 11));
  ASSIGN_OR_RETURN(const auto transfers,
                   Slice(rom, tables.transfers, (kFirst + kPageCount) * 2));
  Bytes overlays;
  if (tables.overlays) {
    ASSIGN_OR_RETURN(overlays, Slice(rom, tables.overlays, kPageCount * 16));
  }
  // Physical pages share an area index and character profile, but may
  // resolve the same logical Tile16 differently. Keep each page separate.
  for (int i = 0; i < kPageCount; ++i) {
    const auto record = pages.subspan(i * 8, 8);
    if (Empty(record) || record[6] != requested[6])
      continue;
    const int physical = kFirst + i;
    if (result.pages.size() >= 4) {
      return absl::FailedPreconditionError("Invalid resident area extent");
    }
    result.pages.push_back(physical);
    auto& display = result.display[physical];
    auto& tiles = result.characters[physical];
    RETURN_IF_ERROR(ReadCharacters(
        rom, transfers.subspan(physical * 2, 2), tables.transfers,
        animations.subspan(i * 11, 11), tiles, result));
    ASSIGN_OR_RETURN(const auto palette,
                     Slice(rom, Long(palettes.subspan(i * 3)), 256));
    auto& colors = display.bg_palette_words.emplace();
    for (int j = 0; j < 128; ++j) {
      colors[j] = Word(palette.subspan(j * 2));
      if (colors[j] > 0x7FFF) {
        return absl::FailedPreconditionError("Invalid resident palette entry");
      }
    }
    RETURN_IF_ERROR(ReadRows(rom, record, tiles, display));
    if (physical == page) {
      for (const auto& row : display.display_words)
        result.terrain_rows.insert(row.first);
    }
    if (!overlays.empty()) {
      for (int slot : {0, 8}) {
        const auto overlay = overlays.subspan(i * 16 + slot, 8);
        if (Empty(overlay))
          continue;
        if (overlay[6] != record[6]) {
          return absl::FailedPreconditionError(
              "Resident overlay belongs to another area");
        }
        RETURN_IF_ERROR(ReadRows(rom, overlay, tiles, display));
        ++result.overlay_pages;
      }
    }
  }
  return result;
}

}  // namespace yaze::core
