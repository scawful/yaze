#ifndef YAZE_ZELDA3_DUNGEON_ABYSS_GBC_STYLE_H
#define YAZE_ZELDA3_DUNGEON_ABYSS_GBC_STYLE_H

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "app/gfx/types/snes_palette.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::zelda3::abyss_gbc {

// Oracle of Secrets draws some dungeon rooms with Game Boy Color graphics
// while the player is in the Eon Abyss ($7EF3CA == $40). Which rooms do so,
// and with which donor tileset ("style"), is declared in
// <code_folder>/Dungeons/Data/abyss_gbc/styles.json. The generator
// Scripts/Generate/gen_abyss_gbc.py turns that file into per-style 3bpp sheets
// (<style>.<sheet>.lz2), one 90-word palette per style and coverage.json.
//
// This module reads both files, edits room membership in styles.json, and
// builds the in-memory sheet/palette substitution yaze uses to preview a room
// the way the Eon Abyss draws it. It never touches the ROM.

inline constexpr char kDataDirRelative[] = "Dungeons/Data/abyss_gbc";
inline constexpr char kStylesFileName[] = "styles.json";
inline constexpr char kCoverageFileName[] = "coverage.json";
inline constexpr int kRoomCount = kMaxExpandedDungeonRooms;
// Rows 2-7 of a dungeon palette, 15 colors each (the generator's PAL_DATA
// patch writes exactly this many words).
inline constexpr int kPaletteWordCount = 90;
// One 3bpp sheet: 64 tiles of 24 bytes.
inline constexpr size_t kSheet3bppBytes = 0x600;
inline constexpr size_t kSheet8bppBytes = 0x1000;

// Command that rebuilds the generated data after styles.json changes. Run it
// from the Oracle of Secrets source folder.
inline constexpr char kRegenerateCommand[] =
    "python3 Scripts/Generate/gen_abyss_gbc.py build --rom <built oos168x.sfc>";

// "0x01F" — the room-id spelling styles.json uses.
std::string FormatRoomId(int room_id);
// Accepts "0x1F", "$1F", "1F" (hex) and decimal digits prefixed with "#".
absl::StatusOr<int> ParseRoomId(std::string_view text);

struct Style {
  std::string name;
  int style_id = 0;  // 1-based list index; the runtime's style number.
  // Rooms whose vanilla palette votes for the generated GBC palette.
  std::vector<int> rooms;
  // Rooms that draw with the style but do not vote.
  std::vector<int> more_rooms;
};

struct RoomAssignment {
  const Style* style = nullptr;  // nullptr: the room keeps its SNES look.
  bool voter = false;            // true when the room is in `rooms`.
};

class StyleConfig {
 public:
  static absl::StatusOr<StyleConfig> Parse(std::string_view text);
  static absl::StatusOr<StyleConfig> LoadFile(
      const std::filesystem::path& path);

  const std::vector<Style>& styles() const { return styles_; }
  const Style* FindStyle(std::string_view name) const;
  RoomAssignment StyleForRoom(int room_id) const;

 private:
  std::vector<Style> styles_;
};

// Returns `text` with `room_id` moved to `style_name` (empty: removed from
// every style). The room goes to the end of `rooms` when `voter` is true and
// to the end of `more_rooms` otherwise. Only the edited arrays change; every
// other byte of the file is kept. Fails when the style is unknown, the room is
// out of range, or the edit would leave a style without a voter room.
// `changed` (optional) reports whether the text differs from the input.
absl::StatusOr<std::string> SetRoomStyleInText(std::string_view text,
                                               int room_id,
                                               std::string_view style_name,
                                               bool voter,
                                               bool* changed = nullptr);

// SetRoomStyleInText on a file, replaced atomically. Returns whether the file
// changed.
absl::StatusOr<bool> SetRoomStyleInFile(const std::filesystem::path& path,
                                        int room_id,
                                        std::string_view style_name,
                                        bool voter);

struct CoverageSheet {
  int sheet_id = 0;
  int slot = 0;
  bool remapped = false;  // false: the vanilla sheet stays (palette only).
  std::string stream;     // "<style>.<sheet>" when remapped.
};

struct CoverageStyle {
  std::string name;
  std::vector<int> rooms;  // Voters and non-voters the generator built for.
  std::vector<uint16_t> palette_words;
  std::vector<CoverageSheet> sheets;
};

// coverage.json: what the last generator run produced.
class Coverage {
 public:
  static absl::StatusOr<Coverage> Parse(std::string_view text);
  static absl::StatusOr<Coverage> LoadFile(const std::filesystem::path& path);

  const std::map<std::string, CoverageStyle, std::less<>>& styles() const {
    return styles_;
  }
  const CoverageStyle* FindStyle(std::string_view name) const;

 private:
  std::map<std::string, CoverageStyle, std::less<>> styles_;
};

// Rooms whose styles.json assignment differs from what coverage.json was
// generated for, as "0x01F: styles.json=house, coverage.json=none". Empty when
// the generated data matches styles.json.
std::vector<std::string> CoverageDrift(const StyleConfig& config,
                                       const Coverage& coverage);

// The substitution that makes a room render like the Eon Abyss.
struct StyleView {
  std::string style_name;
  // 8bpp (4096-byte) sheets keyed by vanilla sheet id; see
  // Room::SetGraphicsSheetOverrides.
  std::map<uint16_t, std::vector<uint8_t>> sheet_overrides;
  // 90 colors; see Room::SetDungeonPaletteOverride.
  gfx::SnesPalette palette;
  // Room-specific header substitutions belong to a per-room copy, never
  // the shared style or the saved dungeon header.
  struct Header {
    uint8_t main_blockset;
    uint8_t secondary_blockset;
    uint8_t palette;
  };
  std::optional<Header> header;
};

// Decodes `style`'s generated sheets from `data_dir` and its palette words.
absl::StatusOr<StyleView> BuildStyleView(const std::filesystem::path& data_dir,
                                         const CoverageStyle& style);

}  // namespace yaze::zelda3::abyss_gbc

#endif  // YAZE_ZELDA3_DUNGEON_ABYSS_GBC_STYLE_H
