#include "zelda3/dungeon/custom_object.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>

#include "absl/strings/str_format.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/dungeon/geometry/object_geometry.h"

namespace yaze {
namespace zelda3 {

namespace {

namespace fs = std::filesystem;

constexpr int kBufferStrideBytes = 128;
constexpr int kBufferWidthTiles = kBufferStrideBytes / 2;
constexpr int kBufferHeightTiles = 64;
constexpr int kBufferSizeBytes = kBufferStrideBytes * kBufferHeightTiles;
constexpr int kMaxSegmentTiles = 0x20;

const core::SourceArtifactPublisherLabels kCustomObjectPublisherLabels{
    .subject = "custom object asset",
    .published_file = "published custom object asset",
};

absl::StatusOr<std::vector<uint8_t>> ReadBinaryFileAtPath(
    const fs::path& path) {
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
  return bytes;
}

bool PathStartsWith(const fs::path& path, const fs::path& root) {
  auto path_it = path.begin();
  for (auto root_it = root.begin(); root_it != root.end();
       ++root_it, ++path_it) {
    if (path_it == path.end() || *path_it != *root_it) {
      return false;
    }
  }
  return true;
}

bool IsPortableAssetComponent(std::string_view component) {
  if (component.empty() ||
      std::isspace(static_cast<unsigned char>(component.front())) ||
      std::isspace(static_cast<unsigned char>(component.back())) ||
      component.back() == '.') {
    return false;
  }
  for (const unsigned char character : component) {
    if (character < 0x20 || character == 0x7F || character == ',' ||
        character == '<' || character == '>' || character == ':' ||
        character == '"' || character == '\\' || character == '|' ||
        character == '?' || character == '*') {
      return false;
    }
  }
  std::string basename(component.substr(0, component.find('.')));
  std::transform(basename.begin(), basename.end(), basename.begin(),
                 [](unsigned char character) {
                   return static_cast<char>(std::toupper(character));
                 });
  static const std::unordered_set<std::string> kWindowsReservedNames = {
      "CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4",
      "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3",
      "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
  };
  return !kWindowsReservedNames.contains(basename);
}

std::vector<CustomObject::TileMapEntry> VisibleRuntimeTiles(
    const CustomObject& object) {
  std::vector<CustomObject::TileMapEntry> visible;
  visible.reserve(object.tiles.size());
  for (const auto& tile : object.tiles) {
    if (tile.tile_data != 0) {
      visible.push_back(tile);
    }
  }
  std::sort(
      visible.begin(), visible.end(), [](const auto& lhs, const auto& rhs) {
        return std::tie(lhs.rel_y, lhs.rel_x) < std::tie(rhs.rel_y, rhs.rel_x);
      });
  return visible;
}

}  // namespace

absl::StatusOr<CustomObject> DecodeCustomObjectBinary(
    const std::vector<uint8_t>& data) {
  if (data.empty()) {
    return absl::DataLossError("Custom object data is empty");
  }

  CustomObject object;
  std::unordered_set<int> occupied_positions;
  size_t cursor = 0;
  int current_buffer_pos = 0;
  bool found_terminator = false;

  while (cursor + 1 < data.size()) {
    const uint16_t header = static_cast<uint16_t>(data[cursor]) |
                            (static_cast<uint16_t>(data[cursor + 1]) << 8);
    cursor += 2;
    if (header == 0) {
      found_terminator = true;
      break;
    }
    const int encoded_count = header & 0x001F;
    const int count = encoded_count == 0 ? kMaxSegmentTiles : encoded_count;
    // The runtime decrements the complete header before testing its low five
    // count bits. A 32-tile segment is encoded as count zero, so its final
    // decrement borrows from the stored high byte.
    const int jump_offset = ((header - count) >> 8) & 0xFF;
    if ((jump_offset & 1) != 0) {
      return absl::DataLossError(
          "Custom object segment jump is not tile-aligned");
    }
    if (cursor + static_cast<size_t>(count * 2) > data.size()) {
      return absl::DataLossError("Custom object ends inside a tile segment");
    }

    const int segment_start = current_buffer_pos;
    for (int index = 0; index < count; ++index) {
      if (current_buffer_pos < 0 ||
          current_buffer_pos + 1 >= kBufferSizeBytes ||
          (current_buffer_pos & 1) != 0) {
        return absl::OutOfRangeError(
            "Custom object tile is outside the 64x64 dungeon buffer");
      }
      if (!occupied_positions.insert(current_buffer_pos).second) {
        return absl::DataLossError(
            "Custom object segments overlap the same tile position");
      }

      const uint16_t tile_data = static_cast<uint16_t>(data[cursor]) |
                                 (static_cast<uint16_t>(data[cursor + 1]) << 8);
      cursor += 2;
      object.tiles.push_back({(current_buffer_pos % kBufferStrideBytes) / 2,
                              current_buffer_pos / kBufferStrideBytes,
                              tile_data});
      current_buffer_pos += 2;
    }
    current_buffer_pos = segment_start + jump_offset;
  }

  if (!found_terminator) {
    return absl::DataLossError("Custom object is missing its terminator");
  }
  if (cursor != data.size()) {
    return absl::DataLossError(
        "Custom object contains trailing bytes after its terminator");
  }
  return object;
}

absl::StatusOr<std::vector<uint8_t>> EncodeCustomObjectBinary(
    const CustomObject& object) {
  if (object.tiles.empty()) {
    return std::vector<uint8_t>{0, 0};
  }

  struct OrderedTile {
    int position;
    uint16_t tile_data;
  };
  std::vector<OrderedTile> ordered_tiles;
  ordered_tiles.reserve(object.tiles.size());
  for (const auto& tile : object.tiles) {
    if (tile.rel_x < 0 || tile.rel_x >= kBufferWidthTiles || tile.rel_y < 0 ||
        tile.rel_y >= kBufferHeightTiles) {
      return absl::OutOfRangeError(
          "Custom object tile is outside the 64x64 dungeon buffer");
    }
    ordered_tiles.push_back(
        {tile.rel_y * kBufferWidthTiles + tile.rel_x, tile.tile_data});
  }
  std::sort(ordered_tiles.begin(), ordered_tiles.end(),
            [](const OrderedTile& lhs, const OrderedTile& rhs) {
              return lhs.position < rhs.position;
            });
  for (size_t index = 1; index < ordered_tiles.size(); ++index) {
    if (ordered_tiles[index - 1].position == ordered_tiles[index].position) {
      return absl::InvalidArgumentError(
          "Custom object contains duplicate tile positions");
    }
  }
  struct Segment {
    int start_position;
    std::vector<uint16_t> tile_words;
  };
  std::vector<Segment> segments;
  size_t tile_index = 0;
  int segment_start = 0;
  while (tile_index < ordered_tiles.size()) {
    Segment segment{segment_start, {}};
    if (ordered_tiles[tile_index].position == segment_start) {
      int next_position = segment_start;
      while (tile_index < ordered_tiles.size() &&
             ordered_tiles[tile_index].position == next_position &&
             segment.tile_words.size() < kMaxSegmentTiles) {
        segment.tile_words.push_back(ordered_tiles[tile_index].tile_data);
        ++tile_index;
        ++next_position;
      }
    } else {
      // Oracle advances for a zero payload word without touching the dungeon
      // tilemap. One no-op word gives a distant target a legal segment from
      // which the next 8-bit jump can continue.
      segment.tile_words.push_back(0);
    }
    segments.push_back(std::move(segment));

    if (tile_index >= ordered_tiles.size()) {
      break;
    }
    const int next_target = ordered_tiles[tile_index].position;
    const int minimum_next_start =
        segment_start + static_cast<int>(segments.back().tile_words.size());
    const int maximum_next_start = segment_start + 0x7F;
    segment_start = std::min(next_target, maximum_next_start);
    if (segment_start < minimum_next_start) {
      return absl::DataLossError(
          "Custom object segment planner produced an overlapping jump");
    }
  }

  std::vector<uint8_t> binary;
  binary.reserve(object.tiles.size() * 2 + segments.size() * 2 + 2);
  for (size_t index = 0; index < segments.size(); ++index) {
    int jump_bytes = 0;
    if (index + 1 < segments.size()) {
      jump_bytes = (segments[index + 1].start_position -
                    segments[index].start_position) *
                   2;
      if (jump_bytes <= 0 || jump_bytes > 0xFE) {
        return absl::DataLossError(
            "Custom object segment planner exceeded the runtime jump range");
      }
    }
    const bool encodes_thirty_two_tiles =
        segments[index].tile_words.size() == kMaxSegmentTiles;
    int stored_jump = jump_bytes;
    if (encodes_thirty_two_tiles) {
      ++stored_jump;
      if (stored_jump > 0xFF) {
        return absl::InvalidArgumentError(
            "Custom object gap after a 32-tile segment cannot be represented "
            "by its adjusted 8-bit jump");
      }
    }
    const uint16_t encoded_count =
        static_cast<uint16_t>(segments[index].tile_words.size()) & 0x001F;
    const uint16_t header =
        encoded_count | (static_cast<uint16_t>(stored_jump) << 8);
    binary.push_back(static_cast<uint8_t>(header & 0xFF));
    binary.push_back(static_cast<uint8_t>(header >> 8));
    for (uint16_t tile_word : segments[index].tile_words) {
      binary.push_back(static_cast<uint8_t>(tile_word & 0xFF));
      binary.push_back(static_cast<uint8_t>(tile_word >> 8));
    }
  }
  binary.push_back(0);
  binary.push_back(0);

  auto decoded_or = DecodeCustomObjectBinary(binary);
  if (!decoded_or.ok()) {
    return absl::DataLossError(
        absl::StrFormat("Encoded custom object failed strict validation: %s",
                        decoded_or.status().message()));
  }
  if (VisibleRuntimeTiles(*decoded_or) != VisibleRuntimeTiles(object)) {
    return absl::DataLossError(
        "Encoded custom object did not preserve its visible runtime layout");
  }
  return binary;
}

absl::StatusOr<fs::path> ResolveCustomObjectAssetPath(
    const std::string& custom_objects_folder, const std::string& filename) {
  if (custom_objects_folder.empty()) {
    return absl::FailedPreconditionError(
        "Custom objects folder is not configured");
  }
  if (filename.empty()) {
    return absl::InvalidArgumentError("Custom object filename is empty");
  }
  // Windows treats backslashes as separators before component validation can
  // inspect them. Validate the stored mapping syntax before host path parsing.
  if (filename.find('\\') != std::string::npos) {
    return absl::InvalidArgumentError(
        "Custom object filename must use forward slashes");
  }

  const fs::path relative_path(filename);
  if (relative_path.is_absolute() || relative_path.has_root_directory() ||
      relative_path.has_root_name()) {
    return absl::InvalidArgumentError(
        "Custom object filename must be project-relative");
  }
  for (const auto& component : relative_path) {
    if (component == "..") {
      return absl::InvalidArgumentError(
          "Custom object filename cannot contain parent traversal");
    }
    if (component != "." &&
        !IsPortableAssetComponent(component.generic_string())) {
      return absl::InvalidArgumentError(
          "Custom object filename contains a non-portable path component");
    }
  }
  const fs::path normalized = relative_path.lexically_normal();
  if (normalized.empty() || normalized.filename().empty() ||
      normalized.extension() != ".bin") {
    return absl::InvalidArgumentError(
        "Custom object filename must end in .bin");
  }

  std::error_code canonical_error;
  const fs::path canonical_root =
      fs::canonical(fs::path(custom_objects_folder), canonical_error);
  if (canonical_error || !fs::is_directory(canonical_root, canonical_error) ||
      canonical_error) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Custom objects folder is unavailable: %s", custom_objects_folder));
  }
  const fs::path candidate_parent = canonical_root / normalized.parent_path();
  const fs::path canonical_parent =
      fs::canonical(candidate_parent, canonical_error);
  if (canonical_error || !fs::is_directory(canonical_parent, canonical_error) ||
      canonical_error) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Custom object parent folder is unavailable: %s",
                        candidate_parent.string()));
  }
  if (!PathStartsWith(canonical_parent, canonical_root)) {
    return absl::PermissionDeniedError(
        "Custom object filename resolves outside the configured folder");
  }

  const fs::path target = canonical_parent / normalized.filename();
  std::error_code exists_error;
  const bool target_exists = fs::exists(target, exists_error);
  if (exists_error) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Could not inspect custom object target %s: %s",
                        target.string(), exists_error.message()));
  }
  if (target_exists) {
    const fs::file_status status = fs::symlink_status(target, exists_error);
    if (exists_error || fs::is_symlink(status) ||
        !fs::is_regular_file(status)) {
      return absl::PermissionDeniedError(
          "Custom object target must be a regular non-symlink file");
    }
    const fs::path canonical_target = fs::canonical(target, exists_error);
    if (exists_error || !PathStartsWith(canonical_target, canonical_root)) {
      return absl::PermissionDeniedError(
          "Custom object target resolves outside the configured folder");
    }
    return canonical_target;
  }
  return target;
}

absl::StatusOr<CustomObjectAsset> LoadCustomObjectAsset(
    const std::string& custom_objects_folder, const std::string& filename) {
  fs::path resolved_path;
  ASSIGN_OR_RETURN(resolved_path, ResolveCustomObjectAssetPath(
                                      custom_objects_folder, filename));
  std::vector<uint8_t> source_bytes;
  ASSIGN_OR_RETURN(source_bytes, ReadBinaryFileAtPath(resolved_path));
  CustomObject object;
  ASSIGN_OR_RETURN(object, DecodeCustomObjectBinary(source_bytes));
  return CustomObjectAsset{.object = std::move(object),
                           .source_bytes = std::move(source_bytes),
                           .resolved_path = std::move(resolved_path)};
}

absl::StatusOr<std::vector<uint8_t>> PublishCustomObjectBinary(
    const std::string& custom_objects_folder, const std::string& filename,
    const CustomObject& object,
    const std::vector<uint8_t>& expected_source_bytes,
    const fs::path& expected_resolved_path) {
#if defined(__EMSCRIPTEN__)
  return absl::FailedPreconditionError(
      "Custom object publishing is unavailable in browser builds because "
      "durable atomic project-file publication cannot be guaranteed");
#else
  if (expected_source_bytes.empty()) {
    return absl::FailedPreconditionError(
        "Custom object editing requires an exact source-byte snapshot");
  }
  if (expected_resolved_path.empty()) {
    return absl::FailedPreconditionError(
        "Custom object editing requires its original resolved asset path");
  }
  // Reject a corrupt or mismatched capture before acquiring a write lock.
  RETURN_IF_ERROR(DecodeCustomObjectBinary(expected_source_bytes).status());

  std::vector<uint8_t> binary;
  ASSIGN_OR_RETURN(binary, EncodeCustomObjectBinary(object));
  fs::path target;
  ASSIGN_OR_RETURN(
      target, ResolveCustomObjectAssetPath(custom_objects_folder, filename));
  if (target != expected_resolved_path) {
    return absl::AbortedError(
        "Custom object project or asset path changed after it was opened; "
        "edits were kept");
  }

  std::unique_ptr<core::SourceArtifactPublicationLock> publication_lock;
  ASSIGN_OR_RETURN(publication_lock,
                   core::AcquireSourceArtifactPublicationLock(
                       {target}, kCustomObjectPublisherLabels));

  fs::path locked_target;
  ASSIGN_OR_RETURN(locked_target, ResolveCustomObjectAssetPath(
                                      custom_objects_folder, filename));
  if (locked_target != target) {
    return absl::AbortedError(
        "Custom object path changed while acquiring its publication lock");
  }
  std::vector<uint8_t> source_before;
  ASSIGN_OR_RETURN(source_before, ReadBinaryFileAtPath(locked_target));
  if (source_before != expected_source_bytes) {
    return absl::AbortedError(
        "Custom object source changed after it was opened; edits were kept");
  }

  const std::string before(source_before.begin(), source_before.end());
  const std::string after(binary.begin(), binary.end());
  const std::string expected_sha256 = core::ComputeSourceArtifactSha256(before);
  RETURN_IF_ERROR(core::PublishSourceArtifacts(
      *publication_lock,
      {{.target = locked_target, .before = before, .after = after}},
      expected_sha256, [&]() -> absl::Status {
        std::vector<uint8_t> reopened;
        ASSIGN_OR_RETURN(reopened, ReadBinaryFileAtPath(locked_target));
        if (reopened != binary) {
          return absl::DataLossError(
              "Published custom object failed exact byte readback");
        }
        CustomObject decoded;
        ASSIGN_OR_RETURN(decoded, DecodeCustomObjectBinary(reopened));
        if (VisibleRuntimeTiles(decoded) != VisibleRuntimeTiles(object)) {
          return absl::DataLossError(
              "Published custom object changed its visible runtime layout");
        }
        return absl::OkStatus();
      }));
  return binary;
#endif
}

uint16_t CustomObjectRuntimeTileWord(int object_id, uint16_t source_word,
                                     int subtype) {
  if (source_word == 0) {
    return 0;
  }

  // Mushroom Grotto uses BG characters for the two wall passage faces.
  // Boss body pieces still resolve through the OBJ character page.
  if (object_id == 0x54 && subtype != 2 && subtype != 3) {
    return source_word | 0x0300;
  }
  return source_word;
}

// These are subtypes of custom object 0x31 itself. The corner-named assets do
// not override standard wall-corner objects 0x100-0x103.
const std::vector<std::string> CustomObjectManager::kSubtype1Filenames = {
    "track_LR.bin",               // 00
    "track_UD.bin",               // 01
    "track_corner_TL.bin",        // 02
    "track_corner_TR.bin",        // 03
    "track_corner_BL.bin",        // 04
    "track_corner_BR.bin",        // 05
    "track_floor_UD.bin",         // 06
    "track_floor_LR.bin",         // 07
    "track_floor_corner_TL.bin",  // 08
    "track_floor_corner_TR.bin",  // 09
    "track_floor_corner_BL.bin",  // 10
    "track_floor_corner_BR.bin",  // 11
    "track_floor_any.bin",        // 12
    "wall_sword_house.bin",       // 13
    "track_any.bin",              // 14
    "small_statue.bin",           // 15
};

// Oracle CustomObjectHandler2 runtime order; proposed slots require ASM support.
const std::vector<std::string> CustomObjectManager::kSubtype2Filenames = {
    "furnace.bin",          // 00
    "firewood.bin",         // 01
    "ice_chair.bin",        // 02
    "track_floor_T_N.bin",  // 03
    "track_floor_T_S.bin",  // 04
    "track_floor_T_E.bin",  // 05
    "track_floor_T_W.bin",  // 06
    "track_T_N.bin",        // 07
    "track_T_S.bin",        // 08
    "track_T_E.bin",        // 09
    "track_T_W.bin",        // 0A
};

namespace {

constexpr int kObject32DefaultCount = 11;
constexpr int kObject32PrisonCount = 13;
constexpr size_t kObject32RoutinePointerPc = 0x8264;

uint16_t ReadLe16(const uint8_t* data, size_t offset) {
  return static_cast<uint16_t>(data[offset]) |
         (static_cast<uint16_t>(data[offset + 1]) << 8);
}

struct CompiledObject32DispatchInfo {
  size_t bank_pc = 0;
  size_t table_pc = 0;
  size_t objects_pc = 0;
  size_t slot_count = 0;
};

absl::StatusOr<CompiledObject32DispatchInfo> ParseCompiledObject32Dispatch(
    const Rom& rom) {
  const size_t rom_size = static_cast<size_t>(rom.size());
  if (!rom.is_loaded() || rom_size <= kObject32RoutinePointerPc + 1) {
    return absl::FailedPreconditionError(
        "ROM is too small for custom object 0x32 dispatch verification");
  }

  const uint8_t* data = rom.data();
  const size_t wrapper = ReadLe16(data, kObject32RoutinePointerPc);
  if (wrapper < 0x8000u || wrapper > 0xFFFBu || wrapper + 5 > rom_size ||
      data[wrapper] != 0x22 || data[wrapper + 4] != 0x60) {
    return absl::FailedPreconditionError(
        "ROM 0x32 routine pointer does not dispatch via bank $01 JSL/RTS");
  }

  const size_t bank_pc =
      static_cast<size_t>(data[wrapper + 3] & 0x7Fu) * 0x8000u;
  const uint16_t handler_snes = ReadLe16(data, wrapper + 1);
  if (handler_snes < 0x8000u) {
    return absl::FailedPreconditionError(
        "ROM 0x32 handler address lies outside LoROM bank window");
  }
  const size_t handler_pc = bank_pc + (handler_snes & 0x7FFFu);

  // Match: LDA $B2 : ASL : ASL : ORA $B4 : ASL : TAX : LDA table,X : TAX : LDA data,X
  static constexpr std::array<uint8_t, 9> kDecoderPattern = {
      0xA5, 0xB2, 0x0A, 0x0A, 0x05, 0xB4, 0x0A, 0xAA, 0xBD};
  constexpr size_t kHandlerScanWindow = 48;
  const size_t scan_end =
      std::min<size_t>(rom_size, handler_pc + kHandlerScanWindow);
  if (handler_pc >= scan_end) {
    return absl::FailedPreconditionError(
        "ROM 0x32 handler offset exceeds ROM size");
  }
  const auto* scan_begin = data + handler_pc;
  const auto* scan_limit = data + scan_end;
  const auto* match = std::search(
      scan_begin, scan_limit, kDecoderPattern.begin(), kDecoderPattern.end());
  if (match == scan_limit) {
    return absl::FailedPreconditionError(
        "ROM 0x32 handler does not match subtype-indexed table dispatcher");
  }
  const size_t op_pc = static_cast<size_t>(match - data);
  if (op_pc + 15 > rom_size || data[op_pc + 11] != 0xAA ||
      data[op_pc + 12] != 0xBD) {
    return absl::FailedPreconditionError(
        "ROM 0x32 handler indirect data load instruction mismatch");
  }

  const uint16_t table_snes = ReadLe16(data, op_pc + 9);
  const uint16_t objects_snes = ReadLe16(data, op_pc + 13);
  if (table_snes < 0x8000u || objects_snes < 0x8000u) {
    return absl::FailedPreconditionError(
        "ROM 0x32 offset/data tables lie outside LoROM bank window");
  }
  const size_t table_pc = bank_pc + (table_snes & 0x7FFFu);
  const size_t objects_pc = bank_pc + (objects_snes & 0x7FFFu);
  if (objects_pc <= table_pc || (objects_pc - table_pc) % 2 != 0 ||
      objects_pc > rom_size) {
    return absl::FailedPreconditionError("ROM 0x32 table span is invalid");
  }
  const size_t slot_count = (objects_pc - table_pc) / 2;
  if (slot_count == 0 ||
      slot_count >
          static_cast<size_t>(CustomObjectManager::kObject32MaxSlots)) {
    return absl::OutOfRangeError(absl::StrFormat(
        "ROM 0x32 compiled slot count %zu exceeds 4-bit subtype capacity (%d)",
        slot_count, CustomObjectManager::kObject32MaxSlots));
  }

  return CompiledObject32DispatchInfo{
      .bank_pc = bank_pc,
      .table_pc = table_pc,
      .objects_pc = objects_pc,
      .slot_count = slot_count,
  };
}

absl::StatusOr<int> VerifyCompiledObject32Slots(
    const Rom& rom, const CustomObjectManager::State& state) {
  ASSIGN_OR_RETURN(const auto dispatch, ParseCompiledObject32Dispatch(rom));
  const auto mapped = state.custom_file_map.find(0x32);
  if (mapped == state.custom_file_map.end() || mapped->second.empty()) {
    return absl::FailedPreconditionError(
        "Project has no configured 0x32 custom object file mapping");
  }
  const auto& files = mapped->second;
  if (files.size() >
      static_cast<size_t>(CustomObjectManager::kObject32MaxSlots)) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Object 0x32 mapping length %zu exceeds 4-bit subtype capacity (%d)",
        files.size(), CustomObjectManager::kObject32MaxSlots));
  }
  if (dispatch.slot_count != files.size()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "ROM 0x32 table span does not match %zu configured slots",
        files.size()));
  }

  const size_t rom_size = static_cast<size_t>(rom.size());
  const uint8_t* data = rom.data();
  size_t next_offset = 0;
  for (size_t i = 0; i < files.size(); ++i) {
    const unsigned slot_idx = static_cast<unsigned>(i);
    if (files[i].empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Compiled 0x32 slot 0x%02X has no mapped asset", slot_idx));
    }
    if (ReadLe16(data, dispatch.table_pc + 2 * i) != next_offset) {
      return absl::FailedPreconditionError(
          absl::StrFormat("ROM 0x32 offset mismatch at slot 0x%02X", slot_idx));
    }
    ASSIGN_OR_RETURN(const auto asset,
                     LoadCustomObjectAsset(state.base_path, files[i]));
    const auto& bytes = asset.source_bytes;
    if (bytes.size() > rom_size - dispatch.objects_pc - next_offset ||
        !std::equal(bytes.begin(), bytes.end(),
                    data + dispatch.objects_pc + next_offset)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "ROM 0x32 compiled payload mismatch at slot 0x%02X (%s)", slot_idx,
          files[i]));
    }
    next_offset += bytes.size();
  }

  return std::max(kObject32DefaultCount, static_cast<int>(files.size()));
}

const std::vector<std::string>& Object32PrisonAppendFilenamesInternal() {
  static const std::vector<std::string> kAppend = {
      "minish_stump.bin",      // 0B PrisonTable
      "minish_wall_hole.bin",  // 0C PrisonWallHole
  };
  return kAppend;
}

const std::vector<std::string>& Object32FilenamesWithPrison() {
  static const std::vector<std::string> kWithPrison = [] {
    std::vector<std::string> names(
        CustomObjectManager::DefaultSubtypeFilenamesForObject(0x32));
    const auto& append = Object32PrisonAppendFilenamesInternal();
    names.insert(names.end(), append.begin(), append.end());
    return names;
  }();
  return kWithPrison;
}

absl::Status VerifyProjectOwnedObjectAsset(
    const fs::path& folder, const std::string& filename,
    const std::unordered_map<std::string, std::string>& expected_sha256) {
  if (folder.empty()) {
    return absl::FailedPreconditionError(
        "Object32 prison slots require a custom objects folder");
  }
  const auto expected = expected_sha256.find(filename);
  if (expected == expected_sha256.end() || expected->second.empty()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Object32 prison opt-in requires project asset identity for %s",
        filename));
  }
  const auto path = folder / filename;
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return absl::NotFoundError(
        absl::StrFormat("Object32 prison asset missing: %s", filename));
  }
  ASSIGN_OR_RETURN(const auto digest,
                   core::ComputeSourceArtifactFileSha256(path.string()));
  if (digest != expected->second) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Object32 prison asset identity mismatch for %s", filename));
  }
  return absl::OkStatus();
}

}  // namespace

const std::vector<std::string> CustomObjectManager::kSubtype54Filenames = {
    "kydreeok_body.bin",      // 00
    "manhandla_body_1a.bin",  // 01
};

CustomObjectManager& CustomObjectManager::Get() {
  static CustomObjectManager instance;
  return instance;
}

CustomObjectManager::CustomObjectManager() {
  standalone_context_.asset_generation = NextAssetGeneration();
}

CustomObjectManager::RuntimeContext& CustomObjectManager::ActiveContext() {
  if (!active_runtime_context_id_.has_value()) {
    return standalone_context_;
  }
  return runtime_contexts_.at(*active_runtime_context_id_);
}

const CustomObjectManager::RuntimeContext& CustomObjectManager::ActiveContext()
    const {
  if (!active_runtime_context_id_.has_value()) {
    return standalone_context_;
  }
  return runtime_contexts_.at(*active_runtime_context_id_);
}

uint64_t CustomObjectManager::NextAssetGeneration() {
  return next_asset_generation_++;
}

void CustomObjectManager::InvalidateCaches() {
  auto& context = ActiveContext();
  context.cache.clear();
  context.tile_patterns.reset();
  context.asset_generation = NextAssetGeneration();
  ObjectGeometry::Get().ClearCache();
}

void CustomObjectManager::Initialize(const std::string& custom_objects_folder) {
  ActiveContext().state.base_path = custom_objects_folder;
  ActiveContext().state.object32_runtime_count = kObject32DefaultCount;
  ActiveContext().state.source_declared_counts.clear();
  ActiveContext().state.glove_pot_words.reset();
  ActiveContext().state.inline_wall_hole = false;
  InvalidateCaches();
#if !defined(NDEBUG)
  LOG_INFO("CustomObjectManager", "Initialize: base_path='%s'",
           GetBasePath().c_str());
  if (const auto* list = ResolveFileList(0x31)) {
    LOG_INFO("CustomObjectManager", "Object 0x31 file list has %zu entries",
             list->size());
  }
#endif
}

void CustomObjectManager::SetObjectFileMap(
    const std::unordered_map<int, std::vector<std::string>>& map) {
  ActiveContext().state.custom_file_map = map;
  ClearSourceDeclaredSlots(0x6E);
  InvalidateCaches();
}

void CustomObjectManager::ClearObjectFileMap() {
  ActiveContext().state.custom_file_map.clear();
  ClearSourceDeclaredSlots(0x6E);
  InvalidateCaches();
}

void CustomObjectManager::SetTilePatternsSource(const std::string& path) {
  ActiveContext().state.dungeon_tile_patterns = path;
  InvalidateCaches();
}

void CustomObjectManager::SetInlineWallHole(bool enabled) {
  auto& current = ActiveContext().state.inline_wall_hole;
  if (current != enabled) {
    current = enabled;
    InvalidateCaches();
  }
}

void CustomObjectManager::SetGlovePotWords(
    std::optional<std::array<uint16_t, 4>> words) {
  auto& current = ActiveContext().state.glove_pot_words;
  if (current != words) {
    current = words;
    InvalidateCaches();
  }
}

absl::StatusOr<std::shared_ptr<const DungeonTilePatterns>>
CustomObjectManager::GetTilePatterns() {
  auto& context = ActiveContext();
  if (!context.tile_patterns.has_value()) {
    if (context.state.dungeon_tile_patterns.empty()) {
      context.tile_patterns = std::shared_ptr<const DungeonTilePatterns>{};
    } else {
      auto source =
          LoadDungeonTilePatterns(context.state.dungeon_tile_patterns);
      if (source.ok()) {
        context.tile_patterns =
            std::make_shared<const DungeonTilePatterns>(std::move(*source));
      } else {
        context.tile_patterns = source.status();
      }
    }
  }
  return *context.tile_patterns;
}

bool CustomObjectManager::HasCustomFileMap() const {
  return !ActiveContext().state.custom_file_map.empty();
}

void CustomObjectManager::ActivateRuntimeContext(uint64_t context_id,
                                                 const State& state) {
  auto [context_it, inserted] = runtime_contexts_.try_emplace(context_id);
  auto& context = context_it->second;
  if (inserted || context.state != state) {
    context.state = state;
    context.cache.clear();
    context.tile_patterns.reset();
    context.asset_generation = NextAssetGeneration();
    ObjectGeometry::Get().ClearCache();
  }
  active_runtime_context_id_ = context_id;
}

void CustomObjectManager::ActivateStandaloneContext() {
  active_runtime_context_id_.reset();
}

void CustomObjectManager::RemoveRuntimeContext(uint64_t context_id) {
  if (active_runtime_context_id_ == context_id) {
    active_runtime_context_id_.reset();
  }
  runtime_contexts_.erase(context_id);
}

std::optional<CustomObjectManager::State>
CustomObjectManager::RuntimeContextState(uint64_t context_id) const {
  const auto it = runtime_contexts_.find(context_id);
  if (it == runtime_contexts_.end()) {
    return std::nullopt;
  }
  return it->second.state;
}

const std::vector<std::string>* CustomObjectManager::ResolveFileList(
    int object_id) const {
  const auto& custom_file_map = ActiveContext().state.custom_file_map;
  auto custom_it = custom_file_map.find(object_id);
  if (custom_it != custom_file_map.end()) {
    return &custom_it->second;
  }
  if (object_id == 0x31) {
    return &kSubtype1Filenames;
  }
  if (object_id == 0x32) {
    return ActiveContext().state.object32_runtime_count == kObject32PrisonCount
               ? &Object32FilenamesWithPrison()
               : &kSubtype2Filenames;
  }
  if (object_id == 0x54) {
    return &kSubtype54Filenames;
  }
  return nullptr;
}

absl::StatusOr<std::shared_ptr<CustomObject>> CustomObjectManager::LoadObject(
    const std::string& filename) {
  auto& cache = ActiveContext().cache;
  if (const auto cached = cache.find(filename); cached != cache.end()) {
    return cached->second;
  }

  auto asset_or = LoadCustomObjectAsset(GetBasePath(), filename);
  if (!asset_or.ok()) {
    LOG_ERROR("CustomObjectManager", "%s",
              asset_or.status().ToString().c_str());
    cache.emplace(filename, asset_or.status());
    return asset_or.status();
  }

  auto object_ptr = std::make_shared<CustomObject>(std::move(asset_or->object));
  cache.emplace(filename, object_ptr);

  return object_ptr;
}

absl::StatusOr<std::shared_ptr<CustomObject>>
CustomObjectManager::GetObjectInternal(int object_id, int subtype) {
  const std::vector<std::string>* list = ResolveFileList(object_id);
  if (!list) {
    return absl::NotFoundError("Object ID not mapped to custom object");
  }

  const int runtime_count = RuntimeSubtypeCountForObject(object_id);
  if (subtype < 0 || (runtime_count > 0 && subtype >= runtime_count) ||
      subtype >= static_cast<int>(list->size())) {
    return absl::OutOfRangeError("Subtype index out of range");
  }

  return LoadObject((*list)[subtype]);
}

absl::StatusOr<std::shared_ptr<const CustomObject>>
CustomObjectRenderSnapshot::GetObject(int object_id, int subtype) const {
  const auto family = objects_.find(object_id);
  if (family == objects_.end()) {
    return absl::NotFoundError("Object ID not mapped to custom object");
  }
  if (subtype < 0 || subtype >= static_cast<int>(family->second.size())) {
    return absl::OutOfRangeError("Subtype index out of range");
  }
  return family->second[subtype];
}

CustomObjectRenderSnapshot CustomObjectManager::CaptureRenderSnapshot(
    bool enabled) {
  CustomObjectRenderSnapshot snapshot;
  snapshot.enabled_ = enabled;
  snapshot.tile_patterns_ = GetTilePatterns();
  snapshot.glove_pot_words_ = glove_pot_words();
  snapshot.inline_wall_hole_ = enabled && inline_wall_hole();
  if (!enabled) {
    return snapshot;
  }
  std::unordered_set<int> families(RuntimeObjectIds().begin(),
                                   RuntimeObjectIds().end());
  for (const auto& [id, files] : ActiveContext().state.custom_file_map) {
    families.insert(id);
  }
  for (int id : families) {
    auto& objects = snapshot.objects_[id];
    const int count = GetSubtypeCount(id);
    objects.reserve(count);
    for (int subtype = 0; subtype < count; ++subtype) {
      auto object = GetObjectInternal(id, subtype);
      if (!object.ok()) {
        objects.emplace_back(object.status());
      } else if (*object) {
        objects.emplace_back(std::make_shared<const CustomObject>(**object));
      } else {
        objects.emplace_back(absl::NotFoundError("Custom object is null"));
      }
    }
  }
  return snapshot;
}

int CustomObjectManager::GetSubtypeCount(int object_id) const {
  const int runtime_count = RuntimeSubtypeCountForObject(object_id);
  if (runtime_count > 0) {
    return runtime_count;
  }
  if (const auto* list = ResolveFileList(object_id)) {
    return static_cast<int>(list->size());
  }
  return 0;
}

int CustomObjectManager::RuntimeSubtypeCountForObject(int object_id) {
  if (object_id == 0x6E) {
    // This is a vanilla draw-nothing slot unless the project binds the two
    // assets consumed by D3's CustomObjectHandler3 in this order. Extra
    // subtypes stay closed until AdmitSourceDeclaredSlots records them.
    const auto* files = Get().ResolveFileList(object_id);
    const bool pair = files != nullptr && files->size() >= 2 &&
                      (*files)[0] == "prison_table.bin" &&
                      (*files)[1] == "minish_wall_hole.bin";
    if (!pair) {
      return 0;
    }
    const auto admitted =
        Get().ActiveContext().state.source_declared_counts.find(object_id);
    if (admitted == Get().ActiveContext().state.source_declared_counts.end()) {
      return 2;
    }
    const int declared = admitted->second;
    if (declared < 2 || declared > static_cast<int>(files->size())) {
      return 2;
    }
    return declared;
  }
  if (object_id == 0x32) {
    return Get().ActiveContext().state.object32_runtime_count;
  }
  const int defaults =
      static_cast<int>(DefaultSubtypeFilenamesForObject(object_id).size());
  const auto& admitted = Get().ActiveContext().state.source_declared_counts;
  const auto it = admitted.find(object_id);
  return it == admitted.end() ? defaults : std::max(defaults, it->second);
}

absl::Status CustomObjectManager::AdmitSourceDeclaredSlots(
    int object_id, const std::vector<std::string>& source_filenames) {
  ClearSourceDeclaredSlots(object_id);
  if (object_id == 0x6E) {
    if (source_filenames.size() < 2 ||
        (source_filenames[0] != "prison_table.bin" &&
         !source_filenames[0].empty()) ||
        (source_filenames[1] != "minish_wall_hole.bin" &&
         !source_filenames[1].empty())) {
      return absl::InvalidArgumentError(
          "0x6E admission must start with prison_table.bin then "
          "minish_wall_hole.bin");
    }
    const int declared = static_cast<int>(source_filenames.size());
    if (declared > kObject32MaxSlots) {
      return absl::OutOfRangeError(
          absl::StrFormat("0x6E declares %d subtypes; at most %d fit", declared,
                          kObject32MaxSlots));
    }
    const std::vector<std::string>* list = ResolveFileList(object_id);
    if (list == nullptr || static_cast<int>(list->size()) < declared) {
      return absl::FailedPreconditionError(
          "0x6E admission requires a project file list covering every "
          "declared subtype");
    }
    for (int subtype = 0; subtype < declared; ++subtype) {
      if (!source_filenames[subtype].empty() &&
          (*list)[static_cast<size_t>(subtype)] != source_filenames[subtype]) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "0x6E subtype %02X: project maps %s, source declares %s", subtype,
            (*list)[static_cast<size_t>(subtype)], source_filenames[subtype]));
      }
    }
    const auto& base_path = ActiveContext().state.base_path;
    for (int subtype = 2; subtype < declared; ++subtype) {
      const std::string& asset_name =
          source_filenames[subtype].empty()
              ? (*list)[static_cast<size_t>(subtype)]
              : source_filenames[subtype];
      RETURN_IF_ERROR(LoadCustomObjectAsset(base_path, asset_name).status());
    }
    if (declared > 2) {
      ActiveContext().state.source_declared_counts[object_id] = declared;
      InvalidateCaches();
    }
    return absl::OkStatus();
  }
  if (object_id != 0x31 && object_id != 0x54) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Source admission covers objects 0x31 and 0x54, not 0x%02X",
        object_id));
  }
  const int defaults =
      static_cast<int>(DefaultSubtypeFilenamesForObject(object_id).size());
  const int declared = static_cast<int>(source_filenames.size());
  if (declared > kObject32MaxSlots) {
    return absl::OutOfRangeError(absl::StrFormat(
        "object_handler.asm declares %d subtypes for 0x%02X; at most %d fit",
        declared, object_id, kObject32MaxSlots));
  }
  if (declared <= defaults) {
    return absl::OkStatus();
  }
  const std::vector<std::string>* list = ResolveFileList(object_id);
  if (list == nullptr || static_cast<int>(list->size()) < declared) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "object_handler.asm declares %d subtypes for 0x%02X but the project "
        "maps %d",
        declared, object_id, list ? static_cast<int>(list->size()) : 0));
  }
  for (int subtype = 0; subtype < declared; ++subtype) {
    if ((*list)[subtype] != source_filenames[subtype]) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "0x%02X subtype %02X: project maps %s, object_handler.asm includes "
          "%s",
          object_id, subtype, (*list)[subtype], source_filenames[subtype]));
    }
  }
  const auto& base_path = ActiveContext().state.base_path;
  for (int subtype = defaults; subtype < declared; ++subtype) {
    RETURN_IF_ERROR(
        LoadCustomObjectAsset(base_path, source_filenames[subtype]).status());
  }
  ActiveContext().state.source_declared_counts[object_id] = declared;
  InvalidateCaches();
  return absl::OkStatus();
}

void CustomObjectManager::ClearSourceDeclaredSlots(int object_id) {
  if (object_id == 0x6E) SetInlineWallHole(false);
  auto& admitted = ActiveContext().state.source_declared_counts;
  if (admitted.erase(object_id) > 0) {
    InvalidateCaches();
  }
}

const std::vector<std::string>&
CustomObjectManager::Object32PrisonAppendFilenames() {
  return Object32PrisonAppendFilenamesInternal();
}

absl::Status CustomObjectManager::AdmitObject32PrisonSlots(
    const std::unordered_map<std::string, std::string>& expected_sha256) {
  // Never retain a prior 13-slot admission across a failed or re-run attempt.
  ClearObject32PrisonSlots();

  auto& state = ActiveContext().state;
  const auto& append = Object32PrisonAppendFilenamesInternal();
  for (const auto& filename : append) {
    RETURN_IF_ERROR(VerifyProjectOwnedObjectAsset(fs::path(state.base_path),
                                                  filename, expected_sha256));
  }

  auto mapped = state.custom_file_map.find(0x32);
  if (mapped == state.custom_file_map.end()) {
    // Defaults path uses Object32FilenamesWithPrison once count rises.
  } else if (mapped->second.size() ==
             static_cast<size_t>(kObject32DefaultCount)) {
    for (const auto& name : append) {
      mapped->second.push_back(name);
    }
  } else if (mapped->second.size() ==
             static_cast<size_t>(kObject32PrisonCount)) {
    if (mapped->second[kObject32DefaultCount] != append[0] ||
        mapped->second[kObject32DefaultCount + 1] != append[1]) {
      return absl::FailedPreconditionError(
          "Object32 prison opt-in requires 0B/0C append filenames");
    }
  } else {
    return absl::FailedPreconditionError(
        "Object32 prison opt-in requires an 11- or 13-entry 0x32 file list");
  }

  state.object32_runtime_count = kObject32PrisonCount;
  InvalidateCaches();
  return absl::OkStatus();
}

void CustomObjectManager::ClearObject32PrisonSlots() {
  auto& state = ActiveContext().state;
  if (state.object32_runtime_count == kObject32DefaultCount) {
    return;
  }
  state.object32_runtime_count = kObject32DefaultCount;
  auto mapped = state.custom_file_map.find(0x32);
  if (mapped != state.custom_file_map.end() &&
      mapped->second.size() == static_cast<size_t>(kObject32PrisonCount)) {
    mapped->second.resize(static_cast<size_t>(kObject32DefaultCount));
  }
  InvalidateCaches();
}

absl::StatusOr<int> CustomObjectManager::AdmitCompiledObject32Slots(
    const Rom& rom) {
  auto& state = ActiveContext().state;
  const auto verified = VerifyCompiledObject32Slots(rom, state);
  if (!verified.ok()) {
    if (state.object32_runtime_count != kObject32DefaultCount &&
        state.object32_runtime_count != kObject32PrisonCount) {
      state.object32_runtime_count = kObject32DefaultCount;
      InvalidateCaches();
    }
    return verified.status();
  }
  if (state.object32_runtime_count != *verified) {
    state.object32_runtime_count = *verified;
    InvalidateCaches();
  }
  return *verified;
}

absl::StatusOr<int> CustomObjectManager::InspectCompiledObject32Slots(
    const Rom& rom, const State* state) {
  if (state != nullptr && state->custom_file_map.contains(0x32) &&
      !state->custom_file_map.at(0x32).empty() && !state->base_path.empty()) {
    return VerifyCompiledObject32Slots(rom, *state);
  }
  ASSIGN_OR_RETURN(const auto dispatch, ParseCompiledObject32Dispatch(rom));
  const uint8_t* data = rom.data();
  const size_t rom_size = static_cast<size_t>(rom.size());
  uint16_t prev_offset = 0;
  for (size_t i = 0; i < dispatch.slot_count; ++i) {
    const uint16_t off = ReadLe16(data, dispatch.table_pc + 2 * i);
    if ((i == 0 && off != 0) || off < prev_offset ||
        dispatch.objects_pc + off >= rom_size) {
      return absl::FailedPreconditionError(
          absl::StrFormat("ROM 0x32 offset table entry %zu is invalid", i));
    }
    prev_offset = off;
  }
  return static_cast<int>(dispatch.slot_count);
}

absl::StatusOr<int> CustomObjectManager::AdmitSourceDeclaredObject32Slots(
    const std::vector<std::string>& source_filenames) {
  auto& state = ActiveContext().state;
  auto clear_non_prison = [&]() {
    if (state.object32_runtime_count != kObject32DefaultCount &&
        state.object32_runtime_count != kObject32PrisonCount) {
      state.object32_runtime_count = kObject32DefaultCount;
      InvalidateCaches();
    }
  };

  const int declared = static_cast<int>(source_filenames.size());
  if (declared > kObject32MaxSlots) {
    clear_non_prison();
    return absl::OutOfRangeError(absl::StrFormat(
        "object_handler.asm declares %d subtypes for 0x32; at most %d fit",
        declared, kObject32MaxSlots));
  }
  if (declared <= kObject32DefaultCount) {
    clear_non_prison();
    return kObject32DefaultCount;
  }

  const auto mapped = state.custom_file_map.find(0x32);
  if (mapped == state.custom_file_map.end() ||
      static_cast<int>(mapped->second.size()) < declared) {
    clear_non_prison();
    return absl::FailedPreconditionError(absl::StrFormat(
        "object_handler.asm declares %d subtypes for 0x32 but the project "
        "maps %d",
        declared,
        mapped == state.custom_file_map.end()
            ? 0
            : static_cast<int>(mapped->second.size())));
  }
  for (int subtype = 0; subtype < declared; ++subtype) {
    if (mapped->second[subtype] != source_filenames[subtype]) {
      clear_non_prison();
      return absl::FailedPreconditionError(absl::StrFormat(
          "0x32 subtype %02X: project maps %s, object_handler.asm includes %s",
          subtype, mapped->second[subtype], source_filenames[subtype]));
    }
  }
  for (int subtype = 0; subtype < declared; ++subtype) {
    const auto asset =
        LoadCustomObjectAsset(state.base_path, source_filenames[subtype]);
    if (!asset.ok()) {
      clear_non_prison();
      return asset.status();
    }
  }
  if (state.object32_runtime_count != declared) {
    state.object32_runtime_count = declared;
    InvalidateCaches();
  }
  return declared;
}

std::span<const int> CustomObjectManager::RuntimeObjectIds(
    bool include_prison) {
  static constexpr int kFamilies[] = {0x31, 0x32, 0x54, 0x6E};
  return std::span<const int>(kFamilies).first(
      include_prison && RuntimeSubtypeCountForObject(0x6E) > 0 ? 4 : 3);
}

std::vector<std::string> CustomObjectManager::GetEffectiveFileList(
    int object_id) const {
  const auto* list = ResolveFileList(object_id);
  if (list)
    return *list;
  return {};
}

const std::vector<std::string>&
CustomObjectManager::DefaultSubtypeFilenamesForObject(int object_id) {
  static const std::vector<std::string> kEmpty;
  if (object_id == 0x31) {
    return kSubtype1Filenames;
  }
  if (object_id == 0x32) {
    return kSubtype2Filenames;
  }
  if (object_id == 0x54) {
    return kSubtype54Filenames;
  }
  return kEmpty;
}

void CustomObjectManager::ReloadAll() {
  InvalidateCaches();
}

absl::StatusOr<CustomObjectSlotBinding> CustomObjectManager::ResolveSlotBinding(
    int object_id, int subtype) const {
  const int runtime_count = RuntimeSubtypeCountForObject(object_id);
  if (runtime_count <= 0) {
    return absl::NotFoundError("Object ID has no fixed custom runtime slots");
  }
  if (subtype < 0 || subtype >= runtime_count) {
    return absl::OutOfRangeError("Custom runtime subtype is out of range");
  }

  CustomObjectSlotBinding binding;
  const auto& custom_file_map = ActiveContext().state.custom_file_map;
  const auto mapped_it = custom_file_map.find(object_id);
  if (mapped_it == custom_file_map.end()) {
    const auto* defaults = ResolveFileList(object_id);
    if (defaults == nullptr || subtype >= static_cast<int>(defaults->size())) {
      return absl::OutOfRangeError("Custom runtime subtype is out of range");
    }
    binding.filename = (*defaults)[static_cast<size_t>(subtype)];
    binding.origin = CustomObjectMappingOrigin::kDefaultFilename;
  } else if (subtype >= static_cast<int>(mapped_it->second.size()) ||
             mapped_it->second[static_cast<size_t>(subtype)].empty()) {
    binding.origin = CustomObjectMappingOrigin::kConfiguredSlotUnmapped;
  } else {
    binding.filename = mapped_it->second[static_cast<size_t>(subtype)];
    binding.origin = CustomObjectMappingOrigin::kConfiguredFilename;
  }
  return binding;
}

std::string CustomObjectManager::ResolveFilename(int object_id,
                                                 int subtype) const {
  if (RuntimeSubtypeCountForObject(object_id) > 0) {
    const auto binding = ResolveSlotBinding(object_id, subtype);
    return binding.ok() ? binding->filename : "";
  }
  const auto* list = ResolveFileList(object_id);
  const int runtime_count = RuntimeSubtypeCountForObject(object_id);
  if (list && subtype >= 0 && (runtime_count == 0 || subtype < runtime_count) &&
      subtype < static_cast<int>(list->size())) {
    return (*list)[subtype];
  }
  return "";
}

CustomObjectManager::State CustomObjectManager::SnapshotState() const {
  return ActiveContext().state;
}

void CustomObjectManager::RestoreState(const State& state) {
  ActiveContext().state = state;
  InvalidateCaches();
}

const std::string& CustomObjectManager::GetBasePath() const {
  return ActiveContext().state.base_path;
}

uint64_t CustomObjectManager::asset_generation() const {
  return ActiveContext().asset_generation;
}

}  // namespace zelda3
}  // namespace yaze
