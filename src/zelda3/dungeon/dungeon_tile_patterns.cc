#include "zelda3/dungeon/dungeon_tile_patterns.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/gfx/render/background_buffer.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/object_parser.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace {

constexpr size_t kMaxSourceBytes = 65536;
constexpr uint32_t kFirstPatternPc = 0x1B52;
constexpr uint32_t kPatternBankEnd = 0x8000;
constexpr int kNorthCurtainClosedOffset = 0x078A;
constexpr int kFancyDungeonExitObjectOffset = 0x2656;
constexpr int kCaveExitLightObjectOffset = 0x26F6;

std::optional<uint32_t> HexLiteral(absl::string_view text, size_t digits) {
  text = absl::StripAsciiWhitespace(text);
  if (text.size() < 2 || text.size() > digits + 1 || text.front() != '$') {
    return std::nullopt;
  }
  uint32_t value = 0;
  for (char ch : text.substr(1)) {
    if (!absl::ascii_isxdigit(ch)) {
      return std::nullopt;
    }
    value = value * 16 +
            (ch <= '9' ? ch - '0' : absl::ascii_tolower(ch) - 'a' + 10);
  }
  return value;
}

// Semicolons inside an assertion message are text, not assembler comments.
absl::string_view StripComment(absl::string_view line) {
  bool quoted = false;
  for (size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '"')
      quoted = !quoted;
    if (line[i] == ';' && !quoted)
      return line.substr(0, i);
  }
  return line;
}

std::optional<uint32_t> ProgramCounterAssertion(absl::string_view operand) {
  if (!absl::ConsumePrefix(&operand, "pc()"))
    return std::nullopt;
  operand = absl::StripAsciiWhitespace(operand);
  if (!absl::ConsumePrefix(&operand, "=="))
    return std::nullopt;
  const auto comma = operand.find(',');
  const auto address = HexLiteral(operand.substr(0, comma), 6);
  if (!address || *address < 0x009B52 || *address > 0x00FFFF)
    return std::nullopt;
  if (comma != absl::string_view::npos) {
    auto message = absl::StripAsciiWhitespace(operand.substr(comma + 1));
    if (message.size() < 2 || message.front() != '"' || message.back() != '"')
      return std::nullopt;
    message.remove_prefix(1);
    message.remove_suffix(1);
    if (message.find_first_of("\\\"") != absl::string_view::npos)
      return std::nullopt;
  }
  return address;
}

bool IsLabel(absl::string_view text) {
  if (text.empty() || text.back() != ':')
    return false;
  text.remove_suffix(1);
  if (!text.empty() && text.front() == '#')
    text.remove_prefix(1);
  if (text.empty() ||
      !(absl::ascii_isalpha(text.front()) || text.front() == '_')) {
    return false;
  }
  for (char ch : text) {
    if (!(absl::ascii_isalnum(ch) || ch == '_'))
      return false;
  }
  return true;
}

bool IsValidBank00PatternPc(uint32_t pc) {
  return pc >= kFirstPatternPc && pc + 2 <= kPatternBankEnd && (pc & 1u) == 0;
}

uint16_t ReadRomWordRaw(const std::vector<uint8_t>& rom_data, int pc) {
  return static_cast<uint16_t>(rom_data[pc] | (rom_data[pc + 1] << 8));
}

uint16_t ResolveWordFromRomAndPatterns(const std::vector<uint8_t>& rom_data,
                                       uint32_t pc_address,
                                       const DungeonTilePatterns* patterns,
                                       bool* overridden) {
  uint16_t word = ReadRomWordRaw(rom_data, static_cast<int>(pc_address));
  if (overridden != nullptr) {
    *overridden = false;
  }
  if (patterns != nullptr) {
    if (const auto it = patterns->words.find(pc_address);
        it != patterns->words.end()) {
      word = it->second;
      if (overridden != nullptr) {
        *overridden = true;
      }
    }
  }
  return word;
}

const char* DoorDirectionLabel(DoorDirection dir) {
  switch (dir) {
    case DoorDirection::North:
      return "North";
    case DoorDirection::South:
      return "South";
    case DoorDirection::West:
      return "West";
    case DoorDirection::East:
      return "East";
  }
  return "Unknown";
}

bool IsWallProfileKnownClass(uint16_t object_id) {
  return (object_id >= 0x001 && object_id <= 0x004) ||
         (object_id >= 0x061 && object_id <= 0x064) ||
         (object_id >= 0x100 && object_id <= 0x10F) ||
         (object_id >= 0x009 && object_id <= 0x014) || object_id == 0x03A ||
         object_id == 0x03B || object_id == 0x076 || object_id == 0x077 ||
         object_id == 0x081 || object_id == 0x082;
}

void DetermineObjectGridShape(int16_t object_id, size_t word_count, int* cols,
                              int* rows, bool* column_major,
                              std::string* note) {
  const uint16_t uid = static_cast<uint16_t>(object_id);
  if (IsWallProfileKnownClass(uid)) {
    const auto gl = DescribeWallClassGrid(uid, word_count);
    *cols = gl.cols;
    *rows = gl.rows;
    *column_major = gl.column_major;
    return;
  }

  switch (uid) {
    case 0x137:
      *cols = 20;
      *rows = 4;
      *column_major = true;
      *note = "Dam Floodgate: cols 0-9 closed, cols 10-19 water-open";
      return;
    case 0xF99:
      *cols = 4;
      *rows = 2;
      *column_major = true;
      *note = "Chest: cols 0-1 closed, cols 2-3 open";
      return;
    case 0xFB1:
      *cols = 8;
      *rows = 3;
      *column_major = true;
      *note = "Big Chest: cols 0-3 closed, cols 4-7 open";
      return;
    case 0xFC7:
      *cols = 8;
      *rows = 4;
      *column_major = true;
      *note = "Bombable Floor: cols 0-3 intact, cols 4-7 bombed";
      return;
    case 0xF80:
      *cols = 8;
      *rows = 4;
      *column_major = true;
      *note = "Empty/Spitting Water Face pair";
      return;
    case 0x13C:
      *cols = 6;
      *rows = 4;
      *column_major = true;
      return;
    case 0x13F:
      *cols = 8;
      *rows = 7;
      *column_major = true;
      return;
    case 0x135:
    case 0x136:
      *cols = 4;
      *rows = 2;
      *column_major = true;
      return;
    case 0x122:
    case 0x128:
      *cols = 4;
      *rows = 5;
      *column_major = true;
      return;
    case 0x123:
    case 0x13D:
    case 0xFF9:
    case 0x138:
    case 0x139:
    case 0x13A:
    case 0x13B:
      *cols = 4;
      *rows = 3;
      *column_major = true;
      return;
    case 0x12C:
      *cols = 3;
      *rows = 6;
      *column_major = true;
      return;
    case 0x13E:
      *cols = 6;
      *rows = 3;
      *column_major = true;
      return;
    case 0xFF0:
      *cols = 4;
      *rows = 8;
      *column_major = true;
      *note =
          "The top 4×4 stamp repeats two tiles lower. The lower 4×4 "
          "stamp starts six tiles below the placement.";
      return;
    case 0xFF1:
    case 0xFF4:
      *cols = 8;
      *rows = 8;
      *column_major = true;
      return;
    case 0xFF8:
      *cols = 8;
      *rows = 4;
      *column_major = true;
      return;
    case 0x047:
      *cols = 3;
      *rows = 5;
      *column_major = true;
      return;
    case 0x048:
    case 0x04C:
      *cols = 3;
      *rows = 3;
      *column_major = true;
      return;
    case 0x0CD:
    case 0x0CE:
      *cols = 6;
      *rows = 4;
      *column_major = true;
      return;
    default:
      break;
  }

  auto& registry = DrawRoutineRegistry::Get();
  const int routine_id = registry.GetRoutineIdForObject(object_id);
  const DrawRoutineInfo* info =
      routine_id >= 0 ? registry.GetRoutineInfo(routine_id) : nullptr;
  const int n = static_cast<int>(word_count);
  const bool row_major_downwards =
      routine_id == DrawRoutineIds::kDownwards4x2_1to15or26 ||
      routine_id == DrawRoutineIds::kDownwards4x2_1to16_BothBG ||
      routine_id == DrawRoutineIds::kDownwardsDecor4x2spaced4_1to16;
  if (info != nullptr && info->base_width > 0 && info->base_height > 0 &&
      info->base_width * info->base_height == n) {
    *cols = info->base_width;
    *rows = info->base_height;
    *column_major = !row_major_downwards;
    return;
  }
  if (n % 4 == 0 && n >= 4 && n <= 16) {
    *cols = n / 4;
    *rows = 4;
    *column_major = true;
    return;
  }
  if (n % 2 == 0 && n >= 2 && n <= 16) {
    *cols = n / 2;
    *rows = 2;
    *column_major = true;
    return;
  }
  *cols = std::clamp(n, 1, 8);
  *rows = std::max(1, (n + *cols - 1) / *cols);
  *column_major = false;
}

std::string SerializeBlocksOnly(const std::map<uint32_t, uint16_t>& overrides) {
  std::string out;
  auto it = overrides.begin();
  while (it != overrides.end()) {
    if (!IsValidBank00PatternPc(it->first)) {
      ++it;
      continue;
    }
    const uint32_t start_pc = it->first;
    std::vector<uint16_t> words;
    uint32_t expected_pc = start_pc;
    while (it != overrides.end() && it->first == expected_pc &&
           IsValidBank00PatternPc(it->first)) {
      words.push_back(it->second);
      expected_pc += 2;
      ++it;
    }
    const uint32_t start_snes = start_pc + 0x8000u;
    const uint32_t end_snes = expected_pc + 0x8000u;
    absl::StrAppendFormat(&out, "org $%06X\n", start_snes);
    for (size_t i = 0; i < words.size(); i += 8) {
      out += "  dw ";
      const size_t chunk_end = std::min(words.size(), i + 8);
      for (size_t j = i; j < chunk_end; ++j) {
        if (j > i) {
          out += ", ";
        }
        absl::StrAppendFormat(&out, "$%04X", words[j]);
      }
      out += "\n";
    }
    absl::StrAppendFormat(&out, "assert pc() == $%06X\n\n", end_snes);
  }
  return out;
}

}  // namespace

uint16_t ResolveDoorTableRenderType(DoorDirection direction,
                                    uint16_t raw_type) {
  switch (raw_type) {
    case static_cast<uint16_t>(DoorType::BigKeyDoor):
      return direction == DoorDirection::South
                 ? static_cast<uint16_t>(DoorType::NormalDoor)
                 : raw_type;
    case static_cast<uint16_t>(DoorType::BottomSidedShutter):
      return (direction == DoorDirection::North ||
              direction == DoorDirection::West)
                 ? static_cast<uint16_t>(DoorType::DoubleSidedShutter)
                 : static_cast<uint16_t>(DoorType::NormalDoor);
    case static_cast<uint16_t>(DoorType::TopSidedShutter):
      return (direction == DoorDirection::North ||
              direction == DoorDirection::West)
                 ? static_cast<uint16_t>(DoorType::NormalDoor)
                 : static_cast<uint16_t>(DoorType::DoubleSidedShutter);
    case static_cast<uint16_t>(DoorType::BottomShutterLower):
      return (direction == DoorDirection::North ||
              direction == DoorDirection::West)
                 ? static_cast<uint16_t>(DoorType::DoubleSidedShutterLower)
                 : static_cast<uint16_t>(DoorType::NormalDoorOneSidedShutter);
    case static_cast<uint16_t>(DoorType::TopShutterLower):
      return (direction == DoorDirection::North ||
              direction == DoorDirection::West)
                 ? static_cast<uint16_t>(DoorType::NormalDoorOneSidedShutter)
                 : static_cast<uint16_t>(DoorType::DoubleSidedShutterLower);
    default:
      return raw_type;
  }
}

uint16_t ResolveDoorReplacementType(const Rom& rom, DoorType stored_type,
                                    bool is_open, bool shutter_active) {
  const uint16_t raw = static_cast<uint16_t>(stored_type);
  if (!is_open && stored_type != DoorType::EyeWatchDoor)
    return raw;
  if (shutter_active && (stored_type == DoorType::DoubleSidedShutter ||
                         stored_type == DoorType::DoubleSidedShutterLower))
    return raw;
  // DoorwayReplacementDoorGFX is indexed by the original byte offset.
  constexpr size_t kReplacementTablePc = 0x1A02;
  const auto address = kReplacementTablePc + raw;
  if (address + 1 >= rom.size())
    return raw;
  return ReadRomWordRaw(rom.vector(), address);
}

absl::StatusOr<DungeonTilePatterns> ParseDungeonTilePatterns(
    absl::string_view source) {
  if (source.size() > kMaxSourceBytes) {
    return absl::ResourceExhaustedError(
        "Dungeon pattern source exceeds 64 KiB");
  }
  DungeonTilePatterns result;
  result.source_text = std::string(source);
  std::optional<uint32_t> cursor;
  int line_number = 0;
  for (absl::string_view line : absl::StrSplit(source, '\n')) {
    ++line_number;
    line = absl::StripAsciiWhitespace(StripComment(line));
    if (line.empty() || line == "lorom" || IsLabel(line))
      continue;
    const auto fail = [&](absl::string_view reason) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Dungeon pattern line %d: %s", line_number, reason));
    };
    const size_t split = line.find_first_of(" \t");
    const auto command = line.substr(0, split);
    const auto operand = split == absl::string_view::npos
                             ? absl::string_view{}
                             : absl::StripAsciiWhitespace(line.substr(split));
    if (command == "org") {
      const auto address = HexLiteral(operand, 6);
      if (!address || *address < 0x009B52 || *address > 0x00FFFE ||
          (*address & 1) != 0) {
        return fail(
            "org must name an aligned bank-00 object-data address "
            "($009B52-$00FFFE)");
      }
      cursor = *address - 0x8000;
    } else if (command == "dw") {
      if (!cursor)
        return fail("dw requires an org first");
      for (absl::string_view token : absl::StrSplit(operand, ',')) {
        const auto word = HexLiteral(token, 4);
        if (!word)
          return fail("dw requires literal $0000-$FFFF words");
        if (*cursor < kFirstPatternPc || *cursor + 2 > kPatternBankEnd) {
          return fail("tile words cross the bank-00 object-data boundary");
        }
        if (!result.words.emplace(*cursor, static_cast<uint16_t>(*word))
                 .second) {
          return fail("tile words overlap an earlier declaration");
        }
        token = absl::StripAsciiWhitespace(token);
        result.tokens.emplace(
            *cursor, DungeonTilePatterns::Token{
                         static_cast<size_t>(token.data() - source.data()),
                         token.size()});
        *cursor += 2;
      }
    } else if (command == "assert") {
      if (!cursor)
        return fail("assert pc() requires an org first");
      const auto address = ProgramCounterAssertion(operand);
      if (!address) {
        return fail(
            "assert requires pc() == $00xxxx with an optional quoted "
            "message; expressions are not supported");
      }
      const uint32_t actual = *cursor + 0x8000;
      if (*address != actual) {
        return fail(absl::StrFormat(
            "assert pc() failed: expected $%06X, current address $%06X",
            *address, actual));
      }
    } else {
      return fail(
          "unsupported statement; only labels, lorom, org, literal dw "
          "and assert pc() == $00xxxx are supported");
    }
  }
  if (result.words.empty()) {
    return absl::InvalidArgumentError(
        "Dungeon pattern source contains no tile words");
  }
  return result;
}

absl::StatusOr<DungeonTilePatterns> LoadDungeonTilePatterns(
    const std::string& path) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error)
    return absl::NotFoundError("Cannot read dungeon pattern source: " + path);
  if (size > kMaxSourceBytes) {
    return absl::ResourceExhaustedError(
        "Dungeon pattern source exceeds 64 KiB: " + path);
  }
  std::ifstream file(path, std::ios::binary);
  if (!file)
    return absl::NotFoundError("Cannot open dungeon pattern source: " + path);
  // Bound the read even if the file grows after file_size().
  std::string text(kMaxSourceBytes + 1, '\0');
  file.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<size_t>(file.gcount()));
  if (file.bad())
    return absl::DataLossError("Cannot read dungeon pattern source: " + path);
  auto result = ParseDungeonTilePatterns(text);
  if (!result.ok()) {
    return absl::Status(result.status().code(),
                        path + ": " + std::string(result.status().message()));
  }
  const auto canonical_path = std::filesystem::canonical(path, error);
  if (error)
    return absl::NotFoundError("Cannot resolve dungeon pattern source: " +
                               path);
  result->source_path = canonical_path.string();
  return result;
}

absl::Status PublishDungeonTilePatterns(
    const DungeonTilePatterns& expected,
    const std::map<uint32_t, uint16_t>& replacements) {
  if (expected.source_path.empty()) {
    return absl::FailedPreconditionError("Pattern source has no file path");
  }
  auto lock = core::AcquireSourceArtifactPublicationLock(
      {expected.source_path},
      {"dungeon tile patterns", "dungeon pattern source"});
  if (!lock.ok())
    return lock.status();
  auto current = LoadDungeonTilePatterns(expected.source_path);
  if (!current.ok())
    return current.status();
  if (current->source_text != expected.source_text) {
    return absl::AbortedError(
        "Wall pattern source changed after opening; reopen before applying");
  }
  std::map<size_t, std::pair<size_t, uint16_t>, std::greater<size_t>> edits;
  for (const auto& [pc, word] : replacements) {
    const auto token = current->tokens.find(pc);
    if (token == current->tokens.end()) {
      return absl::FailedPreconditionError(
          "Tile is not owned by this pattern source");
    }
    edits.emplace(token->second.offset,
                  std::make_pair(token->second.length, word));
  }
  std::string after = current->source_text;
  for (const auto& [offset, edit] : edits) {
    after.replace(offset, edit.first, absl::StrFormat("$%04X", edit.second));
  }
  auto parsed = ParseDungeonTilePatterns(after);
  if (!parsed.ok())
    return parsed.status();
  auto expected_words = current->words;
  for (const auto& [pc, word] : replacements)
    expected_words.at(pc) = word;
  if (parsed->words != expected_words) {
    return absl::DataLossError("Pattern edit changed unrelated tile words");
  }
  return core::PublishSourceArtifacts(
      **lock,
      {{.target = expected.source_path,
        .before = expected.source_text,
        .after = after}},
      core::ComputeSourceArtifactSha256(expected.source_text));
}

absl::StatusOr<ResolvedTilePatternGrid> ResolveDoorTilePattern(
    const Rom* rom, DoorDirection direction, DoorType type,
    const DungeonTilePatterns* patterns) {
  return ResolvePlacedDoorTilePattern(rom, direction, type, patterns, false,
                                      false, nullptr);
}

absl::StatusOr<ResolvedTilePatternGrid> ResolvePlacedDoorTilePattern(
    const Rom* rom, DoorDirection direction, DoorType type,
    const DungeonTilePatterns* patterns, bool is_open, bool shutter_active,
    std::optional<uint16_t>* regular_frame_offset) {
  if (regular_frame_offset)
    regular_frame_offset->reset();
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();
  const std::string door_label =
      absl::StrFormat("%s %s ($%02X)", DoorDirectionLabel(direction),
                      GetDoorTypeName(type), static_cast<uint8_t>(type));

  const bool is_nonvisual_marker =
      type == DoorType::DungeonSwapMarker ||
      type == DoorType::LayerSwapMarker ||
      (type == DoorType::ExitMarker && (direction == DoorDirection::North ||
                                        direction == DoorDirection::South));
  if (is_nonvisual_marker || type == DoorType::UnusedCaveExit) {
    return absl::InvalidArgumentError(
        door_label +
        " is non-visual or priority-only and has no tile pattern table");
  }

  if (IsExpandedDoorType(type))
    return absl::FailedPreconditionError(
        "Expanded door uses its catalog frame");
  const auto effective_type =
      ResolveDoorReplacementType(*rom, type, is_open, shutter_active);
  ResolvedTilePatternGrid grid;
  grid.label = door_label;

  auto populate =
      [&](int base_addr, int width, int height,
          bool col_major) -> absl::StatusOr<ResolvedTilePatternGrid> {
    if (base_addr < 0 ||
        base_addr + width * height * 2 > static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError(
          absl::StrFormat("%s tile data out of ROM bounds at PC 0x%06X",
                          door_label, base_addr));
    }
    grid.cols = width;
    grid.rows = height;
    grid.column_major = col_major;
    grid.cells.reserve(static_cast<size_t>(width * height));
    if (col_major) {
      for (int c = 0; c < width; ++c) {
        for (int r = 0; r < height; ++r) {
          const uint32_t pc =
              static_cast<uint32_t>(base_addr + (c * height + r) * 2);
          bool over = false;
          const uint16_t w =
              ResolveWordFromRomAndPatterns(rom_data, pc, patterns, &over);
          grid.cells.push_back({c, r, pc, w, over});
          if (!IsValidBank00PatternPc(pc)) {
            grid.read_only_non_bank00 = true;
          }
        }
      }
    } else {
      for (int r = 0; r < height; ++r) {
        for (int c = 0; c < width; ++c) {
          const uint32_t pc =
              static_cast<uint32_t>(base_addr + (r * width + c) * 2);
          bool over = false;
          const uint16_t w =
              ResolveWordFromRomAndPatterns(rom_data, pc, patterns, &over);
          grid.cells.push_back({c, r, pc, w, over});
          if (!IsValidBank00PatternPc(pc)) {
            grid.read_only_non_bank00 = true;
          }
        }
      }
    }
    return grid;
  };

  if (direction == DoorDirection::North && type == DoorType::CurtainDoor) {
    if (is_open) {
      const auto entry = kDoorGfxUp + effective_type;
      if (entry + 1 >= rom_data.size())
        return absl::OutOfRangeError("North curtain replacement out of range");
      grid.note = "Open north curtain uses its replacement 4x4 table";
      return populate(kRoomObjectTileAddress + ReadRomWordRaw(rom_data, entry),
                      4, 4, true);
    }
    grid.note = "Closed north curtain uses fixed 4x4 table obj078A";
    return populate(kRoomObjectTileAddress + kNorthCurtainClosedOffset, 4, 4,
                    true);
  }
  if (direction == DoorDirection::North && type == DoorType::ExplodingWall) {
    const int entry_addr = kDoorGfxUp + 0x54;
    if (entry_addr + 1 >= static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("Exploding wall table out of range");
    }
    const int base_addr =
        kRoomObjectTileAddress + ReadRomWordRaw(rom_data, entry_addr);
    grid.note =
        "Closed exploding wall draws nothing; showing North open-segment "
        "replacement words";
    return populate(base_addr, 5, 5, true);
  }
  if (direction == DoorDirection::South) {
    switch (type) {
      case DoorType::FancyDungeonExit:
      case DoorType::FancyDungeonExitLower:
        grid.note = "South Fancy Dungeon Exit uses 10x8 row-major obj2656";
        return populate(kRoomObjectTileAddress + kFancyDungeonExitObjectOffset,
                        10, 8, false);
      case DoorType::ExitLower:
      case DoorType::CaveExit:
      case DoorType::LitCaveExitLower:
        grid.note = "South Cave Exit uses 4x4 column-major obj26F6";
        return populate(kRoomObjectTileAddress + kCaveExitLightObjectOffset, 4,
                        4, true);
      default:
        break;
    }
  }

  if (is_open && direction == DoorDirection::North &&
      (type == DoorType::SmallKeyStairsUp ||
       type == DoorType::SmallKeyStairsDown ||
       type == DoorType::SmallKeyStairsUpLower ||
       type == DoorType::SmallKeyStairsDownLower))
    return absl::NotFoundError("Open key stairs draw no frame");
  if (static_cast<uint16_t>(type) <
          static_cast<uint16_t>(DoorType::NormalDoorOneSidedShutter) &&
      (effective_type == static_cast<uint16_t>(DoorType::WaterfallDoor) ||
       effective_type == static_cast<uint16_t>(DoorType::CurtainDoor)))
    return absl::NotFoundError("Door has no visible frame in this state");

  int offset_table_addr = kDoorGfxUp;
  switch (direction) {
    case DoorDirection::North:
      offset_table_addr = kDoorGfxUp;
      break;
    case DoorDirection::South:
      offset_table_addr = kDoorGfxDown;
      break;
    case DoorDirection::West:
      offset_table_addr = kDoorGfxLeft;
      break;
    case DoorDirection::East:
      offset_table_addr = kDoorGfxRight;
      break;
  }
  const uint16_t resolved_type =
      ResolveDoorTableRenderType(direction, effective_type);
  const int table_entry_addr = offset_table_addr + resolved_type;
  if (table_entry_addr < 0 ||
      table_entry_addr + 1 >= static_cast<int>(rom_data.size())) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Door offset entry out of ROM bounds at PC 0x%06X", table_entry_addr));
  }
  const uint16_t tile_offset = ReadRomWordRaw(rom_data, table_entry_addr);
  const int tile_data_addr = kRoomObjectTileAddress + tile_offset;
  const DoorDimensions dims = GetDoorDimensions(direction);
  auto result =
      populate(tile_data_addr, dims.width_tiles, dims.height_tiles, true);
  if (result.ok() && regular_frame_offset) {
    *regular_frame_offset = tile_offset;
  }
  return result;
}

absl::StatusOr<std::array<uint16_t, 8>> ReadRoomFloorTileWords(
    const Rom* rom, uint8_t floor_graphics, const DungeonTilePatterns* patterns,
    const std::map<uint32_t, uint16_t>* live_overrides) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  const auto& data = rom->vector();
  std::array<uint16_t, 8> words;
  for (int i = 0; i < words.size(); ++i) {
    const int pc = gfx::DungeonFloorWordAddress(kTileAddress, kTileAddressFloor,
                                                floor_graphics, i);
    if (static_cast<size_t>(pc) + 1 >= data.size()) {
      return absl::OutOfRangeError("Room floor pattern outside ROM");
    }
    words[i] = ResolveWordFromRomAndPatterns(data, pc, patterns, nullptr);
    if (live_overrides) {
      const auto it = live_overrides->find(pc);
      if (it != live_overrides->end())
        words[i] = it->second;
    }
  }
  return words;
}

absl::StatusOr<ResolvedTilePatternGrid> ResolveRoomFloorTilePattern(
    const Rom* rom, uint8_t floor_graphics,
    const DungeonTilePatterns* patterns) {
  ASSIGN_OR_RETURN(const auto words,
                   ReadRoomFloorTileWords(rom, floor_graphics, patterns));
  ResolvedTilePatternGrid grid;
  grid.label = absl::StrFormat("Room floor $%X", floor_graphics & 0x0F);
  grid.cols = 4;
  grid.rows = 2;
  grid.column_major = false;
  grid.note = "The room header selects this repeating floor stamp.";
  for (int i = 0; i < words.size(); ++i) {
    const uint32_t pc = gfx::DungeonFloorWordAddress(
        kTileAddress, kTileAddressFloor, floor_graphics, i);
    grid.cells.push_back(
        {i % 4, i / 4, pc, words[i], patterns && patterns->words.contains(pc)});
  }
  return grid;
}

absl::StatusOr<ResolvedTilePatternGrid> ResolveObjectTilePattern(
    Rom* rom, int16_t object_id, const DungeonTilePatterns* patterns) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();
  const uint16_t uid = static_cast<uint16_t>(object_id);
  ResolvedTilePatternGrid grid;
  grid.label = absl::StrFormat("$%03X %s", uid, GetObjectName(object_id));

  if (uid == 0xF95 || uid == 0xFF2) {
    int data_pc = kRoomObjectTileAddress + 0x1DFA;
    if (uid == 0xFF2) {
      const int entry = kRoomObjectSubtype3 + (uid - 0xF80) * 2;
      if (entry < 0 || entry + 1 >= static_cast<int>(rom_data.size())) {
        return absl::OutOfRangeError("Trinexx shell data offset out of range");
      }
      data_pc = kRoomObjectTileAddress +
                static_cast<int16_t>(ReadRomWordRaw(rom_data, entry));
    }
    if (data_pc < 0 || data_pc + 160 > static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("Big decor object tile data out of range");
    }
    grid.cols = 10;
    grid.rows = 8;
    grid.column_major = false;
    grid.cells.reserve(80);
    for (int r = 0; r < 8; ++r) {
      for (int c = 0; c < 10; ++c) {
        const uint32_t pc = static_cast<uint32_t>(data_pc + (r * 10 + c) * 2);
        bool over = false;
        const uint16_t w =
            ResolveWordFromRomAndPatterns(rom_data, pc, patterns, &over);
        grid.cells.push_back({c, r, pc, w, over});
        if (!IsValidBank00PatternPc(pc)) {
          grid.read_only_non_bank00 = true;
        }
      }
    }
    return grid;
  }

  ObjectParser parser(rom, patterns);
  ASSIGN_OR_RETURN(const auto addrs,
                   parser.ResolveTileReadWordAddresses(object_id));
  if (addrs.empty()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Object $%03X has no editable ROM tile words", uid));
  }

  DetermineObjectGridShape(object_id, addrs.size(), &grid.cols, &grid.rows,
                           &grid.column_major, &grid.note);
  grid.cells.reserve(addrs.size());

  for (size_t idx = 0; idx < addrs.size(); ++idx) {
    // Floor light routines consume one 4x4 column-major stamp at a time,
    // traversing complete blocks before moving across or down.
    const int col = grid.column_major ? static_cast<int>(idx / grid.rows)
                                      : static_cast<int>(idx % grid.cols);
    const int row = grid.column_major ? static_cast<int>(idx % grid.rows)
                                      : static_cast<int>(idx / grid.cols);
    size_t source_index = idx;
    if (uid == 0xFF0 || uid == 0xFF1 || uid == 0xFF4) {
      const int block = (row / 4) * (grid.cols / 4) + col / 4;
      source_index = block * 16 + (col % 4) * 4 + row % 4;
    }
    const uint32_t pc = addrs[source_index];
    bool over = false;
    uint16_t w = 0;
    if (static_cast<size_t>(pc) + 1 < rom_data.size()) {
      w = ResolveWordFromRomAndPatterns(rom_data, pc, patterns, &over);
    }
    grid.cells.push_back({col, row, pc, w, over});
    if (!IsValidBank00PatternPc(pc)) {
      grid.read_only_non_bank00 = true;
    }
  }
  return grid;
}

std::string SerializeDungeonTilePatternsAsm(
    const std::map<uint32_t, uint16_t>& overrides,
    std::string_view header_comment) {
  std::string out;
  if (!header_comment.empty()) {
    for (absl::string_view line : absl::StrSplit(header_comment, '\n')) {
      absl::StrAppend(&out, "; ", line, "\n");
    }
    out += "\n";
  }
  out += "lorom\n\n";
  out += SerializeBlocksOnly(overrides);
  return out;
}

absl::StatusOr<std::string> PrepareStagedDungeonTilePatterns(
    const DungeonTilePatterns& current,
    const std::map<uint32_t, uint16_t>& overrides,
    std::string_view header_comment) {
  for (const auto& [pc, word] : overrides)
    if (!IsValidBank00PatternPc(pc))
      return absl::OutOfRangeError(
          "Tile word is outside editable bank-00 data");
  std::map<size_t, std::pair<size_t, uint16_t>, std::greater<size_t>> edits;
  std::map<uint32_t, uint16_t> new_blocks;
  for (const auto& [pc, word] : overrides) {
    const auto tok = current.tokens.find(pc);
    if (tok != current.tokens.end()) {
      edits.emplace(tok->second.offset,
                    std::make_pair(tok->second.length, word));
    } else {
      new_blocks.emplace(pc, word);
    }
  }

  std::string after = current.source_text;
  for (const auto& [offset, edit] : edits) {
    after.replace(offset, edit.first, absl::StrFormat("$%04X", edit.second));
  }
  if (!new_blocks.empty()) {
    if (!after.empty() && after.back() != '\n') {
      after.push_back('\n');
    }
    after += "\n";
    if (!header_comment.empty()) {
      for (absl::string_view line : absl::StrSplit(header_comment, '\n')) {
        absl::StrAppend(&after, "; ", line, "\n");
      }
    }
    after += SerializeBlocksOnly(new_blocks);
  }

  auto parsed = ParseDungeonTilePatterns(after);
  if (!parsed.ok()) {
    return parsed.status();
  }
  auto expected_words = current.words;
  for (const auto& [pc, word] : overrides) {
    expected_words[pc] = word;
  }
  if (parsed->words != expected_words) {
    return absl::DataLossError("Staged pattern save changed unrelated words");
  }
  return after;
}

absl::Status SaveStagedDungeonTilePatterns(
    const std::filesystem::path& target_path,
    const std::map<uint32_t, uint16_t>& overrides,
    std::string_view header_comment) {
  if (target_path.empty()) {
    return absl::InvalidArgumentError("Target .asm path must not be empty");
  }
  if (overrides.empty()) {
    return absl::InvalidArgumentError(
        "No staged tile pattern overrides to save");
  }
  for (const auto& [pc, _] : overrides) {
    if (!IsValidBank00PatternPc(pc)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "PC address 0x%06X is not an aligned bank-00 RoomDrawObjectData "
          "word ($1B52-$7FFE)",
          pc));
    }
  }

  std::error_code ec;
  const bool exists = std::filesystem::exists(target_path, ec);
  if (ec) {
    return absl::InternalError("Cannot inspect target pattern path: " +
                               ec.message());
  }

  if (!exists) {
    if (target_path.has_parent_path()) {
      std::filesystem::create_directories(target_path.parent_path(), ec);
      if (ec) {
        return absl::PermissionDeniedError(
            "Cannot create directory for pattern ASM: " + ec.message());
      }
    }
    auto lock = core::AcquireSourceArtifactPublicationLock(
        {target_path}, {"dungeon tile patterns", "dungeon pattern source"});
    if (!lock.ok()) {
      return lock.status();
    }
    if (std::filesystem::exists(target_path, ec)) {
      return absl::AbortedError(
          "Pattern file appeared while acquiring publication lock");
    }
    const std::string text =
        SerializeDungeonTilePatternsAsm(overrides, header_comment);
    auto verified = ParseDungeonTilePatterns(text);
    if (!verified.ok()) {
      return verified.status();
    }
    const std::filesystem::path tmp_path =
        target_path.string() + ".tmp." + std::to_string(overrides.size());
    {
      std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
      out.write(text.data(), static_cast<std::streamsize>(text.size()));
      if (!out.good()) {
        std::filesystem::remove(tmp_path, ec);
        return absl::DataLossError("Failed writing staged pattern ASM");
      }
    }
    std::filesystem::rename(tmp_path, target_path, ec);
    if (ec) {
      std::filesystem::remove(tmp_path, ec);
      return absl::DataLossError("Failed replacing staged pattern ASM: " +
                                 ec.message());
    }
    return absl::OkStatus();
  }

  auto lock = core::AcquireSourceArtifactPublicationLock(
      {target_path}, {"dungeon tile patterns", "dungeon pattern source"});
  if (!lock.ok()) {
    return lock.status();
  }
  auto current = LoadDungeonTilePatterns(target_path.string());
  if (!current.ok()) {
    return current.status();
  }

  ASSIGN_OR_RETURN(auto after, PrepareStagedDungeonTilePatterns(
                                   *current, overrides, header_comment));
  return core::PublishSourceArtifacts(
      **lock,
      {{.target = target_path, .before = current->source_text, .after = after}},
      core::ComputeSourceArtifactSha256(current->source_text));
}

}  // namespace yaze::zelda3
