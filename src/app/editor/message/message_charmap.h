#ifndef YAZE_APP_EDITOR_MESSAGE_MESSAGE_CHARMAP_H_
#define YAZE_APP_EDITOR_MESSAGE_MESSAGE_CHARMAP_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::editor {

// Printable ALTTP dialogue glyph range is 0x00..0x66 (103 slots; 0x67 starts
// control commands such as [IMG]).
inline constexpr int kDialogueGlyphSlotCount = 103;

// Vanilla Bank $0E proportional width table ($0E:CADF, PC 0x74ADF) has 99
// entries (0x00..0x62, PC 0x74ADF..0x74B41). Byte 0x63 at PC 0x74B42 is $80,
// the start of the Bank $0E VWF bitmask table, and must never be overwritten
// on stock ROMs.
inline constexpr int kStockRomWidthTableSize = 99;
inline constexpr uint32_t kStockRomVwfBitmaskPc = 0x74B42;

// Dialogue 2bpp font tiles begin at PC 0x70000. Executable Bank $0E code starts
// at PC 0x71000; slots 0x67..0x7F in 0x70C70..0x70CFF and 0x70D70..0x70FFF are
// HUD/non-dialogue tiles. Safe dialogue glyph writes stay strictly inside the
// 8x16 tile pairs of slots 0x00..0x66.
inline constexpr uint32_t kFontGraphicsRomPc = 0x70000;
inline constexpr uint32_t kFontGraphicsSafeEndPc = 0x71000;
inline constexpr size_t kRawFontGraphicsBytes = 0x4000;

inline constexpr char kMessageCharmapFormat[] = "yaze-message-charmap";
inline constexpr int kMessageCharmapVersion = 1;

struct CharmapEntry {
  uint8_t byte = 0;       // Dialogue glyph slot in 0x00..0x66.
  std::string character;  // Single UTF-8 character (e.g. "á").
  int base_byte = -1;     // Optional base glyph slot (0x00..0x66).
  std::string accent;     // "acute", "tilde", "diaeresis", "invert", ...
  int width = 0;          // Optional proportional width override (1..8 px).
};

// Custom locale character map for ALTTP dialogue messages. Maps UTF-8
// codepoints to dialogue glyph bytes (0x00..0x66) with optional width
// overrides and glyph synthesis metadata.
class MessageCharmap {
 public:
  std::string locale;
  std::string name;
  std::string notes;

  void Clear();
  bool empty() const { return entries_.empty(); }
  size_t size() const { return entries_.size(); }
  const std::vector<CharmapEntry>& entries() const { return entries_; }

  void SetEntry(const CharmapEntry& entry);
  void RemoveByte(uint8_t byte);

  std::optional<uint8_t> EncodeChar(std::string_view utf8_char) const;
  std::optional<std::string_view> DecodeByte(uint8_t byte) const;
  std::optional<uint8_t> WidthOverrideFor(uint8_t byte) const;
  const CharmapEntry* EntryForByte(uint8_t byte) const;

  static absl::StatusOr<MessageCharmap> ParseJson(std::string_view json_text);
  std::string SerializeJson() const;

  static absl::StatusOr<MessageCharmap> LoadFromFile(
      const std::filesystem::path& path);
  absl::Status SaveToFile(const std::filesystem::path& path) const;

  // Built-in 16-slot Spanish (es) preset inside 0x00..0x66 (Option A:
  // 9 strictly unused slots 0x5A, 0x5F..0x66 + 7 reclaimed heart-piece slots
  // 0x52..0x58).
  static MessageCharmap BuildSpanishCharmapPreset();

 private:
  void RebuildIndices();

  std::vector<CharmapEntry> entries_;
  std::unordered_map<uint8_t, size_t> byte_to_index_;
  std::unordered_map<std::string, uint8_t> char_to_byte_;
};

// ===========================================================================
// 2bpp 8x16 SNES Dialogue Font Glyph Helpers
// ===========================================================================

inline bool IsValidDialogueGlyphSlot(int slot) {
  return slot >= 0 && slot < kDialogueGlyphSlotCount;
}

// Returns {top_tile_offset, bottom_tile_offset} inside the 0x4000-byte raw
// 2bpp font buffer for a dialogue glyph slot (0x00..0x66). Each tile is 16 B.
std::pair<uint32_t, uint32_t> DialogueGlyphTileOffsets(uint8_t slot);

// Read/write one pixel (color index 0..3) in an 8x16 dialogue glyph
// (x in [0, 7], y in [0, 15]) stored in SNES 2bpp planar format.
uint8_t GetGlyphPixel(std::span<const uint8_t> raw_font_2bpp, uint8_t slot,
                      int x, int y);
void SetGlyphPixel(std::span<uint8_t> raw_font_2bpp, uint8_t slot, int x, int y,
                   uint8_t color);

void ClearGlyph2bpp(std::span<uint8_t> raw_font_2bpp, uint8_t slot);
void CopyGlyph2bpp(std::span<uint8_t> raw_font_2bpp, uint8_t dst_slot,
                   uint8_t src_slot);
void ShiftGlyph2bpp(std::span<uint8_t> raw_font_2bpp, uint8_t slot, int dx,
                    int dy);

// Synthesizes an accented or inverted 8x16 2bpp glyph at `dst_slot` from
// `base_slot` (using ALTTP's color-2 body + color-1 shadow outline style).
// Supported accents: "acute", "grave", "circumflex", "tilde", "diaeresis",
// "invert" (for ¡ and ¿).
void SynthesizeAccentedGlyph2bpp(std::span<uint8_t> raw_font_2bpp,
                                 uint8_t dst_slot, uint8_t base_slot,
                                 std::string_view accent);

// Synthesizes all entries in `charmap` that specify a valid `base_byte` and
// applies width overrides to `widths` (up to 103 slots). Returns the number of
// glyphs synthesized.
int ApplyCharmapGlyphSynthesis(std::span<uint8_t> raw_font_2bpp,
                               std::span<uint8_t> widths,
                               const MessageCharmap& charmap,
                               std::set<uint8_t>* modified_slots = nullptr);

// Computes minimal merged half-open ROM PC write ranges [start, end) covering
// only the specified dialogue glyph slots in 0x00..0x66. Guarantees every
// range stays strictly inside dialogue glyph tiles (never >= 0x71000 and never
// overlapping HUD tiles at 0x70C70..0x70CFF or 0x70D70..0x70FFF).
std::vector<std::pair<uint32_t, uint32_t>> ComputeSafeFontGraphicsWriteRanges(
    const std::set<uint8_t>& dirty_slots);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_MESSAGE_MESSAGE_CHARMAP_H_
