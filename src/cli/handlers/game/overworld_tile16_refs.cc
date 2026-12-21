#include "cli/handlers/game/overworld_tile16_refs.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>
#include <system_error>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/hex.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/resource_labels.h"

namespace yaze {
namespace cli {
namespace overworld {

namespace {

constexpr uint8_t kOpIncA = 0x1A;
constexpr uint8_t kOpRts = 0x60;
constexpr uint8_t kOpRtl = 0x6B;
constexpr uint8_t kOpStaAbs = 0x8D;
constexpr uint8_t kOpStaLong = 0x8F;
constexpr uint8_t kOpStaAbsX = 0x9D;
constexpr uint8_t kOpLdxImm = 0xA2;
constexpr uint8_t kOpLdaImm = 0xA9;
constexpr uint8_t kOpRep = 0xC2;
constexpr uint8_t kOpSep = 0xE2;

constexpr size_t kVanillaOverlayPointersPc = 0x77664;
constexpr size_t kCustomOverlayDispatchPc = 0x77676;
constexpr int kVanillaOverlayMapCount = 0x80;
constexpr uint32_t kVanillaOverlayBank = 0x0E;
constexpr uint16_t kOverlayWramBase = 0x2000;
constexpr uint16_t kOverlayWramEnd = 0x3FFE;

class ScopedLabelManifestRestore {
 public:
  explicit ScopedLabelManifestRestore(zelda3::ResourceLabelProvider& provider)
      : provider_(provider), previous_(provider.hack_manifest()) {}
  ~ScopedLabelManifestRestore() { provider_.SetHackManifest(previous_); }
  ScopedLabelManifestRestore(const ScopedLabelManifestRestore&) = delete;
  ScopedLabelManifestRestore& operator=(const ScopedLabelManifestRestore&) =
      delete;

 private:
  zelda3::ResourceLabelProvider& provider_;
  const core::HackManifest* previous_ = nullptr;
};

void MergeUsers(const Tile16Users& src, Tile16Users* dst) {
  for (const auto& [id, users] : src) {
    (*dst)[id].insert(users.begin(), users.end());
  }
}

absl::StatusOr<bool> LoadPinLedgersInDataDir(
    const std::filesystem::path& data_dir, Tile16Users* out_pins,
    bool include_warnings = false) {
  bool found_ledger = false;
  for (const char* name : {"tile16_pins.json", "overlay_tile16_pins.json"}) {
    const auto path = data_dir / name;
    std::error_code error;
    const bool present = std::filesystem::exists(path, error);
    if (!present && !error) {
      continue;
    }
    ASSIGN_OR_RETURN(const auto ledger,
                     LoadTile16Pins(path.string(), include_warnings));
    found_ledger = true;
    MergeUsers(ledger, out_pins);
  }
  return found_ledger;
}

std::optional<std::filesystem::path> ReadCodeFolderFromProjectFile(
    const std::filesystem::path& project_file) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(project_file, ec) || ec) {
    return std::nullopt;
  }
  std::ifstream in(project_file, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  std::string line;
  while (std::getline(in, line)) {
    const absl::string_view trimmed = absl::StripAsciiWhitespace(line);
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') {
      continue;
    }
    constexpr absl::string_view kKey = "code_folder=";
    if (!absl::StartsWith(trimmed, kKey)) {
      continue;
    }
    const absl::string_view value =
        absl::StripAsciiWhitespace(trimmed.substr(kKey.size()));
    if (value.empty()) {
      return std::nullopt;
    }
    std::filesystem::path code_path{std::string(value)};
    if (!code_path.is_absolute()) {
      code_path = project_file.parent_path() / code_path;
    }
    return code_path.lexically_normal();
  }
  return std::nullopt;
}

absl::Status DiscoverTile16PinsNearRom(const Rom& rom, Tile16Users* out_pins) {
  if (rom.filename().empty()) {
    return absl::OkStatus();
  }
  const auto rom_dir = std::filesystem::path(rom.filename()).parent_path();
  if (rom_dir.empty()) {
    return absl::OkStatus();
  }
  if (const auto code_dir =
          ReadCodeFolderFromProjectFile(rom_dir / "project.yaze");
      code_dir.has_value()) {
    ASSIGN_OR_RETURN(const auto code_pins,
                     DiscoverTile16PinsNearPath(*code_dir));
    MergeUsers(code_pins, out_pins);
  }
  std::filesystem::path cursor = rom_dir;
  for (int depth = 0; depth < 3 && !cursor.empty(); ++depth) {
    ASSIGN_OR_RETURN(const auto dir_pins, DiscoverTile16PinsNearPath(cursor));
    MergeUsers(dir_pins, out_pins);
    if (!cursor.has_parent_path() || cursor.parent_path() == cursor) {
      break;
    }
    cursor = cursor.parent_path();
  }
  return absl::OkStatus();
}

// LoROM, mirror bit ignored: the same mapping the build check uses.
uint32_t LoRomToPc(uint32_t snes) {
  return ((snes & 0x7F0000) >> 1) | (snes & 0x7FFF);
}

std::string OverlayUser(int map_id) {
  return absl::StrFormat("ov%02X", map_id);
}

absl::StatusOr<std::string> ReadTextFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return absl::NotFoundError(absl::StrFormat("cannot read %s", path));
  }
  return std::string(std::istreambuf_iterator<char>(file),
                     std::istreambuf_iterator<char>());
}

std::string PinKey(uint16_t id) {
  return absl::StrFormat("%03X", id);
}

}  // namespace

absl::StatusOr<Tile16Users> CollectOverlayStreamTile16Refs(const Rom& rom) {
  const auto& data = rom.vector();
  const size_t size = data.size();
  if (size < static_cast<size_t>(kOverlayStreamPointerPc) +
                 kOverlayStreamMapCount * 3) {
    return absl::FailedPreconditionError(
        "ROM is too small for the overlay stream pointer table");
  }

  bool use_vanilla_table = false;
  if (data[kCustomOverlayDispatchPc] != kOpRtl) {
    for (size_t p = kVanillaOverlayPointersPc; p <= kCustomOverlayDispatchPc;
         ++p) {
      if (data[p] != 0) {
        use_vanilla_table = true;
        break;
      }
    }
  }

  const int map_count =
      use_vanilla_table ? kVanillaOverlayMapCount : kOverlayStreamMapCount;
  Tile16Users refs;
  // Relocated overlays are Map32 streams independent of playable pages.
  // Their Tile16s can have zero terrain and legacy stream references.
  ASSIGN_OR_RETURN(const auto header, zelda3::InspectOosvHeader(rom));
  if (header) {
    Rom copy(rom);
    copy.AdoptExperimentalPageTile16(rom);
    zelda3::Overworld world(&copy);
    RETURN_IF_ERROR(world.Load(&copy));
    const auto quads = world.tiles32_unique();
    for (const auto& entry : header->entries) {
      if (!entry.populated)
        continue;
      ASSIGN_OR_RETURN(const auto grid,
                       zelda3::DecodeOosvOverlayTile32(rom, entry));
      const auto user = absl::StrFormat("OOSV $%02X", entry.overlay_id);
      for (const auto index : grid) {
        if (index >= quads.size())
          return absl::DataLossError(user + " references an invalid Map32");
        const auto& q = quads[index];
        for (auto id : {q.tile0_, q.tile1_, q.tile2_, q.tile3_})
          refs[id].insert(user);
      }
    }
  }
  for (int map = 0; map < map_count; ++map) {
    uint32_t snes = 0;
    if (use_vanilla_table) {
      const size_t ptr =
          kVanillaOverlayPointersPc + static_cast<size_t>(map) * 2;
      const uint16_t addr16 =
          static_cast<uint16_t>(data[ptr] | (data[ptr + 1] << 8));
      if (addr16 == 0) {
        continue;
      }
      snes = (kVanillaOverlayBank << 16) | addr16;
    } else {
      const size_t ptr = static_cast<size_t>(kOverlayStreamPointerPc) +
                         static_cast<size_t>(map) * 3;
      snes = static_cast<uint32_t>(data[ptr]) |
             (static_cast<uint32_t>(data[ptr + 1]) << 8) |
             (static_cast<uint32_t>(data[ptr + 2]) << 16);
      if (snes == 0) {
        continue;
      }
    }
    if ((snes & 0x8000u) == 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "overlay stream %s: pointer $%06X is not in LoROM ($8000-$FFFF)",
          OverlayUser(map), snes));
    }

    size_t pc = LoRomToPc(snes);
    uint16_t value = 0;
    uint16_t x_reg = 0;
    bool m_8bit = false;
    bool x_8bit = false;
    int stores = 0;
    while (true) {
      if (pc >= size) {
        return absl::OutOfRangeError(absl::StrFormat(
            "overlay stream %s: runs past the ROM end at PC $%06X (pointer "
            "$%06X)",
            OverlayUser(map), pc, snes));
      }
      const uint8_t op = data[pc];
      if (op == kOpRtl || op == kOpRts) {
        break;
      }
      size_t instr_len = 0;
      if (op == kOpIncA) {
        instr_len = 1;
      } else if (op == kOpRep || op == kOpSep) {
        instr_len = 2;
      } else if (op == kOpLdaImm) {
        instr_len = m_8bit ? 2 : 3;
      } else if (op == kOpLdxImm) {
        instr_len = x_8bit ? 2 : 3;
      } else if (op == kOpStaAbs || op == kOpStaAbsX) {
        instr_len = 3;
      } else if (op == kOpStaLong) {
        instr_len = 4;
      } else {
        return absl::FailedPreconditionError(absl::StrFormat(
            "overlay stream %s: unexpected opcode $%02X at PC $%06X",
            OverlayUser(map), op, pc));
      }

      const size_t operand_end = pc + instr_len;
      if (operand_end > size) {
        return absl::OutOfRangeError(absl::StrFormat(
            "overlay stream %s: operand past the ROM end at PC $%06X",
            OverlayUser(map), pc));
      }

      if (op == kOpLdaImm) {
        if (m_8bit) {
          value = static_cast<uint16_t>((value & 0xFF00u) | data[pc + 1]);
        } else {
          value = static_cast<uint16_t>(data[pc + 1] | (data[pc + 2] << 8));
        }
      } else if (op == kOpLdxImm) {
        if (x_8bit) {
          x_reg = data[pc + 1];
        } else {
          x_reg = static_cast<uint16_t>(data[pc + 1] | (data[pc + 2] << 8));
        }
      } else if (op == kOpIncA) {
        if (m_8bit) {
          value = static_cast<uint16_t>((value & 0xFF00u) |
                                        ((value + 1) & 0x00FFu));
        } else {
          value = static_cast<uint16_t>(value + 1);
        }
      } else if (op == kOpRep) {
        const uint8_t mask = data[pc + 1];
        if ((mask & 0x20u) != 0)
          m_8bit = false;
        if ((mask & 0x10u) != 0)
          x_8bit = false;
      } else if (op == kOpSep) {
        const uint8_t mask = data[pc + 1];
        if ((mask & 0x20u) != 0)
          m_8bit = true;
        if ((mask & 0x10u) != 0)
          x_8bit = true;
      } else if (op == kOpStaAbs || op == kOpStaAbsX || op == kOpStaLong) {
        if (++stores > kOverlayStreamMaxStores) {
          return absl::FailedPreconditionError(
              absl::StrFormat("overlay stream %s: no RTL after %d stores",
                              OverlayUser(map), kOverlayStreamMaxStores));
        }
        const uint16_t base_addr =
            static_cast<uint16_t>(data[pc + 1] | (data[pc + 2] << 8));
        const bool bank_ok = (op != kOpStaLong) || (data[pc + 3] == 0x7Eu);
        const uint16_t eff_addr = (op == kOpStaAbsX)
                                      ? static_cast<uint16_t>(base_addr + x_reg)
                                      : base_addr;
        if (bank_ok && !m_8bit && eff_addr >= kOverlayWramBase &&
            eff_addr <= kOverlayWramEnd && (eff_addr & 1u) == 0 &&
            value < kExpandedTile16Count) {
          refs[value].insert(OverlayUser(map));
        }
      }
      pc = operand_end;
    }
  }
  return refs;
}

void AddOverlayAsmTile16Refs(const std::string& asm_text,
                             const std::string& fallback_user,
                             Tile16Users* refs) {
  static const std::regex kLabel(R"(^([A-Za-z_][A-Za-z0-9_]*):)");
  static const std::regex kImmediate(R"(LDA\.w #\$([0-9A-Fa-f]{4}))");
  std::string label;
  std::istringstream lines(asm_text);
  std::string line;
  while (std::getline(lines, line)) {
    std::smatch label_match;
    if (std::regex_search(line, label_match, kLabel)) {
      label = label_match[1].str();
    }
    for (auto it = std::sregex_iterator(line.begin(), line.end(), kImmediate);
         it != std::sregex_iterator(); ++it) {
      const int id = std::stoi((*it)[1].str(), nullptr, 16);
      if (id < kExpandedTile16Count) {
        (*refs)[static_cast<uint16_t>(id)].insert(label.empty() ? fallback_user
                                                                : label);
      }
    }
  }
}

std::set<uint16_t> CollectAsmTile16Constants(const std::string& asm_text) {
  static const std::regex kDefine(
      R"(^\s*!([A-Za-z0-9_]+)\s*=\s*\$0([0-9A-Fa-f]{3})\b)");
  static const std::regex kDefineTileName(
      R"((Tile16|Map16|(?:Open|Water|Seal|Closed)Tile|(?:Open|Closed)(?:Left|Right|TL|TR|BL|BR)|DoorStyle|Reveal|Overlay|FenceTile|GapTile|MawTile))",
      std::regex::ECMAScript | std::regex::icase);
  static const std::regex kDefineExclude(
      R"((Off(?:set|TL|TR|BL|BR|Left|Right)?$|Indoor|Room|Msg|Span|Size|Addr|Oam|Pal))",
      std::regex::ECMAScript | std::regex::icase);
  static const std::regex kTableExclude(
      R"((_(?:end|End)\b|Offsets|Colors|Caches|Faces))");
  // The hook name may live in the comment. Avoid backtracking over
  // variable-length addresses followed by arbitrary annotation text.
  const auto is_tile_patch = [](absl::string_view line) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (line.size() < 6 || !absl::ascii_isspace(line[3]))
      return false;
    line = absl::StripLeadingAsciiWhitespace(line.substr(3));
    if (line.size() < 2 || line.front() != '$' ||
        !absl::ascii_isxdigit(line[1]))
      return false;
    const auto rest = absl::AsciiStrToLower(line.substr(2));
    for (const char* name : {"updatetiles", "door", "reveal", "rockimprint",
                             "tile16", "map16", "overlay"}) {
      if (absl::StrContains(rest, name))
        return true;
    }
    return false;
  };
  static const std::regex kDwWord(R"(\bdw\b)",
                                  std::regex::ECMAScript | std::regex::icase);
  static const std::regex kDwLine(R"(^\s*dw\b)",
                                  std::regex::ECMAScript | std::regex::icase);
  std::set<uint16_t> ids;
  // These are the hot paths in the editor's project-wide scan. Match only
  // four-digit $0xxx words and keep the original trailing word boundary.
  const auto word = [](char c) {
    return absl::ascii_isalnum(c) || c == '_';
  };
  const auto literals = [&](absl::string_view line, absl::string_view prefix) {
    size_t pos = 0;
    while ((pos = line.find(prefix, pos)) != absl::string_view::npos) {
      pos += prefix.size();
      if (line.size() - pos < 3 ||
          (line.size() - pos > 3 && word(line[pos + 3])))
        continue;
      int id = 0;
      for (char c : line.substr(pos, 3)) {
        if (!absl::ascii_isxdigit(c)) {
          id = -1;
          break;
        }
        id = id * 16 + (absl::ascii_isdigit(c)
                            ? c - '0'
                            : absl::ascii_tolower(c) - 'a' + 10);
      }
      if (id >= 0)
        ids.insert(static_cast<uint16_t>(id));
    }
  };
  std::istringstream stream(asm_text);
  std::string raw_line;
  bool in_tile_table = false;
  while (std::getline(stream, raw_line)) {
    const size_t comment_pos = raw_line.find(';');
    const std::string code = comment_pos == std::string::npos
                                 ? raw_line
                                 : raw_line.substr(0, comment_pos);

    const absl::string_view trimmed = absl::StripAsciiWhitespace(code);
    if (trimmed.empty())
      continue;

    // Most ASM lines contain no Tile16 literal or directive. Avoid running
    // every regular expression on each instruction in the editor census.
    literals(trimmed, "#$0");

    std::smatch def_match;
    if (trimmed.front() == '!' && absl::StrContains(trimmed, "$0") &&
        std::regex_search(code, def_match, kDefine)) {
      const std::string sym = def_match[1].str();
      if (std::regex_search(sym, kDefineTileName) &&
          !std::regex_search(sym, kDefineExclude)) {
        ids.insert(
            static_cast<uint16_t>(std::stoi(def_match[2].str(), nullptr, 16)));
      }
    }

    if (absl::StartsWithIgnoreCase(trimmed, "org") && is_tile_patch(raw_line)) {
      in_tile_table = true;
      continue;
    }

    const auto colon = trimmed.find(':');
    auto label = trimmed.substr(0, colon);
    if (label.starts_with("#"))
      label.remove_prefix(1);
    if (colon != absl::string_view::npos && !label.empty() &&
        !absl::ascii_isdigit(label.front()) &&
        std::all_of(label.begin(), label.end(), word)) {
      const auto lower = absl::AsciiStrToLower(label);
      in_tile_table = false;
      for (const char* token :
           {"tile16", "map16", "doorstyles", "updatetiles", "mawtiles",
            "opentiles", "closedtiles", "reveal", "overlay"}) {
        if (absl::StrContains(lower, token)) {
          in_tile_table = !std::regex_search(std::string(label), kTableExclude);
          break;
        }
      }
      if (in_tile_table) {
        const std::string rest(trimmed.substr(colon + 1));
        if (std::regex_search(rest, kDwWord))
          literals(rest, "$0");
      }
      continue;
    }

    if (in_tile_table) {
      if (std::regex_search(code, kDwLine)) {
        literals(code, "$0");
      } else {
        if (!absl::StartsWithIgnoreCase(trimmed, "assert")) {
          in_tile_table = false;
        }
      }
    }
  }
  return ids;
}

absl::StatusOr<std::string> Tile16DefinitionHex(const Rom& rom, uint16_t id) {
  size_t table_pc = kExpandedTile16Pc;
  int tile_count = kExpandedTile16Count;
  const auto layout = rom::InspectLyraLayout(rom.data(), rom.size());
  if (rom::IsNativeSpecialOverworldLayout(layout)) {
    const auto entry =
        std::find_if(layout.entries.begin(), layout.entries.end(),
                     [](const auto& e) { return e.id == 400; });
    if (entry == layout.entries.end() || entry->stride != 8) {
      return absl::FailedPreconditionError(
          "Lyra directory has no 8-byte tile16 table (entry 400)");
    }
    table_pc = entry->pc_address;
    tile_count = entry->count;
  }
  if (id >= tile_count) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile16 $%03X is outside table count %d", id, tile_count));
  }
  const size_t start = table_pc + static_cast<size_t>(id) * 8;
  if (start + 8 > rom.vector().size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile16 $%03X definition is outside the ROM (PC $%06X)", id, start));
  }
  std::string hex;
  for (size_t i = 0; i < 8; ++i) {
    hex += absl::StrFormat("%02x", rom.vector()[start + i]);
  }
  return hex;
}

absl::StatusOr<Tile16Users> LoadTile16Pins(const std::string& path,
                                           bool include_warnings) {
  ASSIGN_OR_RETURN(const auto text, ReadTextFile(path));
  const auto root = nlohmann::json::parse(text, nullptr, false);
  if (!root.is_object() || !root.contains("tile16") ||
      !root["tile16"].is_object()) {
    return absl::InvalidArgumentError(
        "Tile16 pin file needs a \"tile16\" object");
  }
  Tile16Users pins;
  for (const auto& [key, pin] : root["tile16"].items()) {
    uint32_t id = 0;
    if (!yaze::util::ParseHexString(key, &id) || id >= kExpandedTile16Count ||
        !pin.is_object() || !pin.contains("def") || !pin["def"].is_string()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid Tile16 pin: %s", key));
    }
    if (!include_warnings && pin.contains("policy") &&
        pin["policy"] == "warn") {
      continue;
    }
    auto& users = pins[static_cast<uint16_t>(id)];
    const auto found = pin.find("users");
    if (found != pin.end() && found->is_array()) {
      for (const auto& user : *found) {
        if (user.is_string())
          users.insert(user.get<std::string>());
      }
    }
    if (users.empty())
      users.insert("overlay pin ledger");
  }
  return pins;
}

absl::StatusOr<Tile16Users> LoadTile16PinFiles(
    const std::vector<std::string>& raw_pin_args) {
  Tile16Users merged;
  for (const auto& raw_arg : raw_pin_args) {
    for (absl::string_view token : absl::StrSplit(raw_arg, ',')) {
      const absl::string_view trimmed = absl::StripAsciiWhitespace(token);
      if (trimmed.empty()) {
        continue;
      }
      ASSIGN_OR_RETURN(const auto ledger, LoadTile16Pins(std::string(trimmed)));
      MergeUsers(ledger, &merged);
    }
  }
  return merged;
}

namespace {
absl::StatusOr<Tile16Users> DiscoverPinLedgers(
    const std::filesystem::path& path, bool include_warnings) {
  Tile16Users pins;
  if (path.empty()) {
    return pins;
  }
  const std::filesystem::path normalized = path.lexically_normal();
  ASSIGN_OR_RETURN(
      const bool found_in_child,
      LoadPinLedgersInDataDir(normalized / "Data", &pins, include_warnings));
  if (!found_in_child) {
    const std::string leaf =
        absl::AsciiStrToLower(normalized.filename().string());
    if (leaf == "data") {
      RETURN_IF_ERROR(
          LoadPinLedgersInDataDir(normalized, &pins, include_warnings)
              .status());
    } else if (leaf == "overworld" && normalized.has_parent_path()) {
      RETURN_IF_ERROR(LoadPinLedgersInDataDir(normalized.parent_path() / "Data",
                                              &pins, include_warnings)
                          .status());
    }
  }
  return pins;
}

}  // namespace

absl::StatusOr<Tile16Users> DiscoverTile16PinsNearPath(
    const std::filesystem::path& path) {
  return DiscoverPinLedgers(path, false);
}

absl::StatusOr<Tile16Users> LoadProjectTile16Protection(
    const project::YazeProject& project, const Rom& rom) {
  if (project.code_folder.empty()) {
    return Tile16Users{};
  }
  const auto data_dir =
      std::filesystem::path(project.GetAbsolutePath(project.code_folder)) /
      "Data";
  Tile16Users pins;
  ASSIGN_OR_RETURN(const bool found_ledger,
                   LoadPinLedgersInDataDir(data_dir, &pins));
  if (!found_ledger) {
    return pins;
  }
  ASSIGN_OR_RETURN(const auto overlays, CollectOverlayStreamTile16Refs(rom));
  MergeUsers(overlays, &pins);
  return pins;
}

absl::StatusOr<Tile16Users> ResolveTile16Protection(
    const Rom& rom, const project::YazeProject* project_context,
    const std::optional<std::string>& project_arg,
    const std::optional<std::string>& asm_root,
    const std::vector<std::string>& raw_pin_args) {
  ASSIGN_OR_RETURN(Tile16Users protected_ids,
                   CollectOverlayStreamTile16Refs(rom));

  if (project_context != nullptr) {
    ASSIGN_OR_RETURN(const auto proj_pins,
                     LoadProjectTile16Protection(*project_context, rom));
    MergeUsers(proj_pins, &protected_ids);
  }

  if (project_arg.has_value() && !project_arg->empty()) {
    const std::filesystem::path p(*project_arg);
    std::error_code ec;
    const std::string ext = absl::AsciiStrToLower(p.extension().string());
    const bool is_plain_code_dir =
        std::filesystem::is_directory(p, ec) && !ec && ext != ".yazeproj" &&
        !std::filesystem::exists(p / "project.yaze", ec);
    if (is_plain_code_dir) {
      ASSIGN_OR_RETURN(const auto dir_pins, DiscoverTile16PinsNearPath(p));
      MergeUsers(dir_pins, &protected_ids);
    } else {
      ScopedLabelManifestRestore restore_labels(zelda3::GetResourceLabels());
      project::YazeProject opened;
      absl::Status open_status;
      try {
        open_status = opened.Open(*project_arg);
      } catch (const std::exception& error) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Cannot load project '%s': %s", *project_arg, error.what()));
      }
      RETURN_IF_ERROR(open_status);
      ASSIGN_OR_RETURN(const auto proj_pins,
                       LoadProjectTile16Protection(opened, rom));
      MergeUsers(proj_pins, &protected_ids);
    }
  } else if (project_context == nullptr) {
    RETURN_IF_ERROR(DiscoverTile16PinsNearRom(rom, &protected_ids));
  }

  if (asm_root.has_value() && !asm_root->empty()) {
    ASSIGN_OR_RETURN(
        const auto asm_pins,
        DiscoverTile16PinsNearPath(std::filesystem::path(*asm_root)));
    MergeUsers(asm_pins, &protected_ids);
  }

  if (!raw_pin_args.empty()) {
    ASSIGN_OR_RETURN(const auto explicit_pins,
                     LoadTile16PinFiles(raw_pin_args));
    MergeUsers(explicit_pins, &protected_ids);
  }

  return protected_ids;
}

absl::StatusOr<Tile16PinReport> CompareTile16Pins(
    const Rom& rom, const Tile16Users& refs, const std::string& pins_json) {
  nlohmann::json root = nlohmann::json::parse(pins_json, nullptr, false);
  if (root.is_discarded() || !root.is_object() || !root.contains("tile16") ||
      !root["tile16"].is_object()) {
    return absl::InvalidArgumentError(
        "pin file is not a JSON object with a \"tile16\" object");
  }
  const auto& pins = root["tile16"];
  Tile16PinReport report;
  report.pinned = static_cast<int>(pins.size());
  for (const auto& [id, users] : refs) {
    auto pin = pins.find(PinKey(id));
    if (pin == pins.end()) {
      report.unpinned.push_back(id);
      continue;
    }
    if (!pin->is_object() || !pin->contains("def") ||
        !(*pin)["def"].is_string()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("pin %s has no \"def\" string", PinKey(id)));
    }
    ASSIGN_OR_RETURN(std::string current, Tile16DefinitionHex(rom, id));
    const std::string pinned = (*pin)["def"].get<std::string>();
    if (pinned == current) {
      ++report.matched;
    } else {
      report.changed.push_back({id, pinned, current, users});
    }
  }
  return report;
}

absl::StatusOr<std::set<uint16_t>> CollectAsmTile16ConstantsFromDir(
    const std::string& root, int* files_scanned) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!fs::is_directory(root, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("--asm-root %s is not a directory", root));
  }
  if (files_scanned != nullptr) {
    *files_scanned = 0;
  }
  // A clone always walks the directory and reads every file. Cache only
  // parsing, using exact contents so same-size, same-mtime edits take effect.
  struct ParsedFile {
    std::string text;
    std::vector<uint16_t> ids;
  };
  using Cache = std::map<fs::path, ParsedFile>;
  static thread_local Cache previous;
  Cache next;
  size_t remaining = 16 * 1024 * 1024;
  std::set<uint16_t> ids;
  fs::recursive_directory_iterator it(
      root, fs::directory_options::skip_permission_denied, ec);
  for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (!name.empty() && name[0] == '.') {
      // Skip .git, .context, Emacs .#* lockfiles and similar tool entries.
      if (it->is_directory(ec))
        it.disable_recursion_pending();
      continue;
    }
    if (it->is_directory(ec)) {
      continue;
    }
    if (it->path().extension() != ".asm")
      continue;
    ASSIGN_OR_RETURN(std::string text, ReadTextFile(it->path().string()));
    auto found = previous.find(it->path());
    ParsedFile parsed;
    if (found != previous.end() && found->second.text == text) {
      parsed = std::move(found->second);
    } else {
      const auto values = CollectAsmTile16Constants(text);
      parsed.ids.assign(values.begin(), values.end());
      parsed.text = std::move(text);
    }
    ids.insert(parsed.ids.begin(), parsed.ids.end());
    const size_t bytes =
        parsed.text.size() + parsed.ids.size() * sizeof(uint16_t);
    if (next.size() < 2048 && bytes <= remaining) {
      remaining -= bytes;
      next.emplace(it->path(), std::move(parsed));
    }
    if (files_scanned != nullptr) {
      ++*files_scanned;
    }
  }
  if (ec) {
    return absl::InternalError(
        absl::StrFormat("walking %s: %s", root, ec.message()));
  }
  previous = std::move(next);
  return ids;
}

absl::StatusOr<Tile16Users> LoadTile16AllocationRefs(
    const std::filesystem::path& root, int* files_scanned,
    int* constant_count) {
  ASSIGN_OR_RETURN(auto refs, DiscoverPinLedgers(root, true));
  ASSIGN_OR_RETURN(auto constants, CollectAsmTile16ConstantsFromDir(
                                       root.string(), files_scanned));
  if (constant_count)
    *constant_count = static_cast<int>(constants.size());
  for (uint16_t id : constants)
    refs[id].insert("project ASM constant");
  return refs;
}

absl::StatusOr<std::vector<uint16_t>> CollectFreeTile16Ids(
    Rom* rom, const Tile16Users& extra_refs,
    const std::optional<std::string>& asm_root, int limit,
    FreeTile16Stats* stats) {
  ASSIGN_OR_RETURN(Tile16Users refs, CollectOverlayStreamTile16Refs(*rom));
  const int stream_ids = static_cast<int>(refs.size());
  MergeUsers(extra_refs, &refs);
  zelda3::Overworld ow(rom);
  RETURN_IF_ERROR(ow.Load(rom));
  ASSIGN_OR_RETURN(const auto usage, CollectTileUsage(ow, TileUsageQuery{}));
  std::set<uint16_t> map_used;
  for (const auto& tile : usage.tiles) {
    if (tile.count > 0)
      map_used.insert(tile.tile_id);
  }
  int constant_count = 0;
  int asm_files = 0;
  if (asm_root.has_value() && !asm_root->empty()) {
    ASSIGN_OR_RETURN(
        const auto discovered_pins,
        LoadTile16AllocationRefs(*asm_root, &asm_files, &constant_count));
    MergeUsers(discovered_pins, &refs);
  }
  std::vector<uint16_t> free_ids;
  for (int id = 0; id < limit; ++id) {
    const auto t = static_cast<uint16_t>(id);
    if (map_used.count(t) || refs.count(t)) {
      continue;
    }
    free_ids.push_back(t);
  }
  if (stats != nullptr) {
    stats->screens_scanned = usage.screens_scanned;
    stats->map_used_ids = static_cast<int>(map_used.size());
    stats->stream_ids = stream_ids;
    stats->asm_files_scanned = asm_files;
    stats->asm_constant_ids = constant_count;
  }
  return free_ids;
}

}  // namespace overworld

namespace handlers {

namespace {

std::string Hex3(uint16_t id) {
  return absl::StrFormat("0x%03X", id);
}

}  // namespace

absl::Status OverworldTile16RefsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const bool want_free = parser.HasFlag("free");
  const auto overlay_asm = parser.GetString("overlay-asm");
  const auto asm_root = parser.GetString("asm-root");
  const auto pins_path = parser.GetString("pins");
  if (asm_root.has_value() && !want_free) {
    return absl::InvalidArgumentError("--asm-root only applies with --free");
  }

  ASSIGN_OR_RETURN(overworld::Tile16Users refs,
                   overworld::CollectOverlayStreamTile16Refs(*rom));
  const int stream_ids = static_cast<int>(refs.size());
  int asm_ids = 0;
  if (overlay_asm.has_value()) {
    ASSIGN_OR_RETURN(std::string text, overworld::ReadTextFile(*overlay_asm));
    overworld::Tile16Users asm_refs;
    overworld::AddOverlayAsmTile16Refs(
        text, std::filesystem::path(*overlay_asm).filename().string(),
        &asm_refs);
    asm_ids = static_cast<int>(asm_refs.size());
    for (auto& [id, users] : asm_refs)
      refs[id].merge(users);
  }

  formatter.AddField("overlay_maps_scanned", overworld::kOverlayStreamMapCount);
  formatter.AddField("stream_ids", stream_ids);
  if (overlay_asm.has_value()) {
    formatter.AddField("overlay_asm", *overlay_asm);
    formatter.AddField("asm_ids", asm_ids);
  }
  formatter.AddField("referenced_ids", static_cast<int>(refs.size()));

  if (!want_free) {
    formatter.BeginArray("references");
    for (const auto& [id, users] : refs) {
      formatter.BeginObject();
      formatter.AddField("tile16", Hex3(id));
      auto def = overworld::Tile16DefinitionHex(*rom, id);
      formatter.AddField("definition", def.ok() ? *def : std::string());
      formatter.BeginArray("users");
      for (const auto& user : users)
        formatter.AddArrayItem(user);
      formatter.EndArray();
      formatter.EndObject();
    }
    formatter.EndArray();
  } else {
    overworld::Tile16Users free_refs = refs;
    ASSIGN_OR_RETURN(const auto protected_ids,
                     overworld::ResolveTile16Protection(
                         *rom, project_, parser.GetString("project"), asm_root,
                         parser.GetStrings("pins")));
    for (const auto& [id, users] : protected_ids) {
      free_refs[id].insert(users.begin(), users.end());
    }
    overworld::FreeTile16Stats stats;
    ASSIGN_OR_RETURN(
        const auto free_ids,
        overworld::CollectFreeTile16Ids(
            rom, free_refs, asm_root, overworld::kExpandedTile16Count, &stats));
    formatter.AddField("screens_scanned", stats.screens_scanned);
    formatter.AddField("map_used_ids", stats.map_used_ids);
    if (asm_root.has_value()) {
      formatter.AddField("asm_root", *asm_root);
      formatter.AddField("asm_files_scanned", stats.asm_files_scanned);
      formatter.AddField("asm_constant_ids", stats.asm_constant_ids);
    }
    formatter.AddField("free_count", static_cast<int>(free_ids.size()));
    formatter.BeginArray("free");
    for (uint16_t id : free_ids)
      formatter.AddArrayItem(Hex3(id));
    formatter.EndArray();
  }

  absl::Status result = absl::OkStatus();
  if (pins_path.has_value()) {
    ASSIGN_OR_RETURN(std::string pins_text,
                     overworld::ReadTextFile(*pins_path));
    ASSIGN_OR_RETURN(auto report,
                     overworld::CompareTile16Pins(*rom, refs, pins_text));
    formatter.BeginObject("pins");
    formatter.AddField("path", *pins_path);
    formatter.AddField("pinned", report.pinned);
    formatter.AddField("matched", report.matched);
    formatter.BeginArray("changed");
    for (const auto& change : report.changed) {
      formatter.BeginObject();
      formatter.AddField("tile16", Hex3(change.id));
      formatter.AddField("pinned", change.pinned);
      formatter.AddField("current", change.current);
      formatter.AddField("users", absl::StrJoin(change.users, " "));
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.BeginArray("unpinned");
    for (uint16_t id : report.unpinned)
      formatter.AddArrayItem(Hex3(id));
    formatter.EndArray();
    formatter.EndObject();
    if (!report.changed.empty()) {
      result = absl::FailedPreconditionError(absl::StrFormat(
          "%d Tile16 IDs drawn by overlays changed definition; give new art "
          "free IDs (--free) or re-pin an intended change",
          report.changed.size()));
    }
  }
  return result;
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
