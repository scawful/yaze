#include "zelda3/dungeon/expanded_entity_catalog.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "core/hack_manifest.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/hex.h"
#include "util/json.h"
#include "util/macro.h"

namespace yaze::zelda3 {
namespace {

namespace fs = std::filesystem;

constexpr size_t kOosoHeaderBytes = 16;
constexpr size_t kOosoEntryBytes = 16;
constexpr size_t kOosdHeaderBytes = 16;
constexpr size_t kOosdEntryBytes = 32;
constexpr size_t kMaxExpandedObjectBytecodeBytes = 4096;
constexpr size_t kRoomGfxBufferBytes = 0x10000;
constexpr size_t kSnesVramCharsOffset = 0x4000;
constexpr size_t kSnesVramMinimumBytes = 0xC000;
constexpr uint16_t kMaxResidentCharId = 0x3FF;

uint16_t ReadLe16(std::span<const uint8_t> data, size_t offset) {
  return static_cast<uint16_t>(data[offset]) |
         (static_cast<uint16_t>(data[offset + 1]) << 8);
}

uint32_t ReadLe24(std::span<const uint8_t> data, size_t offset) {
  return static_cast<uint32_t>(data[offset]) |
         (static_cast<uint32_t>(data[offset + 1]) << 8) |
         (static_cast<uint32_t>(data[offset + 2]) << 16);
}

bool IsValidLoRomAddress(uint32_t snes_addr) {
  const uint8_t bank = static_cast<uint8_t>((snes_addr >> 16) & 0x7F);
  if (bank == 0x7E || bank == 0x7F) {
    return false;
  }
  return (snes_addr & 0x8000u) != 0;
}

absl::StatusOr<uint32_t> LoRomToBoundedPc(uint32_t snes_addr, size_t rom_size,
                                          size_t required_bytes,
                                          absl::string_view label) {
  if (!IsValidLoRomAddress(snes_addr)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s ($%06X) is not a valid LoROM address", label, snes_addr));
  }
  const uint32_t pc = SnesToPc(snes_addr);
  if (pc > rom_size || rom_size - pc < required_bytes) {
    return absl::OutOfRangeError(absl::StrFormat(
        "%s ($%06X -> PC 0x%X, +%zu bytes) exceeds ROM size 0x%zX", label,
        snes_addr, pc, required_bytes, rom_size));
  }
  return pc;
}

absl::StatusOr<size_t> ScanExpandedBytecode(std::span<const uint8_t> rom_bytes,
                                            uint32_t start_pc,
                                            std::vector<uint32_t>* addresses) {
  if (start_pc > rom_bytes.size()) {
    return absl::OutOfRangeError("Expanded bytecode starts outside ROM");
  }
  size_t cursor = start_pc;
  const size_t scan_limit =
      std::min(rom_bytes.size(), start_pc + kMaxExpandedObjectBytecodeBytes);
  bool found_terminator = false;
  while (cursor + 1 < scan_limit) {
    const uint16_t header = ReadLe16(rom_bytes, cursor);
    cursor += 2;
    if (header == 0) {
      found_terminator = true;
      break;
    }
    const uint16_t encoded_count = header & 0x001Fu;
    const size_t count = encoded_count == 0 ? 0x20 : encoded_count;
    if (cursor + count * 2 > scan_limit) {
      return absl::DataLossError(absl::StrFormat(
          "Expanded bytecode at PC $%06X truncated inside segment", start_pc));
    }
    if (addresses) {
      for (size_t i = 0; i < count; ++i)
        addresses->push_back(static_cast<uint32_t>(cursor + i * 2));
    }
    cursor += count * 2;
  }
  if (!found_terminator) {
    return absl::DataLossError(absl::StrFormat(
        "Expanded bytecode at PC $%06X missing terminator", start_pc));
  }

  return cursor;
}

absl::StatusOr<CustomObject> DecodeTerminatedCustomObjectFromRom(
    std::span<const uint8_t> rom_bytes, uint32_t snes_addr,
    absl::string_view label) {
  ASSIGN_OR_RETURN(const uint32_t start_pc,
                   LoRomToBoundedPc(snes_addr, rom_bytes.size(), 2, label));

  ASSIGN_OR_RETURN(const size_t cursor,
                   ScanExpandedBytecode(rom_bytes, start_pc, nullptr));
  std::vector<uint8_t> slice(rom_bytes.begin() + start_pc,
                             rom_bytes.begin() + cursor);
  return DecodeCustomObjectBinary(slice);
}

bool HasMagic(std::span<const uint8_t> data, size_t offset,
              std::string_view magic) {
  if (offset + magic.size() > data.size()) {
    return false;
  }
  for (size_t i = 0; i < magic.size(); ++i) {
    if (data[offset + i] != static_cast<uint8_t>(magic[i])) {
      return false;
    }
  }
  return true;
}

std::pair<int, int> ComputeTilemapBoundsTiles(const CustomObject& obj) {
  int max_x = -1;
  int max_y = -1;
  for (const auto& entry : obj.tiles) {
    if (entry.tile_data == 0) {
      continue;
    }
    max_x = std::max(max_x, entry.rel_x);
    max_y = std::max(max_y, entry.rel_y);
  }
  if (max_x < 0 || max_y < 0) {
    return {0, 0};
  }
  return {max_x + 1, max_y + 1};
}

bool IsLowercaseSha256Hex(std::string_view digest) {
  if (digest.size() != 64) {
    return false;
  }
  for (const unsigned char ch : digest) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool IsValidCharacterKey(std::string_view key, uint16_t* out_char) {
  if (key.size() != 3 || key[0] < '0' || key[0] > '3') {
    return false;
  }
  for (const unsigned char ch : key) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F'))) {
      return false;
    }
  }
  uint64_t parsed = 0;
  if (!util::ParseHexString(key, &parsed) || parsed > kMaxResidentCharId) {
    return false;
  }
  if (out_char != nullptr) {
    *out_char = static_cast<uint16_t>(parsed);
  }
  return true;
}

std::string FormatCharListHex(const std::vector<uint16_t>& chars) {
  return absl::StrJoin(chars, ", ", [](std::string* out, uint16_t ch) {
    absl::StrAppendFormat(out, "%03X", ch);
  });
}

#if defined(YAZE_WITH_JSON)

absl::StatusOr<std::string> ReadTextFile(const fs::path& path) {
  std::ifstream input(path);
  if (!input.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("Could not open file: %s", path.string()));
  }
  std::stringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

absl::StatusOr<CustomObject> LoadCustomObjectFile(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return absl::NotFoundError(absl::StrFormat(
        "Could not open custom object file: %s", path.string()));
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                             std::istreambuf_iterator<char>());
  if (input.bad()) {
    return absl::InternalError(absl::StrFormat(
        "Could not read custom object file: %s", path.string()));
  }
  return DecodeCustomObjectBinary(bytes);
}

absl::StatusOr<uint32_t> ParseJsonHexOrUint(const Json& val,
                                            absl::string_view field,
                                            uint32_t min_val,
                                            uint32_t max_val) {
  uint64_t parsed = 0;
  if (val.is_number_unsigned()) {
    parsed = val.get<uint64_t>();
  } else if (val.is_number_integer()) {
    const int64_t signed_val = val.get<int64_t>();
    if (signed_val < 0) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s must be non-negative", field));
    }
    parsed = static_cast<uint64_t>(signed_val);
  } else if (val.is_string()) {
    std::string raw = val.get<std::string>();
    const size_t colon = raw.find(':');
    if (colon != std::string::npos &&
        raw.find(':', colon + 1) == std::string::npos) {
      raw.erase(colon, 1);
    }
    if (!util::ParseHexString(raw, &parsed)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s contains invalid hex '%s'", field, raw));
    }
  } else {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an integer or hex string", field));
  }
  if (parsed < min_val || parsed > max_val) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s (%llu) out of range [%u, %u]", field,
        static_cast<unsigned long long>(parsed), min_val, max_val));
  }
  return static_cast<uint32_t>(parsed);
}

absl::StatusOr<int> ParseJsonSignedInt(const Json& val,
                                       absl::string_view field) {
  if (!val.is_number_integer() || val.is_boolean()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an integer", field));
  }
  const int64_t v = val.get<int64_t>();
  if (v < std::numeric_limits<int>::min() ||
      v > std::numeric_limits<int>::max()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s out of int range", field));
  }
  return static_cast<int>(v);
}

absl::StatusOr<DoorDirection> ParseDoorDirectionString(std::string_view face) {
  if (face == "N" || face == "n" || face == "north") {
    return DoorDirection::North;
  }
  if (face == "S" || face == "s" || face == "south") {
    return DoorDirection::South;
  }
  if (face == "W" || face == "w" || face == "west") {
    return DoorDirection::West;
  }
  if (face == "E" || face == "e" || face == "east") {
    return DoorDirection::East;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Unsupported door face '%s'", face));
}

absl::StatusOr<ExpandedObjectDrawKind> ParseDrawKind(const Json& val) {
  if (val.is_number_integer()) {
    ASSIGN_OR_RETURN(const uint32_t raw,
                     ParseJsonHexOrUint(val, "draw_kind", 0, 3));
    return static_cast<ExpandedObjectDrawKind>(raw);
  }
  if (!val.is_string()) {
    return absl::InvalidArgumentError("draw_kind must be a string or integer");
  }
  const std::string s = val.get<std::string>();
  if (s == "null")
    return ExpandedObjectDrawKind::kNull;
  if (s == "bytecode_tilemap")
    return ExpandedObjectDrawKind::kBytecodeTilemap;
  if (s == "oriented_variants")
    return ExpandedObjectDrawKind::kOrientedVariants;
  if (s == "parametric_routine") {
    return ExpandedObjectDrawKind::kParametricRoutine;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Unknown draw_kind '%s'", s));
}

absl::StatusOr<ExpandedObjectCollisionKind> ParseCollisionKind(
    const Json& val) {
  if (val.is_number_integer()) {
    ASSIGN_OR_RETURN(const uint32_t raw,
                     ParseJsonHexOrUint(val, "collision.kind", 0, 5));
    return static_cast<ExpandedObjectCollisionKind>(raw);
  }
  if (!val.is_string()) {
    return absl::InvalidArgumentError(
        "collision.kind must be a string or integer");
  }
  const std::string s = val.get<std::string>();
  if (s == "none")
    return ExpandedObjectCollisionKind::kNone;
  if (s == "uniform_rect")
    return ExpandedObjectCollisionKind::kUniformRect;
  if (s == "param_table_rect") {
    return ExpandedObjectCollisionKind::kParamTableRect;
  }
  if (s == "auto_cart_stop")
    return ExpandedObjectCollisionKind::kAutoCartStop;
  if (s == "custom_callback") {
    return ExpandedObjectCollisionKind::kCustomCallback;
  }
  if (s == "pattern_grid")
    return ExpandedObjectCollisionKind::kPatternGrid;
  return absl::InvalidArgumentError(
      absl::StrFormat("Unknown collision.kind '%s'", s));
}

absl::StatusOr<ExpandedResidentArtSpec> ParseResidentArtObject(
    const Json& obj) {
  if (!obj.is_object()) {
    return absl::InvalidArgumentError(
        "resident art spec must be a JSON object");
  }
  ExpandedResidentArtSpec spec;
  spec.format = obj.value("format", "");
  if (spec.format != kExpandedResidentArtFormatV1) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported resident art format '%s' (expected '%s')",
                        spec.format, kExpandedResidentArtFormatV1));
  }
  spec.material = obj.value("material", "");
  spec.logical_artwork = obj.value("logical_artwork", "");
  spec.state = obj.value("state", "");
  spec.facing = obj.value("facing", "");
  spec.source_hash = obj.value("source_hash", "");

  if (obj.contains("palette_ownership")) {
    const Json& po = obj["palette_ownership"];
    if (!po.is_object()) {
      return absl::InvalidArgumentError("palette_ownership must be an object");
    }
    if (po.contains("palette_row")) {
      ASSIGN_OR_RETURN(
          const uint32_t row,
          ParseJsonHexOrUint(po["palette_row"], "palette_ownership.palette_row",
                             0, 7));
      spec.palette_ownership.palette_row = static_cast<int>(row);
    }
    spec.palette_ownership.half = po.value("half", "");
    spec.palette_ownership.wall_kit = po.value("wall_kit", "");
    spec.palette_ownership.cgram_words_sha256 =
        po.value("cgram_words_sha256", "");
  }

  if (!obj.contains("sha256_by_character") ||
      !obj["sha256_by_character"].is_object() ||
      obj["sha256_by_character"].empty()) {
    return absl::InvalidArgumentError(
        "sha256_by_character must be a non-empty object");
  }
  for (const auto& [key, val] : obj["sha256_by_character"].items()) {
    uint16_t char_id = 0;
    if (!IsValidCharacterKey(key, &char_id)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid resident character ID key '%s' (expected "
                          "^[0-3][0-9A-F]{2}$)",
                          key));
    }
    if (!val.is_string() || !IsLowercaseSha256Hex(val.get<std::string>())) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid SHA-256 digest for character '%s'", key));
    }
    spec.sha256_by_character[char_id] = val.get<std::string>();
  }
  return spec;
}

absl::StatusOr<ExpandedResidentArtSpec> ResolveResidentArtField(
    const Json& field_val, const fs::path& project_root) {
  if (field_val.is_string()) {
    const fs::path rel(field_val.get<std::string>());
    const fs::path full = (rel.is_absolute() || project_root.empty())
                              ? rel
                              : (project_root / rel);
    ASSIGN_OR_RETURN(const std::string text, ReadTextFile(full));
    return ExpandedEntityCatalog::ParseResidentArtJsonString(text);
  }
  return ParseResidentArtObject(field_val);
}

absl::StatusOr<ExpandedPatternGrid> ParsePatternGridJson(
    const Json& collision) {
  if (!collision.contains("footprint_tiles") ||
      !collision["footprint_tiles"].is_array() ||
      collision["footprint_tiles"].size() != 2) {
    return absl::InvalidArgumentError(
        "pattern_grid collision requires footprint_tiles [width, height]");
  }
  ASSIGN_OR_RETURN(const uint32_t w,
                   ParseJsonHexOrUint(collision["footprint_tiles"][0],
                                      "collision.footprint_tiles[0]", 1, 64));
  ASSIGN_OR_RETURN(const uint32_t h,
                   ParseJsonHexOrUint(collision["footprint_tiles"][1],
                                      "collision.footprint_tiles[1]", 1, 64));

  ExpandedPatternGrid grid;
  grid.width_tiles = static_cast<uint8_t>(w);
  grid.height_tiles = static_cast<uint8_t>(h);
  if (collision.contains("preserve_sentinel")) {
    ASSIGN_OR_RETURN(
        const uint32_t sentinel,
        ParseJsonHexOrUint(collision["preserve_sentinel"],
                           "collision.preserve_sentinel", 0, 0xFF));
    grid.preserve_sentinel = static_cast<uint8_t>(sentinel);
  }
  if (!collision.contains("grid") || !collision["grid"].is_array()) {
    return absl::InvalidArgumentError("pattern_grid collision requires grid");
  }
  const Json& grid_json = collision["grid"];
  const size_t expected_cells = static_cast<size_t>(w) * h;
  grid.tiles.reserve(expected_cells);

  if (!grid_json.empty() && grid_json[0].is_array()) {
    if (grid_json.size() != h) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "pattern_grid row count %zu != height %u", grid_json.size(), h));
    }
    for (size_t row = 0; row < grid_json.size(); ++row) {
      if (!grid_json[row].is_array() || grid_json[row].size() != w) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "pattern_grid row %zu column count != width %u", row, w));
      }
      for (size_t col = 0; col < grid_json[row].size(); ++col) {
        ASSIGN_OR_RETURN(const uint32_t cell,
                         ParseJsonHexOrUint(grid_json[row][col],
                                            "collision.grid cell", 0, 0xFF));
        grid.tiles.push_back(static_cast<uint8_t>(cell));
      }
    }
  } else {
    if (grid_json.size() != expected_cells) {
      return absl::InvalidArgumentError(
          absl::StrFormat("pattern_grid cell count %zu != %zu",
                          grid_json.size(), expected_cells));
    }
    for (size_t i = 0; i < grid_json.size(); ++i) {
      ASSIGN_OR_RETURN(
          const uint32_t cell,
          ParseJsonHexOrUint(grid_json[i], "collision.grid cell", 0, 0xFF));
      grid.tiles.push_back(static_cast<uint8_t>(cell));
    }
  }
  return grid;
}

absl::StatusOr<ExpandedDoorComposition> ParseDoorCompositionJson(
    const Json& comp) {
  if (!comp.is_object()) {
    return absl::InvalidArgumentError("composition must be a JSON object");
  }
  ExpandedDoorComposition parsed;
  parsed.coordinate_unit = comp.value("coordinate_unit", "tile8");
  if (comp.contains("floor_word")) {
    ASSIGN_OR_RETURN(const uint32_t fw,
                     ParseJsonHexOrUint(comp["floor_word"],
                                        "composition.floor_word", 0, 0xFFFF));
    parsed.floor_word = static_cast<uint16_t>(fw);
  }
  if (!comp.contains("origin") || !comp["origin"].is_array() ||
      comp["origin"].size() != 2) {
    return absl::InvalidArgumentError("composition.origin [x, y] is required");
  }
  ASSIGN_OR_RETURN(
      parsed.origin_x,
      ParseJsonSignedInt(comp["origin"][0], "composition.origin[0]"));
  ASSIGN_OR_RETURN(
      parsed.origin_y,
      ParseJsonSignedInt(comp["origin"][1], "composition.origin[1]"));

  if (!comp.contains("size_tiles") || !comp["size_tiles"].is_array() ||
      comp["size_tiles"].size() != 2) {
    return absl::InvalidArgumentError(
        "composition.size_tiles [width, height] is required");
  }
  ASSIGN_OR_RETURN(const uint32_t w,
                   ParseJsonHexOrUint(comp["size_tiles"][0],
                                      "composition.size_tiles[0]", 1, 64));
  ASSIGN_OR_RETURN(const uint32_t h,
                   ParseJsonHexOrUint(comp["size_tiles"][1],
                                      "composition.size_tiles[1]", 1, 64));
  parsed.width_tiles = static_cast<int>(w);
  parsed.height_tiles = static_cast<int>(h);

  if (!comp.contains("supported_faces") ||
      !comp["supported_faces"].is_array() || comp["supported_faces"].empty()) {
    return absl::InvalidArgumentError(
        "composition.supported_faces must be a non-empty array");
  }
  for (const auto& face_val : comp["supported_faces"]) {
    if (!face_val.is_string()) {
      return absl::InvalidArgumentError(
          "composition.supported_faces elements must be strings");
    }
    ASSIGN_OR_RETURN(const DoorDirection dir,
                     ParseDoorDirectionString(face_val.get<std::string>()));
    if (!parsed.SupportsFace(dir)) {
      parsed.supported_faces.push_back(dir);
    }
  }

  if (comp.contains("inset_redraw_rect")) {
    const Json& rect = comp["inset_redraw_rect"];
    if (!rect.is_object() || !rect.contains("origin") ||
        !rect["origin"].is_array() || rect["origin"].size() != 2 ||
        !rect.contains("size") || !rect["size"].is_array() ||
        rect["size"].size() != 2) {
      return absl::InvalidArgumentError(
          "composition.inset_redraw_rect requires origin:[x,y] and size:[w,h]");
    }
    ExpandedTileRect inset;
    ASSIGN_OR_RETURN(
        inset.x, ParseJsonSignedInt(rect["origin"][0],
                                    "composition.inset_redraw_rect.origin[0]"));
    ASSIGN_OR_RETURN(
        inset.y, ParseJsonSignedInt(rect["origin"][1],
                                    "composition.inset_redraw_rect.origin[1]"));
    ASSIGN_OR_RETURN(
        const uint32_t iw,
        ParseJsonHexOrUint(rect["size"][0],
                           "composition.inset_redraw_rect.size[0]", 1, 64));
    ASSIGN_OR_RETURN(
        const uint32_t ih,
        ParseJsonHexOrUint(rect["size"][1],
                           "composition.inset_redraw_rect.size[1]", 1, 64));
    inset.width = static_cast<int>(iw);
    inset.height = static_cast<int>(ih);
    parsed.inset_redraw_rect = inset;
  }

  if (comp.contains("intermediate_leaf")) {
    const Json& leaf = comp["intermediate_leaf"];
    if (!leaf.is_object()) {
      return absl::InvalidArgumentError(
          "composition.intermediate_leaf must be an object");
    }
    for (const auto& [k, v] : leaf.items()) {
      ASSIGN_OR_RETURN(const DoorDirection dir, ParseDoorDirectionString(k));
      if (!v.is_string()) {
        return absl::InvalidArgumentError(
            "composition.intermediate_leaf values must be strings");
      }
      parsed.intermediate_leaf[static_cast<size_t>(dir)] = v.get<std::string>();
    }
  }

  if (comp.contains("sampled_floor")) {
    const Json& floor = comp["sampled_floor"];
    if (!floor.is_object()) {
      return absl::InvalidArgumentError(
          "composition.sampled_floor must be an object");
    }
    for (const auto& [k, v] : floor.items()) {
      ASSIGN_OR_RETURN(const DoorDirection dir, ParseDoorDirectionString(k));
      if (!v.is_array() || v.size() != 2) {
        return absl::InvalidArgumentError(
            "composition.sampled_floor values must be [dx, dy]");
      }
      ASSIGN_OR_RETURN(const int fx,
                       ParseJsonSignedInt(v[0], "sampled_floor[0]"));
      ASSIGN_OR_RETURN(const int fy,
                       ParseJsonSignedInt(v[1], "sampled_floor[1]"));
      parsed.sampled_floor[static_cast<size_t>(dir)] =
          std::pair<int, int>{fx, fy};
    }
  }

  if (comp.contains("walkable_sill_independent")) {
    if (!comp["walkable_sill_independent"].is_boolean()) {
      return absl::InvalidArgumentError(
          "composition.walkable_sill_independent must be boolean");
    }
    parsed.walkable_sill_independent =
        comp["walkable_sill_independent"].get<bool>();
  }

  return parsed;
}

#endif  // defined(YAZE_WITH_JSON)

}  // namespace

bool ExpandedDoorComposition::SupportsFace(DoorDirection dir) const {
  return std::find(supported_faces.begin(), supported_faces.end(), dir) !=
         supported_faces.end();
}

absl::Status ResidentArtVerificationResult::ToStatus() const {
  if (ok) {
    return absl::OkStatus();
  }
  return absl::FailedPreconditionError(
      diagnostic.empty() ? "Resident art verification failed" : diagnostic);
}

void ExpandedEntityCatalog::Clear() {
  has_objects_table_ = false;
  has_doors_table_ = false;
  objects_header_snes_ = 0;
  objects_table_flags_ = 0;
  doors_header_snes_ = 0;
  doors_table_flags_ = 0;
  doors_surround_policy_snes_ = 0;
  objects_.clear();
  doors_.clear();
}

bool RomHasExpandedObjectTable(std::span<const uint8_t> rom_bytes,
                               uint32_t header_snes) {
  auto header_pc =
      LoRomToBoundedPc(header_snes, rom_bytes.size(), 4, "OOSO header");
  return header_pc.ok() && HasMagic(rom_bytes, *header_pc, "OOSO");
}

namespace {

std::string_view TrimAsciiView(std::string_view text) {
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.front()))) {
    text.remove_prefix(1);
  }
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  return text;
}

bool IsHexDigits(std::string_view text) {
  if (text.empty()) {
    return false;
  }
  return std::all_of(text.begin(), text.end(), [](char c) {
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
  });
}

bool IsOosoHeaderSymbol(std::string_view symbol) {
  constexpr std::string_view kTarget = "OOSO_Header";
  if (symbol == kTarget) {
    return true;
  }
  if (symbol.size() <= kTarget.size() ||
      symbol.substr(symbol.size() - kTarget.size()) != kTarget) {
    return false;
  }
  const char sep = symbol[symbol.size() - kTarget.size() - 1];
  return sep == '_' || sep == '.' || sep == ':';
}

bool SymbolsFileDeclaresOosoHeader(const fs::path& symbols_path) {
  if (symbols_path.empty()) {
    return false;
  }
  std::error_code ec;
  if (!fs::is_regular_file(symbols_path, ec)) {
    return false;
  }
  std::ifstream input(symbols_path);
  if (!input.is_open()) {
    return false;
  }
  std::string line;
  while (std::getline(input, line)) {
    if (line.find("OOSO_Header") == std::string::npos) {
      continue;
    }
    std::string_view view(line);
    const size_t comment = view.find_first_of(";#");
    if (comment != std::string_view::npos) {
      view = view.substr(0, comment);
    }
    view = TrimAsciiView(view);
    if (view.empty()) {
      continue;
    }
    // Mesen .mlb format: SnesPrgRom:<hex_addr>:<symbol>[:comment]
    const size_t first_colon = view.find(':');
    if (first_colon != std::string_view::npos) {
      const std::string_view head = view.substr(0, first_colon);
      if (head == "SnesPrgRom" || head == "PrgRom" || head == "P") {
        const size_t second_colon = view.find(':', first_colon + 1);
        if (second_colon != std::string_view::npos) {
          const std::string_view addr =
              view.substr(first_colon + 1, second_colon - first_colon - 1);
          const size_t third_colon = view.find(':', second_colon + 1);
          const std::string_view sym =
              third_colon == std::string_view::npos
                  ? view.substr(second_colon + 1)
                  : view.substr(second_colon + 1,
                                third_colon - second_colon - 1);
          if (IsHexDigits(addr) && IsOosoHeaderSymbol(TrimAsciiView(sym))) {
            return true;
          }
        }
      }
    }
    // Asar/WLA .sym format: BB:AAAA SymbolName
    size_t ws = 0;
    while (ws < view.size() &&
           !std::isspace(static_cast<unsigned char>(view[ws]))) {
      ++ws;
    }
    if (ws > 0 && ws < view.size()) {
      const std::string_view addr = view.substr(0, ws);
      const size_t addr_colon = addr.find(':');
      if (addr_colon == 2 && addr.size() == 7 &&
          IsHexDigits(addr.substr(0, 2)) && IsHexDigits(addr.substr(3, 4))) {
        std::string_view rest = TrimAsciiView(view.substr(ws));
        size_t sym_end = 0;
        while (sym_end < rest.size() &&
               !std::isspace(static_cast<unsigned char>(rest[sym_end]))) {
          ++sym_end;
        }
        if (IsOosoHeaderSymbol(rest.substr(0, sym_end))) {
          return true;
        }
      }
    }
  }
  return false;
}

bool RomFileHasExpandedObjectTable(const fs::path& rom_path,
                                   uint32_t header_snes) {
  if (rom_path.empty() || !IsValidLoRomAddress(header_snes)) {
    return false;
  }
  std::error_code ec;
  if (!fs::is_regular_file(rom_path, ec)) {
    return false;
  }
  const uint64_t file_size = fs::file_size(rom_path, ec);
  if (ec) {
    return false;
  }
  const uint64_t smc_offset = (file_size % 0x8000u == 512u) ? 512u : 0u;
  const uint64_t header_pc = smc_offset + SnesToPc(header_snes);
  if (header_pc + 4 > file_size) {
    return false;
  }
  std::ifstream input(rom_path, std::ios::binary);
  if (!input.is_open()) {
    return false;
  }
  input.seekg(static_cast<std::streamoff>(header_pc));
  char magic[4] = {};
  if (!input.read(magic, sizeof(magic))) {
    return false;
  }
  return std::string_view(magic, sizeof(magic)) == "OOSO";
}

bool AsmFileDeclaresOosoHeader(const fs::path& asm_path) {
  if (asm_path.empty()) {
    return false;
  }
  std::error_code ec;
  if (!fs::is_regular_file(asm_path, ec)) {
    return false;
  }
  std::ifstream input(asm_path);
  if (!input.is_open()) {
    return false;
  }
  bool saw_label = false;
  bool saw_magic = false;
  std::string line;
  while (std::getline(input, line)) {
    std::string_view view(line);
    const size_t comment = view.find(';');
    if (comment != std::string_view::npos) {
      view = view.substr(0, comment);
    }
    view = TrimAsciiView(view);
    if (view.empty()) {
      continue;
    }
    const size_t colon = view.find(':');
    if (colon != std::string_view::npos) {
      const std::string_view label = TrimAsciiView(view.substr(0, colon));
      if (IsOosoHeaderSymbol(label)) {
        saw_label = true;
      }
    }
    if (view.find("\"OOSO\"") != std::string_view::npos) {
      saw_magic = true;
    }
    if (saw_label && saw_magic) {
      return true;
    }
  }
  return false;
}

bool EntryPointIncludesOosoHeader(const fs::path& asm_entry_point) {
  if (asm_entry_point.empty()) {
    return false;
  }
  if (AsmFileDeclaresOosoHeader(asm_entry_point)) {
    return true;
  }
  std::error_code ec;
  if (!fs::is_regular_file(asm_entry_point, ec)) {
    return false;
  }
  std::ifstream input(asm_entry_point);
  if (!input.is_open()) {
    return false;
  }
  const fs::path base_dir = asm_entry_point.parent_path();
  std::string line;
  while (std::getline(input, line)) {
    std::string_view view(line);
    const size_t comment = view.find(';');
    if (comment != std::string_view::npos) {
      view = view.substr(0, comment);
    }
    if (view.find("expanded_objects") == std::string_view::npos) {
      continue;
    }
    const size_t q1 = view.find('"');
    if (q1 == std::string_view::npos) {
      continue;
    }
    const size_t q2 = view.find('"', q1 + 1);
    if (q2 == std::string_view::npos || q2 <= q1 + 1) {
      continue;
    }
    const fs::path rel(view.substr(q1 + 1, q2 - q1 - 1));
    if (AsmFileDeclaresOosoHeader(base_dir / rel)) {
      return true;
    }
  }
  return false;
}

}  // namespace

bool ProjectBuildDeclaresExpandedObjectTable(
    const ExpandedObjectBuildSources& sources) {
  uint32_t header_snes = sources.header_snes;
  if (sources.manifest != nullptr && sources.manifest->loaded() &&
      sources.manifest->expanded_objects().has_value()) {
    const auto& section = *sources.manifest->expanded_objects();
    if (section.header_snes != 0) {
      header_snes = section.header_snes;
    }
    const bool magic_matches =
        section.header_magic.empty() || section.header_magic == "OOSO";
    const bool opcode_matches =
        !section.has_opcode || section.opcode == kExpandedObjectOpcode;
    if (magic_matches && opcode_matches) {
      return true;
    }
  }
  if (SymbolsFileDeclaresOosoHeader(sources.symbols_path)) {
    return true;
  }
  if (RomFileHasExpandedObjectTable(sources.output_rom_path, header_snes)) {
    return true;
  }
  if (!sources.code_folder.empty() &&
      AsmFileDeclaresOosoHeader(sources.code_folder / "Dungeons" / "Objects" /
                                "expanded_objects.asm")) {
    return true;
  }
  if (EntryPointIncludesOosoHeader(sources.asm_entry_point)) {
    return true;
  }
  return false;
}

absl::Status ExpandedEntityCatalog::DecodeOosoBinary(
    std::span<const uint8_t> rom_bytes, uint32_t header_snes, bool required) {
  auto header_pc_or = LoRomToBoundedPc(header_snes, rom_bytes.size(),
                                       kOosoHeaderBytes, "OOSO header");
  if (!header_pc_or.ok()) {
    return required ? header_pc_or.status() : absl::OkStatus();
  }
  const uint32_t header_pc = *header_pc_or;
  if (!HasMagic(rom_bytes, header_pc, "OOSO")) {
    if (required) {
      return absl::NotFoundError(
          absl::StrFormat("Missing OOSO header magic at $%06X", header_snes));
    }
    return absl::OkStatus();
  }

  const uint16_t version = ReadLe16(rom_bytes, header_pc + 4);
  if (version != 1) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported OOSO version %u", version));
  }
  const uint16_t entry_count = ReadLe16(rom_bytes, header_pc + 6);
  const uint16_t entry_stride = ReadLe16(rom_bytes, header_pc + 8);
  const uint16_t table_flags = ReadLe16(rom_bytes, header_pc + 10);
  const uint32_t table_snes = ReadLe24(rom_bytes, header_pc + 12);

  if (entry_stride != kOosoEntryBytes) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unsupported OOSO entry_stride %u (expected 16)", entry_stride));
  }
  if (entry_count > kMaxExpandedObjectId + 1) {
    return absl::InvalidArgumentError(
        absl::StrFormat("OOSO entry_count %u exceeds 4096", entry_count));
  }

  const size_t table_bytes = static_cast<size_t>(entry_count) * kOosoEntryBytes;
  uint32_t table_pc = 0;
  if (entry_count > 0) {
    ASSIGN_OR_RETURN(table_pc, LoRomToBoundedPc(table_snes, rom_bytes.size(),
                                                table_bytes, "OOSO entries"));
  }

  has_objects_table_ = true;
  objects_header_snes_ = header_snes;
  objects_table_flags_ = table_flags;

  for (uint16_t id = 0; id < entry_count; ++id) {
    const size_t pos = table_pc + static_cast<size_t>(id) * kOosoEntryBytes;
    const uint8_t raw_draw_kind = rom_bytes[pos + 0];
    const uint8_t entry_flags = rom_bytes[pos + 1];
    const uint8_t width_tiles = rom_bytes[pos + 2];
    const uint8_t height_tiles = rom_bytes[pos + 3];
    const uint8_t raw_collision_kind = rom_bytes[pos + 4];
    const uint8_t collision_arg = rom_bytes[pos + 5];
    const uint8_t variant_count = rom_bytes[pos + 6];
    const uint32_t payload_snes = ReadLe24(rom_bytes, pos + 8);
    const uint32_t aux_snes = ReadLe24(rom_bytes, pos + 11);
    const uint16_t legacy_alias = ReadLe16(rom_bytes, pos + 14);

    if (id == 0) {
      continue;
    }
    if (raw_draw_kind >
        static_cast<uint8_t>(ExpandedObjectDrawKind::kParametricRoutine)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "OOSO entry 0x%03X has unknown draw_kind %u", id, raw_draw_kind));
    }
    if (raw_collision_kind >
        static_cast<uint8_t>(ExpandedObjectCollisionKind::kPatternGrid)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("OOSO entry 0x%03X has unknown collision_kind %u", id,
                          raw_collision_kind));
    }

    ExpandedObjectDef def;
    def.id = id;
    def.slug = absl::StrFormat("expanded.%03X", id);
    def.display_name = absl::StrFormat("Expanded 0x%03X", id);
    def.draw_kind = static_cast<ExpandedObjectDrawKind>(raw_draw_kind);
    def.entry_flags = entry_flags;
    def.width_tiles = width_tiles;
    def.height_tiles = height_tiles;
    def.collision_kind =
        static_cast<ExpandedObjectCollisionKind>(raw_collision_kind);
    def.collision_arg = collision_arg;
    def.variant_count = variant_count;
    def.payload_snes = payload_snes;
    def.aux_snes = aux_snes;
    def.legacy_alias = legacy_alias;
    def.compiled_in_rom = true;

    if (def.draw_kind == ExpandedObjectDrawKind::kBytecodeTilemap) {
      ASSIGN_OR_RETURN(def.default_tilemap,
                       DecodeTerminatedCustomObjectFromRom(
                           rom_bytes, payload_snes,
                           absl::StrFormat("OOSO 0x%03X payload", id)));
      def.payload_pc = SnesToPc(payload_snes);
    } else if (def.draw_kind == ExpandedObjectDrawKind::kOrientedVariants) {
      if (variant_count == 0 || variant_count > 16) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "OOSO entry 0x%03X oriented variant_count %u must be in 1..16", id,
            variant_count));
      }
      ASSIGN_OR_RETURN(
          const uint32_t vtable_pc,
          LoRomToBoundedPc(payload_snes, rom_bytes.size(),
                           static_cast<size_t>(variant_count) * 4,
                           absl::StrFormat("OOSO 0x%03X variant table", id)));
      def.payload_pc = vtable_pc;
      def.variants.reserve(variant_count);
      for (uint8_t v = 0; v < variant_count; ++v) {
        const size_t vpos = vtable_pc + static_cast<size_t>(v) * 4;
        const uint32_t bc_snes = ReadLe24(rom_bytes, vpos);
        const uint8_t flip_mask = rom_bytes[vpos + 3];
        ExpandedObjectVariant variant;
        variant.bytecode_snes = bc_snes;
        variant.h_flip = (flip_mask & kExpandedFlagHFlip) != 0;
        variant.v_flip = (flip_mask & kExpandedFlagVFlip) != 0;
        if (bc_snes != 0) {
          ASSIGN_OR_RETURN(
              variant.decoded_tilemap,
              DecodeTerminatedCustomObjectFromRom(
                  rom_bytes, bc_snes,
                  absl::StrFormat("OOSO 0x%03X variant %u", id, v)));
          variant.bytecode_pc = SnesToPc(bc_snes);
        }
        def.variants.push_back(std::move(variant));
      }
    } else if (def.draw_kind == ExpandedObjectDrawKind::kParametricRoutine &&
               payload_snes != 0) {
      ASSIGN_OR_RETURN(
          def.payload_pc,
          LoRomToBoundedPc(payload_snes, rom_bytes.size(), 1,
                           absl::StrFormat("OOSO 0x%03X routine", id)));
    }

    if (def.collision_kind == ExpandedObjectCollisionKind::kPatternGrid) {
      if (aux_snes == 0) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "OOSO entry 0x%03X with collision_kind=5 requires non-zero aux_ptr",
            id));
      }
      ASSIGN_OR_RETURN(
          const uint32_t grid_pc,
          LoRomToBoundedPc(aux_snes, rom_bytes.size(), 2,
                           absl::StrFormat("OOSO 0x%03X pattern_grid", id)));
      const uint8_t gw = rom_bytes[grid_pc];
      const uint8_t gh = rom_bytes[grid_pc + 1];
      if (gw == 0 || gw > 64 || gh == 0 || gh > 64) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "OOSO entry 0x%03X pattern_grid dims %ux%u out of 1..64", id, gw,
            gh));
      }
      const size_t total_cells = static_cast<size_t>(gw) * gh;
      if (grid_pc + 2 + total_cells > rom_bytes.size()) {
        return absl::OutOfRangeError(absl::StrFormat(
            "OOSO entry 0x%03X pattern_grid cells exceed ROM size", id));
      }
      ExpandedPatternGrid grid;
      grid.width_tiles = gw;
      grid.height_tiles = gh;
      grid.snes_addr = aux_snes;
      grid.pc_addr = grid_pc;
      grid.tiles.assign(rom_bytes.begin() + grid_pc + 2,
                        rom_bytes.begin() + grid_pc + 2 + total_cells);
      def.aux_pc = grid_pc;
      def.pattern_grid = std::move(grid);
    } else if (aux_snes != 0 && IsValidLoRomAddress(aux_snes)) {
      const uint32_t pc = SnesToPc(aux_snes);
      if (pc < rom_bytes.size()) {
        def.aux_pc = pc;
      }
    }

    objects_[id] = std::move(def);
  }

  return absl::OkStatus();
}

absl::Status ExpandedEntityCatalog::DecodeOosdBinary(
    std::span<const uint8_t> rom_bytes, uint32_t header_snes, bool required) {
  auto header_pc_or = LoRomToBoundedPc(header_snes, rom_bytes.size(),
                                       kOosdHeaderBytes, "OOSD header");
  if (!header_pc_or.ok()) {
    return required ? header_pc_or.status() : absl::OkStatus();
  }
  const uint32_t header_pc = *header_pc_or;
  if (!HasMagic(rom_bytes, header_pc, "OOSD")) {
    if (required) {
      return absl::NotFoundError(
          absl::StrFormat("Missing OOSD header magic at $%06X", header_snes));
    }
    return absl::OkStatus();
  }

  const uint16_t version = ReadLe16(rom_bytes, header_pc + 4);
  if (version != 1) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported OOSD version %u", version));
  }
  const uint16_t entry_count = ReadLe16(rom_bytes, header_pc + 6);
  const uint16_t entry_stride = ReadLe16(rom_bytes, header_pc + 8);
  const uint16_t table_flags = ReadLe16(rom_bytes, header_pc + 10);
  const uint32_t surround_policy_snes = ReadLe24(rom_bytes, header_pc + 12);

  if (entry_stride != kOosdEntryBytes) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unsupported OOSD entry_stride %u (expected 32)", entry_stride));
  }
  constexpr uint16_t kMaxExpandedDoorEntries =
      kMaxExpandedDoorType - kMinExpandedDoorType + 1;
  if (entry_count > kMaxExpandedDoorEntries) {
    return absl::InvalidArgumentError(
        absl::StrFormat("OOSD entry_count %u exceeds max %u", entry_count,
                        kMaxExpandedDoorEntries));
  }

  const size_t entries_pc = header_pc + kOosdHeaderBytes;
  const size_t entries_bytes =
      static_cast<size_t>(entry_count) * kOosdEntryBytes;
  if (entries_pc > rom_bytes.size() ||
      rom_bytes.size() - entries_pc < entries_bytes) {
    return absl::OutOfRangeError("OOSD entries exceed ROM size");
  }

  has_doors_table_ = true;
  doors_header_snes_ = header_snes;
  doors_table_flags_ = table_flags;
  doors_surround_policy_snes_ = surround_policy_snes;

  const uint32_t header_bank_mask = header_snes & 0xFF0000u;

  for (uint16_t idx = 0; idx < entry_count; ++idx) {
    const size_t pos = entries_pc + static_cast<size_t>(idx) * kOosdEntryBytes;
    const uint8_t door_type = static_cast<uint8_t>(kMinExpandedDoorType + idx);
    ExpandedDoorDef def;
    def.door_type = door_type;
    def.index = static_cast<uint8_t>(idx);
    def.slug = absl::StrFormat("expanded_door.%02X", door_type);
    def.display_name = absl::StrFormat("Expanded Door 0x%02X", door_type);
    def.base_behavior = static_cast<DoorType>(rom_bytes[pos + 0]);
    def.flags = rom_bytes[pos + 1];
    def.collision_closed = rom_bytes[pos + 2];
    def.collision_open = rom_bytes[pos + 3];
    const uint8_t raw_cond = rom_bytes[pos + 4];
    if (raw_cond >
        static_cast<uint8_t>(ExpandedDoorOpenConditionKind::kCallbackTable)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("OOSD door 0x%02X has unknown open_cond_kind %u",
                          door_type, raw_cond));
    }
    def.open_cond_kind = static_cast<ExpandedDoorOpenConditionKind>(raw_cond);
    def.open_cond_mask = rom_bytes[pos + 5];
    def.open_cond_addr16 = ReadLe16(rom_bytes, pos + 6);
    def.compiled_in_rom = true;

    auto read_dir_tilemap =
        [&](size_t off_pos, int dir, std::array<uint16_t, 12>& words,
            bool& has_words, absl::string_view kind_name) -> absl::Status {
      const uint16_t bank_off = ReadLe16(rom_bytes, off_pos);
      if (bank_off == 0) {
        return absl::OkStatus();
      }
      if (bank_off < 0x8000u || (bank_off & 0x7FFFu) + 24u > 0x8000u) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "OOSD door 0x%02X %s dir %d offset $%04X out of LoROM bank window",
            door_type, kind_name, dir, bank_off));
      }
      const uint32_t snes = header_bank_mask | bank_off;
      ASSIGN_OR_RETURN(
          const uint32_t pc,
          LoRomToBoundedPc(snes, rom_bytes.size(), 24,
                           absl::StrFormat("OOSD 0x%02X %s[%d]", door_type,
                                           kind_name, dir)));
      for (int w = 0; w < 12; ++w) {
        words[w] = ReadLe16(rom_bytes, pc + static_cast<size_t>(w) * 2);
      }
      has_words = true;
      return absl::OkStatus();
    };

    for (int d = 0; d < 4; ++d) {
      const uint16_t closed_off =
          ReadLe16(rom_bytes, pos + 8 + static_cast<size_t>(d) * 2);
      const uint16_t open_off =
          ReadLe16(rom_bytes, pos + 16 + static_cast<size_t>(d) * 2);
      def.closed_gfx_off[d] = closed_off;
      def.open_gfx_off[d] = open_off;
      RETURN_IF_ERROR(read_dir_tilemap(pos + 8 + static_cast<size_t>(d) * 2, d,
                                       def.closed_tile_words[d],
                                       def.has_closed_tile_words[d], "closed"));
      RETURN_IF_ERROR(read_dir_tilemap(pos + 16 + static_cast<size_t>(d) * 2, d,
                                       def.open_tile_words[d],
                                       def.has_open_tile_words[d], "open"));
    }

    doors_[door_type] = std::move(def);
  }

  return absl::OkStatus();
}

absl::Status ExpandedEntityCatalog::LoadFromRomBytes(
    std::span<const uint8_t> rom_bytes, const core::HackManifest* manifest) {
  Clear();
  const bool has_obj_manifest = manifest != nullptr && manifest->loaded() &&
                                manifest->expanded_objects().has_value();
  const uint32_t obj_header_snes =
      has_obj_manifest ? manifest->expanded_objects()->header_snes
                       : kDefaultExpandedObjectsHeaderSnes;
  RETURN_IF_ERROR(DecodeOosoBinary(rom_bytes, obj_header_snes,
                                   /*required=*/has_obj_manifest));

  const bool has_door_manifest = manifest != nullptr && manifest->loaded() &&
                                 manifest->expanded_doors().has_value();
  const uint32_t door_header_snes =
      has_door_manifest ? manifest->expanded_doors()->header_snes
                        : kDefaultExpandedDoorsHeaderSnes;
  RETURN_IF_ERROR(DecodeOosdBinary(rom_bytes, door_header_snes,
                                   /*required=*/has_door_manifest));
  return absl::OkStatus();
}

absl::Status ExpandedEntityCatalog::LoadFromRom(
    const Rom& rom, const core::HackManifest* manifest) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  return LoadFromRomBytes(rom.vector(), manifest);
}

absl::Status ExpandedEntityCatalog::LoadObjectsJsonFromString(
    std::string_view json_content, const fs::path& project_root) {
#if !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError(
      "JSON support not enabled. Build with -DYAZE_WITH_JSON=ON");
#else
  Json root;
  try {
    root = Json::parse(json_content);
  } catch (const std::exception& exc) {
    return absl::InvalidArgumentError(
        absl::StrCat("Failed to parse expanded_objects JSON: ", exc.what()));
  }
  if (!root.is_object() || !root.contains("objects") ||
      !root["objects"].is_array()) {
    return absl::InvalidArgumentError(
        "expanded_objects JSON must contain an 'objects' array");
  }

  for (size_t i = 0; i < root["objects"].size(); ++i) {
    const Json& entry = root["objects"][i];
    if (!entry.is_object() || !entry.contains("id")) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "expanded_objects.objects[%zu] must be an object with 'id'", i));
    }
    ASSIGN_OR_RETURN(
        const uint32_t raw_id,
        ParseJsonHexOrUint(entry["id"], "objects[].id", kMinExpandedObjectId,
                           kMaxExpandedObjectId));
    const uint16_t id = static_cast<uint16_t>(raw_id);
    ExpandedObjectDef& def = objects_[id];
    def.id = id;
    def.has_json_overlay = true;
    if (entry.contains("slug") && entry["slug"].is_string()) {
      def.slug = entry["slug"].get<std::string>();
    } else if (def.slug.empty()) {
      def.slug = absl::StrFormat("expanded.%03X", id);
    }
    if (entry.contains("display_name") && entry["display_name"].is_string()) {
      def.display_name = entry["display_name"].get<std::string>();
    } else if (def.display_name.empty()) {
      def.display_name = def.slug;
    }
    if (entry.contains("category") && entry["category"].is_string()) {
      def.category = entry["category"].get<std::string>();
    }
    if (entry.contains("draw_kind") && !def.compiled_in_rom) {
      ASSIGN_OR_RETURN(def.draw_kind, ParseDrawKind(entry["draw_kind"]));
    } else if (entry.contains("draw_kind")) {
      ASSIGN_OR_RETURN(const auto json_draw_kind,
                       ParseDrawKind(entry["draw_kind"]));
      (void)json_draw_kind;
    }
    if (entry.contains("entry_flags") && !def.compiled_in_rom) {
      ASSIGN_OR_RETURN(
          const uint32_t ef,
          ParseJsonHexOrUint(entry["entry_flags"], "entry_flags", 0, 0xFF));
      def.entry_flags = static_cast<uint8_t>(ef);
    }
    if (entry.contains("width_tiles")) {
      ASSIGN_OR_RETURN(
          const uint32_t w,
          ParseJsonHexOrUint(entry["width_tiles"], "width_tiles", 0, 64));
      def.width_tiles = static_cast<uint8_t>(w);
    }
    if (entry.contains("height_tiles")) {
      ASSIGN_OR_RETURN(
          const uint32_t h,
          ParseJsonHexOrUint(entry["height_tiles"], "height_tiles", 0, 64));
      def.height_tiles = static_cast<uint8_t>(h);
    }
    if (entry.contains("default_param")) {
      ASSIGN_OR_RETURN(
          const uint32_t dp,
          ParseJsonHexOrUint(entry["default_param"], "default_param", 0, 15));
      def.default_param = static_cast<uint8_t>(dp);
    }
    if (entry.contains("param_schema") && entry["param_schema"].is_object()) {
      const Json& ps = entry["param_schema"];
      def.param_schema_kind = ps.value("kind", "");
      if (ps.contains("values") && ps["values"].is_array()) {
        def.param_options.clear();
        for (const auto& pv : ps["values"]) {
          if (!pv.is_object() || !pv.contains("value")) {
            return absl::InvalidArgumentError(
                "param_schema.values[] must be an object with 'value'");
          }
          ASSIGN_OR_RETURN(
              const uint32_t v,
              ParseJsonHexOrUint(pv["value"], "param_schema.values[].value", 0,
                                 15));
          ExpandedParamOption opt;
          opt.value = static_cast<uint8_t>(v);
          opt.name = pv.value("name", "");
          opt.label = pv.value("label", opt.name);
          opt.collision_tile = pv.value("collision_tile", "");
          def.param_options.push_back(std::move(opt));
        }
      }
    }

    if (entry.contains("assets") && entry["assets"].is_object()) {
      const Json& assets = entry["assets"];
      if (assets.contains("default") && assets["default"].is_string() &&
          !def.default_tilemap.has_value() && !project_root.empty()) {
        const fs::path asset_path =
            project_root / assets["default"].get<std::string>();
        if (fs::exists(asset_path)) {
          auto obj_or = LoadCustomObjectFile(asset_path);
          if (obj_or.ok()) {
            def.default_tilemap = std::move(*obj_or);
          }
        }
      }
      if (assets.contains("variants") && assets["variants"].is_object() &&
          !def.compiled_in_rom) {
        const Json& variants_json = assets["variants"];
        auto apply_variant = [&](size_t idx, const std::string& name,
                                 const Json& vspec) {
          if (def.variants.size() <= idx) {
            def.variants.resize(idx + 1);
          }
          ExpandedObjectVariant& dst = def.variants[idx];
          dst.name = name;
          if (vspec.is_string()) {
            dst.asset_path = vspec.get<std::string>();
          } else if (vspec.is_object()) {
            dst.asset_path = vspec.value("file", "");
            dst.h_flip = vspec.value("h_flip", false);
            dst.v_flip = vspec.value("v_flip", false);
          }
          if (!dst.asset_path.empty() && !project_root.empty() &&
              dst.decoded_tilemap.IsEmpty()) {
            const fs::path full = project_root / dst.asset_path;
            if (fs::exists(full)) {
              auto obj_or = LoadCustomObjectFile(full);
              if (obj_or.ok()) {
                dst.decoded_tilemap = std::move(*obj_or);
              }
            }
          }
        };
        if (!def.param_options.empty()) {
          for (const auto& opt : def.param_options) {
            if (variants_json.contains(opt.name)) {
              apply_variant(opt.value, opt.name, variants_json[opt.name]);
            }
          }
        } else {
          size_t idx = 0;
          for (const auto& [k, v] : variants_json.items()) {
            apply_variant(idx++, k, v);
          }
        }
      }
    }

    if (entry.contains("collision") && entry["collision"].is_object()) {
      const Json& col = entry["collision"];
      if (col.contains("kind")) {
        ASSIGN_OR_RETURN(const auto ckind, ParseCollisionKind(col["kind"]));
        if (!def.compiled_in_rom) {
          def.collision_kind = ckind;
        }
        if (ckind == ExpandedObjectCollisionKind::kPatternGrid &&
            !def.pattern_grid.has_value() && col.contains("grid")) {
          ASSIGN_OR_RETURN(def.pattern_grid, ParsePatternGridJson(col));
        }
      }
      if (col.contains("base_tile") && !def.compiled_in_rom) {
        ASSIGN_OR_RETURN(const uint32_t bt,
                         ParseJsonHexOrUint(col["base_tile"],
                                            "collision.base_tile", 0, 0xFF));
        def.collision_arg = static_cast<uint8_t>(bt);
      }
    }

    if (entry.contains("tileset_hint") && entry["tileset_hint"].is_object()) {
      const Json& hint = entry["tileset_hint"];
      if (hint.contains("wall_kits") && hint["wall_kits"].is_array()) {
        def.tileset_hint.wall_kits.clear();
        for (const auto& wk : hint["wall_kits"]) {
          if (!wk.is_string()) {
            return absl::InvalidArgumentError(
                "tileset_hint.wall_kits entries must be strings");
          }
          def.tileset_hint.wall_kits.push_back(wk.get<std::string>());
        }
      }
      if (hint.contains("tile_ids") && hint["tile_ids"].is_array()) {
        def.tileset_hint.tile_ids.clear();
        for (const auto& tid : hint["tile_ids"]) {
          ASSIGN_OR_RETURN(
              const uint32_t parsed_tid,
              ParseJsonHexOrUint(tid, "tileset_hint.tile_ids[]", 0, 0x3FF));
          def.tileset_hint.tile_ids.push_back(
              static_cast<uint16_t>(parsed_tid));
        }
      }
      if (hint.contains("palette_row")) {
        ASSIGN_OR_RETURN(const uint32_t row,
                         ParseJsonHexOrUint(hint["palette_row"],
                                            "tileset_hint.palette_row", 0, 7));
        def.tileset_hint.palette_row = static_cast<int>(row);
      }
      if (hint.contains("resident_fingerprints")) {
        ASSIGN_OR_RETURN(def.tileset_hint.resident_fingerprints,
                         ResolveResidentArtField(hint["resident_fingerprints"],
                                                 project_root));
      }
    }

    if (entry.contains("resident_fingerprints")) {
      ASSIGN_OR_RETURN(def.resident_fingerprints,
                       ResolveResidentArtField(entry["resident_fingerprints"],
                                               project_root));
    }

    if (entry.contains("tags") && entry["tags"].is_array()) {
      def.tags.clear();
      for (const auto& tag : entry["tags"]) {
        if (!tag.is_string()) {
          return absl::InvalidArgumentError("tags entries must be strings");
        }
        def.tags.push_back(tag.get<std::string>());
      }
    }
  }

  return absl::OkStatus();
#endif
}

absl::Status ExpandedEntityCatalog::LoadObjectsJsonFromFile(
    const fs::path& json_path, const fs::path& project_root) {
#if !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError(
      "JSON support not enabled. Build with -DYAZE_WITH_JSON=ON");
#else
  ASSIGN_OR_RETURN(const std::string content, ReadTextFile(json_path));
  return LoadObjectsJsonFromString(content, project_root);
#endif
}

absl::Status ExpandedEntityCatalog::LoadDoorsJsonFromString(
    std::string_view json_content, const fs::path& project_root) {
#if !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError(
      "JSON support not enabled. Build with -DYAZE_WITH_JSON=ON");
#else
  Json root;
  try {
    root = Json::parse(json_content);
  } catch (const std::exception& exc) {
    return absl::InvalidArgumentError(
        absl::StrCat("Failed to parse expanded_doors JSON: ", exc.what()));
  }
  if (!root.is_object()) {
    return absl::InvalidArgumentError("expanded_doors JSON must be an object");
  }
  const Json* doors_array = nullptr;
  if (root.contains("doors") && root["doors"].is_array()) {
    doors_array = &root["doors"];
  } else if (root.contains("expanded_doors") &&
             root["expanded_doors"].is_array()) {
    doors_array = &root["expanded_doors"];
  } else {
    return absl::InvalidArgumentError(
        "expanded_doors JSON must contain a 'doors' array");
  }

  for (size_t i = 0; i < doors_array->size(); ++i) {
    const Json& entry = (*doors_array)[i];
    if (!entry.is_object()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("expanded_doors[%zu] must be an object", i));
    }
    const Json* type_val = nullptr;
    if (entry.contains("door_type")) {
      type_val = &entry["door_type"];
    } else if (entry.contains("id")) {
      type_val = &entry["id"];
    } else if (entry.contains("byte")) {
      type_val = &entry["byte"];
    } else {
      return absl::InvalidArgumentError(
          absl::StrFormat("expanded_doors[%zu] missing door_type/id", i));
    }
    ASSIGN_OR_RETURN(
        const uint32_t raw_type,
        ParseJsonHexOrUint(*type_val, "doors[].door_type", kMinExpandedDoorType,
                           kMaxExpandedDoorType));
    const uint8_t door_type = static_cast<uint8_t>(raw_type);
    ExpandedDoorDef& def = doors_[door_type];
    def.door_type = door_type;
    def.index = static_cast<uint8_t>(door_type - kMinExpandedDoorType);
    def.has_json_overlay = true;

    if (entry.contains("slug") && entry["slug"].is_string()) {
      def.slug = entry["slug"].get<std::string>();
    } else if (def.slug.empty()) {
      def.slug = absl::StrFormat("expanded_door.%02X", door_type);
    }
    if (entry.contains("display_name") && entry["display_name"].is_string()) {
      def.display_name = entry["display_name"].get<std::string>();
    } else if (def.display_name.empty()) {
      def.display_name = def.slug;
    }
    if (entry.contains("base_behavior") && !def.compiled_in_rom) {
      ASSIGN_OR_RETURN(const uint32_t bb,
                       ParseJsonHexOrUint(entry["base_behavior"],
                                          "doors[].base_behavior", 0, 0x7E));
      def.base_behavior = static_cast<DoorType>(bb);
    }
    if (entry.contains("flags") && !def.compiled_in_rom &&
        (entry["flags"].is_number_integer() || entry["flags"].is_string())) {
      ASSIGN_OR_RETURN(
          const uint32_t fl,
          ParseJsonHexOrUint(entry["flags"], "doors[].flags", 0, 0xFF));
      def.flags = static_cast<uint8_t>(fl);
    }
    if (entry.contains("collision_closed") && !def.compiled_in_rom) {
      ASSIGN_OR_RETURN(const uint32_t cc,
                       ParseJsonHexOrUint(entry["collision_closed"],
                                          "doors[].collision_closed", 0, 0xFF));
      def.collision_closed = static_cast<uint8_t>(cc);
    }
    if (entry.contains("collision_open") && !def.compiled_in_rom) {
      ASSIGN_OR_RETURN(const uint32_t co,
                       ParseJsonHexOrUint(entry["collision_open"],
                                          "doors[].collision_open", 0, 0xFF));
      def.collision_open = static_cast<uint8_t>(co);
    }
    if (entry.contains("composition")) {
      ASSIGN_OR_RETURN(def.composition,
                       ParseDoorCompositionJson(entry["composition"]));
    }
    if (entry.contains("resident_fingerprints")) {
      ASSIGN_OR_RETURN(def.resident_fingerprints,
                       ResolveResidentArtField(entry["resident_fingerprints"],
                                               project_root));
    }
  }

  return absl::OkStatus();
#endif
}

absl::Status ExpandedEntityCatalog::LoadDoorsJsonFromFile(
    const fs::path& json_path, const fs::path& project_root) {
#if !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError(
      "JSON support not enabled. Build with -DYAZE_WITH_JSON=ON");
#else
  ASSIGN_OR_RETURN(const std::string content, ReadTextFile(json_path));
  return LoadDoorsJsonFromString(content, project_root);
#endif
}

namespace {
absl::Status LoadVerifiedCatalogOverlays(ExpandedEntityCatalog& catalog,
                                         const core::HackManifest* manifest,
                                         const fs::path& project_root,
                                         bool bound_code = false) {
  if (manifest != nullptr && manifest->loaded() && !project_root.empty()) {
    if (manifest->expanded_objects().has_value()) {
      const auto& section = *manifest->expanded_objects();
      const fs::path json_path =
          project_root / (bound_code
                              ? fs::path("Data/dungeons/expanded_objects.json")
                              : fs::path(section.catalog_path));
      ASSIGN_OR_RETURN(const std::string actual_sha,
                       core::ComputeSourceArtifactFileSha256(json_path));
      if (actual_sha != section.catalog_sha256) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "expanded_objects.catalog_sha256 mismatch for '%s' (expected %s, "
            "got %s)",
            section.catalog_path, section.catalog_sha256, actual_sha));
      }
      RETURN_IF_ERROR(catalog.LoadObjectsJsonFromFile(json_path, project_root));
    }
    if (manifest->expanded_doors().has_value()) {
      const auto& section = *manifest->expanded_doors();
      const fs::path json_path =
          project_root / (bound_code
                              ? fs::path("Data/dungeons/expanded_doors.json")
                              : fs::path(section.catalog_path));
      ASSIGN_OR_RETURN(const std::string actual_sha,
                       core::ComputeSourceArtifactFileSha256(json_path));
      if (actual_sha != section.catalog_sha256) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "expanded_doors.catalog_sha256 mismatch for '%s' (expected %s, "
            "got %s)",
            section.catalog_path, section.catalog_sha256, actual_sha));
      }
      RETURN_IF_ERROR(catalog.LoadDoorsJsonFromFile(json_path, project_root));
    }
  }

  return absl::OkStatus();
}
}  // namespace

absl::StatusOr<ExpandedEntityCatalog>
ExpandedEntityCatalog::LoadFromRomAndManifest(
    const Rom& rom, const core::HackManifest* manifest,
    const fs::path& project_root) {
  ExpandedEntityCatalog catalog;
  RETURN_IF_ERROR(catalog.LoadFromRom(rom, manifest));

  RETURN_IF_ERROR(LoadVerifiedCatalogOverlays(catalog, manifest, project_root));
  return catalog;
}

absl::StatusOr<std::optional<ExpandedEntityCatalog>>
ExpandedEntityCatalog::LoadFromCodeFolder(const fs::path& code_folder) {
  if (code_folder.empty()) {
    return std::nullopt;
  }
  std::error_code ec;
  const fs::path objects_path =
      code_folder / "Data" / "dungeons" / "expanded_objects.json";
  const fs::path doors_path =
      code_folder / "Data" / "dungeons" / "expanded_doors.json";
  const bool has_objects = fs::is_regular_file(objects_path, ec);
  ec.clear();
  const bool has_doors = fs::is_regular_file(doors_path, ec);
  if (!has_objects && !has_doors) {
    return std::nullopt;
  }

  ExpandedEntityCatalog catalog;
  if (has_objects) {
    RETURN_IF_ERROR(catalog.LoadObjectsJsonFromFile(objects_path, code_folder));
  }
  if (has_doors) {
    RETURN_IF_ERROR(catalog.LoadDoorsJsonFromFile(doors_path, code_folder));
  }
  return catalog;
}

absl::StatusOr<ExpandedEntityCatalog>
ExpandedEntityCatalog::LoadFromRomWithProjectFallback(
    const Rom& rom, const core::HackManifest* manifest,
    const fs::path& manifest_root, const fs::path& code_folder) {
  absl::StatusOr<ExpandedEntityCatalog> loaded =
      absl::FailedPreconditionError("manifest overlay unavailable");
  if (manifest != nullptr && manifest->loaded() && !manifest_root.empty()) {
    loaded = LoadFromRomAndManifest(rom, manifest, manifest_root);
  }
  if (!loaded.ok()) {
    ExpandedEntityCatalog source;
    auto status = source.LoadFromRom(rom, manifest);
    // The transferable project may name a bundle-relative catalog and bind
    // its actual assets through code_folder. Check that copy's declared digest.
    if (absl::IsNotFound(status) && manifest && !code_folder.empty()) {
      const auto& objects = manifest->expanded_objects();
      const auto& doors = manifest->expanded_doors();
      RETURN_IF_ERROR(source.DecodeOosoBinary(
          rom.vector(),
          objects ? objects->header_snes : kDefaultExpandedObjectsHeaderSnes,
          false));
      RETURN_IF_ERROR(source.DecodeOosdBinary(
          rom.vector(),
          doors ? doors->header_snes : kDefaultExpandedDoorsHeaderSnes, false));
      RETURN_IF_ERROR(
          LoadVerifiedCatalogOverlays(source, manifest, code_folder, true));
    } else {
      RETURN_IF_ERROR(status);
    }
    loaded = std::move(source);
  }

  if (!code_folder.empty()) {
    std::error_code ec;
    if (!loaded->has_objects_table() && loaded->objects().empty()) {
      const fs::path objects_path =
          code_folder / "Data" / "dungeons" / "expanded_objects.json";
      if (fs::is_regular_file(objects_path, ec)) {
        RETURN_IF_ERROR(
            loaded->LoadObjectsJsonFromFile(objects_path, code_folder));
      }
    }
    ec.clear();
    if (!loaded->has_doors_table() && loaded->doors().empty()) {
      const fs::path doors_path =
          code_folder / "Data" / "dungeons" / "expanded_doors.json";
      if (fs::is_regular_file(doors_path, ec)) {
        RETURN_IF_ERROR(loaded->LoadDoorsJsonFromFile(doors_path, code_folder));
      }
    }
  }

  return loaded;
}

const ExpandedObjectDef* ExpandedEntityCatalog::FindObject(
    uint16_t expanded_id) const {
  auto it = objects_.find(expanded_id);
  return it != objects_.end() ? &it->second : nullptr;
}

const ExpandedObjectDef* ExpandedEntityCatalog::FindObjectBySlug(
    std::string_view slug) const {
  for (const auto& [id, def] : objects_) {
    if (def.slug == slug) {
      return &def;
    }
  }
  return nullptr;
}

const ExpandedDoorDef* ExpandedEntityCatalog::FindDoor(
    uint8_t door_type) const {
  auto it = doors_.find(door_type);
  return it != doors_.end() ? &it->second : nullptr;
}

const ExpandedDoorDef* ExpandedEntityCatalog::FindDoorBySlug(
    std::string_view slug) const {
  for (const auto& [type, def] : doors_) {
    if (def.slug == slug) {
      return &def;
    }
  }
  return nullptr;
}

bool ExpandedEntityCatalog::IsObjectResizable(uint16_t expanded_id) const {
  const auto* def = FindObject(expanded_id);
  return def != nullptr && def->param_schema_kind == "length";
}

std::pair<int, int> ExpandedEntityCatalog::ResolveObjectDimensionsTiles(
    uint16_t expanded_id, uint8_t param) const {
  const auto* def = FindObject(expanded_id);
  if (def == nullptr) {
    return {2, 2};
  }
  if (def->width_tiles > 0 && def->height_tiles > 0) {
    return {def->width_tiles, def->height_tiles};
  }
  auto resolved = ResolveObjectForDraw(expanded_id, param);
  if (resolved.ok() && resolved->width_tiles > 0 &&
      resolved->height_tiles > 0) {
    return {resolved->width_tiles, resolved->height_tiles};
  }
  return {2, 2};
}

absl::StatusOr<std::string> FindExpandedObjectAsset(
    std::string_view catalog_json, const ResolvedExpandedObjectDraw& draw,
    uint8_t param) {
#if !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError(
      "Expanded object assets require JSON support");
#else
  if (!draw.def)
    return absl::InvalidArgumentError("Missing expanded definition");
  try {
    const auto catalog = Json::parse(catalog_json);
    for (const auto& entry : catalog.at("objects")) {
      ASSIGN_OR_RETURN(
          const auto id,
          ParseJsonHexOrUint(entry.at("id"), "objects[].id",
                             kMinExpandedObjectId, kMaxExpandedObjectId));
      if (id != draw.def->id)
        continue;
      const auto& assets = entry.at("assets");
      if (draw.def->draw_kind == ExpandedObjectDrawKind::kBytecodeTilemap)
        return assets.at("default").get<std::string>();
      if (draw.def->draw_kind != ExpandedObjectDrawKind::kOrientedVariants)
        return absl::FailedPreconditionError(
            "Expanded draw routine owns its tiles");

      const size_t index = param < draw.def->variants.size() ? param : 0;
      const auto& variants = assets.at("variants");
      auto selected = variants.end();
      if (entry.contains("param_schema") &&
          entry.at("param_schema").contains("values")) {
        for (const auto& option : entry.at("param_schema").at("values")) {
          ASSIGN_OR_RETURN(
              const auto value,
              ParseJsonHexOrUint(option.at("value"),
                                 "param_schema.values[].value", 0, 15));
          if (value == index) {
            selected = variants.find(option.at("name").get<std::string>());
            break;
          }
        }
      } else if (index < variants.size()) {
        selected = std::next(variants.begin(), index);
      }
      if (selected == variants.end())
        return absl::NotFoundError("No source asset for selected variant");
      return (selected->is_string() ? *selected : selected->at("file"))
          .get<std::string>();
    }
    return absl::NotFoundError("Expanded definition has no project source");
  } catch (const std::exception& e) {
    return absl::DataLossError(
        absl::StrFormat("Invalid expanded object catalog: %s", e.what()));
  }
#endif
}

absl::StatusOr<std::vector<CustomObject*>>
ExpandedEntityCatalog::FindProjectAssetTilemaps(std::string_view catalog_json,
                                                std::string_view filename) {
#if !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError(
      "Expanded object assets require JSON support");
#else
  std::vector<CustomObject*> owners;
  const auto catalog = Json::parse(catalog_json, nullptr, false);
  if (catalog.is_discarded() || !catalog.contains("objects"))
    return absl::DataLossError("Invalid expanded object catalog");
  for (const auto& entry : catalog.at("objects")) {
    ASSIGN_OR_RETURN(auto id, ParseJsonHexOrUint(entry.at("id"), "objects[].id",
                                                 kMinExpandedObjectId,
                                                 kMaxExpandedObjectId));
    auto it = objects_.find(id);
    if (it == objects_.end() || it->second.compiled_in_rom)
      continue;
    auto& def = it->second;
    if (def.default_tilemap && entry.contains("assets") &&
        entry.at("assets").value("default", std::string{}) == filename)
      owners.push_back(&*def.default_tilemap);
    for (auto& variant : def.variants)
      if (variant.asset_path == filename)
        owners.push_back(&variant.decoded_tilemap);
  }
  if (owners.empty())
    return absl::NotFoundError("No tilemap uses the project binary");
  return owners;
#endif
}

uint32_t ResolvedExpandedObjectDraw::BytecodePc(uint8_t param) const {
  if (!def || !def->compiled_in_rom)
    return 0;
  if (def->draw_kind == ExpandedObjectDrawKind::kOrientedVariants &&
      !def->variants.empty()) {
    const auto& variant =
        def->variants[param < def->variants.size() ? param : 0];
    if (tilemap == &variant.decoded_tilemap)
      return variant.bytecode_pc;
  }
  return def->draw_kind == ExpandedObjectDrawKind::kBytecodeTilemap
             ? def->payload_pc
             : 0;
}

absl::StatusOr<std::vector<uint32_t>> ExpandedBytecodeWordAddresses(
    std::span<const uint8_t> bytes, uint32_t start_pc) {
  std::vector<uint32_t> addresses;
  RETURN_IF_ERROR(ScanExpandedBytecode(bytes, start_pc, &addresses).status());
  return addresses;
}

absl::StatusOr<ResolvedExpandedObjectDraw>
ExpandedEntityCatalog::ResolveObjectForDraw(uint16_t expanded_id,
                                            uint8_t param) const {
  const auto* def = FindObject(expanded_id);
  if (def == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("Unknown expanded object ID 0x%03X", expanded_id));
  }

  ResolvedExpandedObjectDraw resolved;
  resolved.def = def;

  if (def->draw_kind == ExpandedObjectDrawKind::kOrientedVariants &&
      !def->variants.empty()) {
    const size_t idx =
        param < def->variants.size() ? static_cast<size_t>(param) : 0u;
    const ExpandedObjectVariant& variant = def->variants[idx];
    resolved.variant_h_flip = variant.h_flip;
    resolved.variant_v_flip = variant.v_flip;
    if (!variant.decoded_tilemap.IsEmpty()) {
      resolved.tilemap = &variant.decoded_tilemap;
    }
  }
  if (resolved.tilemap == nullptr && def->default_tilemap.has_value() &&
      !def->default_tilemap->IsEmpty()) {
    resolved.tilemap = &(*def->default_tilemap);
  }
  if (resolved.tilemap == nullptr) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Expanded object 0x%03X (%s) has no compiled tilemap",
                        expanded_id, def->slug));
  }

  const auto [computed_w, computed_h] =
      ComputeTilemapBoundsTiles(*resolved.tilemap);
  resolved.width_tiles =
      def->width_tiles > 0 ? static_cast<int>(def->width_tiles) : computed_w;
  resolved.height_tiles =
      def->height_tiles > 0 ? static_cast<int>(def->height_tiles) : computed_h;
  return resolved;
}

absl::Status ExpandedEntityCatalog::ValidateDoorFace(uint8_t door_type,
                                                     DoorDirection dir) const {
  const auto* def = FindDoor(door_type);
  if (def == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("Unknown expanded door type 0x%02X", door_type));
  }
  if (def->composition.has_value() && !def->composition->SupportsFace(dir)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Expanded door 0x%02X (%s) does not support %s face",
                        door_type, def->slug, GetDoorDirectionName(dir)));
  }
  return absl::OkStatus();
}

absl::StatusOr<ExpandedResidentArtSpec>
ExpandedEntityCatalog::ParseResidentArtJsonString(
    std::string_view json_content) {
#if !defined(YAZE_WITH_JSON)
  return absl::UnimplementedError(
      "JSON support not enabled. Build with -DYAZE_WITH_JSON=ON");
#else
  Json root;
  try {
    root = Json::parse(json_content);
  } catch (const std::exception& exc) {
    return absl::InvalidArgumentError(
        absl::StrCat("Failed to parse resident art JSON: ", exc.what()));
  }
  return ParseResidentArtObject(root);
#endif
}

absl::Status ExpandedEntityCatalog::ValidateResidentArtSpec(
    const ExpandedResidentArtSpec& spec) {
  if (spec.format != kExpandedResidentArtFormatV1) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported resident art format '%s'", spec.format));
  }
  if (spec.sha256_by_character.empty()) {
    return absl::InvalidArgumentError(
        "Resident art spec requires a non-empty sha256_by_character map");
  }
  for (const auto& [ch, digest] : spec.sha256_by_character) {
    if (ch > kMaxResidentCharId) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Resident character ID 0x%03X exceeds 0x3FF", ch));
    }
    if (!IsLowercaseSha256Hex(digest)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Resident character 0x%03X has invalid SHA-256 digest", ch));
    }
  }
  return absl::OkStatus();
}

std::array<uint8_t, 32> ExpandedEntityCatalog::EncodeLinear8bppTileToSnes4bpp(
    std::span<const uint8_t> room_gfx_buffer, uint16_t char_id) {
  std::array<uint8_t, 32> planar{};
  if (char_id > kMaxResidentCharId ||
      room_gfx_buffer.size() < kRoomGfxBufferBytes) {
    return planar;
  }
  const size_t tile_col = char_id % 16;
  const size_t tile_row = char_id / 16;
  const size_t tile_base = tile_row * 1024 + tile_col * 8;
  for (size_t row = 0; row < 8; ++row) {
    uint8_t p0 = 0;
    uint8_t p1 = 0;
    uint8_t p2 = 0;
    uint8_t p3 = 0;
    const size_t row_offset = tile_base + row * 128;
    for (size_t col = 0; col < 8; ++col) {
      const uint8_t color = room_gfx_buffer[row_offset + col];
      const uint8_t bit = static_cast<uint8_t>(1u << (7 - col));
      if (color & 0x01u)
        p0 |= bit;
      if (color & 0x02u)
        p1 |= bit;
      if (color & 0x04u)
        p2 |= bit;
      if (color & 0x08u)
        p3 |= bit;
    }
    planar[row * 2] = p0;
    planar[row * 2 + 1] = p1;
    planar[16 + row * 2] = p2;
    planar[16 + row * 2 + 1] = p3;
  }
  return planar;
}

ResidentArtVerificationResult ExpandedEntityCatalog::VerifyResidentVram4bpp(
    const ExpandedResidentArtSpec& spec, std::span<const uint8_t> vram_bytes) {
  ResidentArtVerificationResult result;
  result.material = spec.material;
  result.logical_artwork = spec.logical_artwork;
  result.expected_characters = spec.sha256_by_character.size();

  if (const absl::Status s = ValidateResidentArtSpec(spec); !s.ok()) {
    result.diagnostic = std::string(s.message());
    return result;
  }
  if (vram_bytes.size() < kSnesVramMinimumBytes) {
    result.diagnostic = absl::StrFormat(
        "Resident VRAM buffer too small (%zu bytes, expected >= %zu)",
        vram_bytes.size(), kSnesVramMinimumBytes);
    return result;
  }

  for (const auto& [ch, expected_sha] : spec.sha256_by_character) {
    const size_t offset = kSnesVramCharsOffset + static_cast<size_t>(ch) * 32;
    if (offset + 32 > vram_bytes.size()) {
      result.missing_characters.push_back(ch);
      continue;
    }
    const std::string actual_sha =
        core::ComputeSourceArtifactSha256(std::string_view(
            reinterpret_cast<const char*>(vram_bytes.data() + offset), 32));
    if (actual_sha != expected_sha) {
      result.mismatched_characters.push_back(ch);
    }
  }

  result.ok =
      result.mismatched_characters.empty() && result.missing_characters.empty();
  if (!result.ok) {
    std::string msg = "Resident graphics differ from requested material";
    if (!result.material.empty()) {
      absl::StrAppend(&msg, " '", result.material, "'");
    }
    if (!result.mismatched_characters.empty()) {
      absl::StrAppend(&msg, " (mismatched chars: ",
                      FormatCharListHex(result.mismatched_characters), ")");
    }
    if (!result.missing_characters.empty()) {
      absl::StrAppend(&msg, " (missing chars: ",
                      FormatCharListHex(result.missing_characters), ")");
    }
    result.diagnostic = std::move(msg);
  }
  return result;
}

ResidentArtVerificationResult ExpandedEntityCatalog::VerifyResidentGfxBuffer(
    const ExpandedResidentArtSpec& spec,
    std::span<const uint8_t> room_gfx_buffer) {
  ResidentArtVerificationResult result;
  result.material = spec.material;
  result.logical_artwork = spec.logical_artwork;
  result.expected_characters = spec.sha256_by_character.size();

  if (const absl::Status s = ValidateResidentArtSpec(spec); !s.ok()) {
    result.diagnostic = std::string(s.message());
    return result;
  }
  if (room_gfx_buffer.size() < kRoomGfxBufferBytes) {
    result.diagnostic = absl::StrFormat(
        "Room graphics buffer too small (%zu bytes, expected >= %zu)",
        room_gfx_buffer.size(), kRoomGfxBufferBytes);
    return result;
  }

  for (const auto& [ch, expected_sha] : spec.sha256_by_character) {
    const auto planar = EncodeLinear8bppTileToSnes4bpp(room_gfx_buffer, ch);
    const std::string actual_sha = core::ComputeSourceArtifactSha256(
        std::string_view(reinterpret_cast<const char*>(planar.data()), 32));
    if (actual_sha != expected_sha) {
      result.mismatched_characters.push_back(ch);
    }
  }

  result.ok = result.mismatched_characters.empty();
  if (!result.ok) {
    result.diagnostic = absl::StrFormat(
        "Resident graphics differ from requested material '%s' (mismatched "
        "chars: %s)",
        spec.material.empty() ? "<unnamed>" : spec.material,
        FormatCharListHex(result.mismatched_characters));
  }
  return result;
}

absl::Status ExpandedEntityCatalog::VerifyObjectResidentArt(
    uint16_t expanded_id, std::span<const uint8_t> room_gfx_buffer) const {
  const auto* def = FindObject(expanded_id);
  if (def == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("Unknown expanded object ID 0x%03X", expanded_id));
  }
  const ExpandedResidentArtSpec* spec = def->ActiveResidentFingerprints();
  if (spec == nullptr) {
    return absl::OkStatus();
  }
  return VerifyResidentGfxBuffer(*spec, room_gfx_buffer).ToStatus();
}

absl::Status ExpandedEntityCatalog::VerifyDoorResidentArt(
    uint8_t door_type, std::span<const uint8_t> room_gfx_buffer) const {
  const auto* def = FindDoor(door_type);
  if (def == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("Unknown expanded door type 0x%02X", door_type));
  }
  if (!def->resident_fingerprints.has_value()) {
    return absl::OkStatus();
  }
  return VerifyResidentGfxBuffer(*def->resident_fingerprints, room_gfx_buffer)
      .ToStatus();
}

namespace {
std::atomic<const ExpandedEntityCatalog*> g_active_expanded_catalog{nullptr};
}  // namespace

void ExpandedEntityCatalog::SetActiveCatalog(
    const ExpandedEntityCatalog* catalog) {
  g_active_expanded_catalog.store(catalog, std::memory_order_release);
}

const ExpandedEntityCatalog* ExpandedEntityCatalog::ActiveCatalog() {
  return g_active_expanded_catalog.load(std::memory_order_acquire);
}

ExpandedEntityCatalog::ScopedActiveCatalog::ScopedActiveCatalog(
    const ExpandedEntityCatalog* catalog)
    : previous_(ExpandedEntityCatalog::ActiveCatalog()) {
  ExpandedEntityCatalog::SetActiveCatalog(catalog);
}

ExpandedEntityCatalog::ScopedActiveCatalog::~ScopedActiveCatalog() {
  ExpandedEntityCatalog::SetActiveCatalog(previous_);
}

}  // namespace yaze::zelda3
