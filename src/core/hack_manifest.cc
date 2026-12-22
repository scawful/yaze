#include "core/hack_manifest.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <utility>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "rom/snes.h"
#include "util/hex.h"
#include "util/json.h"
#include "util/log.h"
#include "util/macro.h"

namespace yaze::core {

LyraPrivateReservation PrivateLyraExactSaveReservation() {
  LyraPrivateReservation r;
  r.source_rom_sha256 =
      "44f46bb06f589a39275ff40d35e40a3a5652502a981205eaebb54f4c447a3ee2";
  r.tile32_id_range = {13992, 14436};
  r.stream_pc_range = {0x133D3A, 0x138000};
  r.dictionary_bases_pc = {0x18000, 0x20000, 0x1F0000, 0x1F8000};
  for (size_t i = 0; i < 4; ++i) {
    r.packed_preimages[i] = {
        {r.dictionary_bases_pc[i] + 20988, r.dictionary_bases_pc[i] + 21654},
        "a81832a1890ee3808d233633a5cc4f90cd77edd8ef68781c8c1701dea4c09175"};
  }
  r.stream_preimage = {
      r.stream_pc_range,
      "412194777d0a23bcff78ea17b498da632466066462a6f0f2dc28b2758fced844"};
  return r;
}

std::string AddressOwnershipToString(AddressOwnership ownership) {
  switch (ownership) {
    case AddressOwnership::kVanillaSafe:
      return "vanilla_safe";
    case AddressOwnership::kHookPatched:
      return "hook_patched";
    case AddressOwnership::kAsmOwned:
      return "asm_owned";
    case AddressOwnership::kShared:
      return "shared";
    case AddressOwnership::kAsmExpansion:
      return "asm_expansion";
    case AddressOwnership::kRam:
      return "ram";
    case AddressOwnership::kMirror:
      return "mirror";
  }
  return "unknown";
}

namespace {

absl::StatusOr<uint32_t> ParseHexAddress(absl::string_view str) {
  // util::ParseHexString requires the whole string to be a hexadecimal number.
  // The previous std::stoul call stopped at the first invalid character, so
  // "0x1E80zz" loaded as 0x1E80, a value past 32 bits wrapped to a plausible
  // address, and "-1" became 0xFFFFFFFF.
  uint32_t value = 0;
  if (!util::ParseHexString(str, &value)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid hex address '%s'", str));
  }
  return value;
}

absl::StatusOr<AddressOwnership> ParseOwnership(const std::string& str) {
  if (str == "vanilla_safe")
    return AddressOwnership::kVanillaSafe;
  if (str == "hook_patched")
    return AddressOwnership::kHookPatched;
  if (str == "asm_owned")
    return AddressOwnership::kAsmOwned;
  if (str == "shared")
    return AddressOwnership::kShared;
  if (str == "asm_expansion")
    return AddressOwnership::kAsmExpansion;
  if (str == "ram")
    return AddressOwnership::kRam;
  if (str == "mirror")
    return AddressOwnership::kMirror;
  return absl::InvalidArgumentError(
      absl::StrFormat("Unknown ownership string '%s'", str));
}

absl::Status ValidateProjectRelativeSourcePath(
    const std::string& configured_path, absl::string_view field_name) {
  namespace fs = std::filesystem;
  if (configured_path.empty() ||
      configured_path.find('\\') != std::string::npos ||
      configured_path.find(':') != std::string::npos ||
      configured_path.find('\0') != std::string::npos) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s must be a non-empty portable project-relative path", field_name));
  }

  const fs::path path(configured_path);
  if (path.is_absolute() || path.has_root_name() || path.has_root_directory() ||
      !path.has_filename()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be a project-relative file path", field_name));
  }
  for (const fs::path& component : path) {
    if (component == "." || component == "..") {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s may not contain '.' or '..' components", field_name));
    }
  }
  if (path.lexically_normal().generic_string() != configured_path) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s must be a normalized project-relative path", field_name));
  }
  return absl::OkStatus();
}

bool IsAsmOwned(AddressOwnership ownership) {
  switch (ownership) {
    case AddressOwnership::kHookPatched:
    case AddressOwnership::kAsmOwned:
    case AddressOwnership::kAsmExpansion:
    case AddressOwnership::kMirror:
      return true;
    case AddressOwnership::kVanillaSafe:
    case AddressOwnership::kShared:
    case AddressOwnership::kRam:
      return false;
  }
  return false;
}

uint32_t NormalizeSnesAddress(uint32_t address) {
  // Treat FastROM mirrors ($80-$FF) as equivalent to the canonical banks
  // ($00-$7F). The hack manifest is emitted from ASM `org $XXXXXX` directives
  // and typically uses canonical addresses.
  if (address >= 0x800000 && address <= 0xFFFFFF) {
    address &= 0x7FFFFF;
  }
  return address;
}

constexpr uint64_t kCanonicalLoRomSize = 0x400000;

const char* DungeonStreamTypeToString(DungeonStreamType stream) {
  switch (stream) {
    case DungeonStreamType::kObjects:
      return "objects";
    case DungeonStreamType::kSprites:
      return "sprites";
    case DungeonStreamType::kPotItems:
      return "pot_items";
  }
  return "unknown";
}

absl::StatusOr<uint32_t> ParseStrictHexValue(const Json& value,
                                             const std::string& field,
                                             uint32_t maximum) {
  if (!value.is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be a hexadecimal string", field));
  }

  const std::string input = value.get<std::string>();
  size_t digits_begin = 0;
  if (!input.empty() && input.front() == '$') {
    digits_begin = 1;
  } else if (input.size() >= 2 && input[0] == '0' &&
             (input[1] == 'x' || input[1] == 'X')) {
    digits_begin = 2;
  }
  if (digits_begin == input.size()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s has no hexadecimal digits", field));
  }
  for (size_t index = digits_begin; index < input.size(); ++index) {
    if (!std::isxdigit(static_cast<unsigned char>(input[index]))) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s contains an invalid hexadecimal value '%s'", field, input));
    }
  }

  uint64_t parsed = 0;
  if (!util::ParseHexString(input.substr(digits_begin), &parsed)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s contains an invalid hexadecimal value '%s'", field, input));
  }
  if (parsed > maximum) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s value '%s' exceeds 0x%X", field, input, maximum));
  }
  return static_cast<uint32_t>(parsed);
}

absl::StatusOr<int> ParseManifestVersion(const Json& root) {
  if (!root.contains("manifest_version")) {
    return 0;
  }

  const Json& value = root["manifest_version"];
  uint64_t version = 0;
  if (value.is_number_unsigned()) {
    version = value.get<uint64_t>();
  } else if (value.is_number_integer()) {
    const int64_t signed_version = value.get<int64_t>();
    if (signed_version < 0) {
      return absl::InvalidArgumentError(
          "manifest_version must be a non-negative integer");
    }
    version = static_cast<uint64_t>(signed_version);
  } else {
    return absl::InvalidArgumentError(
        "manifest_version must be a non-negative integer");
  }

  if (version > static_cast<uint64_t>(std::numeric_limits<int>::max())) {
    return absl::InvalidArgumentError("manifest_version is too large");
  }
  return static_cast<int>(version);
}

absl::StatusOr<int> ParseBoundedNonnegativeInteger(const Json& value,
                                                   absl::string_view field,
                                                   uint64_t maximum) {
  uint64_t parsed = 0;
  if (value.is_number_unsigned()) {
    parsed = value.get<uint64_t>();
  } else if (value.is_number_integer()) {
    const int64_t signed_value = value.get<int64_t>();
    if (signed_value < 0) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s must be a non-negative integer", field));
    }
    parsed = static_cast<uint64_t>(signed_value);
  } else {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be a non-negative integer", field));
  }
  if (parsed > maximum ||
      parsed > static_cast<uint64_t>(std::numeric_limits<int>::max())) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s is too large", field));
  }
  return static_cast<int>(parsed);
}

absl::StatusOr<uint32_t> ParseLoRomAddress(const Json& object,
                                           const std::string& key,
                                           const std::string& path) {
  if (!object.contains(key)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.%s is required", path, key));
  }

  uint32_t address = 0;
  ASSIGN_OR_RETURN(address, ParseStrictHexValue(object[key], path + "." + key,
                                                /*maximum=*/0xFFFFFF));
  address = NormalizeSnesAddress(address);
  const uint8_t bank = static_cast<uint8_t>((address >> 16) & 0xFF);
  if (bank == 0x7E || bank == 0x7F) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.%s must not use SNES WRAM bank 0x%02X", path, key, bank));
  }
  if ((address & 0xFFFF) < 0x8000) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.%s must be a mapped LoROM address (low word >= 0x8000)", path,
        key));
  }
  if (NormalizeSnesAddress(PcToSnes(SnesToPc(address))) != address) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.%s is not convertible to a canonical LoROM address", path, key));
  }
  return address;
}

absl::StatusOr<uint32_t> ParsePointerCount(const Json& object,
                                           const std::string& path) {
  constexpr const char* kField = "pointer_count";
  constexpr uint32_t kMaxDungeonPointerCount = 320;
  if (!object.contains(kField)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.%s is required", path, kField));
  }

  const Json& value = object[kField];
  uint64_t count = 0;
  if (value.is_number_unsigned()) {
    count = value.get<uint64_t>();
  } else if (value.is_number_integer()) {
    const int64_t signed_count = value.get<int64_t>();
    if (signed_count <= 0) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.%s must be greater than zero", path, kField));
    }
    count = static_cast<uint64_t>(signed_count);
  } else {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.%s must be an integer", path, kField));
  }

  if (count == 0 || count > kMaxDungeonPointerCount) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.%s must be in [1, %u]", path, kField, kMaxDungeonPointerCount));
  }
  return static_cast<uint32_t>(count);
}

absl::StatusOr<DungeonPointerEncoding> ParsePointerEncoding(
    const Json& object, const std::string& path) {
  constexpr const char* kField = "pointer_encoding";
  if (!object.contains(kField) || !object[kField].is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.%s must be 'long24' or 'bank16'", path, kField));
  }
  const std::string value = object[kField].get<std::string>();
  if (value == "long24") {
    return DungeonPointerEncoding::kLong24;
  }
  if (value == "bank16") {
    return DungeonPointerEncoding::kBank16;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("%s.%s has unknown encoding '%s'", path, kField, value));
}

absl::StatusOr<DungeonWriteStrategy> ParseWriteStrategy(
    const Json& object, const std::string& path) {
  constexpr const char* kField = "strategy";
  if (!object.contains(kField) || !object[kField].is_string()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.%s must be 'copy_on_write' or 'repack_all'", path, kField));
  }
  const std::string value = object[kField].get<std::string>();
  if (value == "copy_on_write") {
    return DungeonWriteStrategy::kCopyOnWrite;
  }
  if (value == "repack_all") {
    return DungeonWriteStrategy::kRepackAll;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("%s.%s has unknown strategy '%s'", path, kField, value));
}

struct NamedPcRange {
  uint32_t start;
  uint32_t end;
  std::string name;
};

absl::Status ValidateDisjointRanges(std::vector<NamedPcRange> ranges,
                                    const std::string& description) {
  std::sort(ranges.begin(), ranges.end(),
            [](const NamedPcRange& lhs, const NamedPcRange& rhs) {
              return lhs.start < rhs.start ||
                     (lhs.start == rhs.start && lhs.end < rhs.end);
            });
  if (ranges.empty()) {
    return absl::OkStatus();
  }

  NamedPcRange active = ranges.front();
  for (size_t index = 1; index < ranges.size(); ++index) {
    const NamedPcRange& current = ranges[index];
    if (current.start < active.end) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s overlap: %s conflicts with %s", description,
                          current.name, active.name));
    }
    if (current.end > active.end) {
      active = current;
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<SnesAddressRange>> ParseAddressRanges(
    const Json& object, const std::string& key, const std::string& path) {
  const std::string field_path = path + "." + key;
  if (!object.contains(key) || !object[key].is_array() || object[key].empty()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be a non-empty array", field_path));
  }

  std::vector<SnesAddressRange> ranges;
  std::vector<NamedPcRange> pc_ranges;
  ranges.reserve(object[key].size());
  pc_ranges.reserve(object[key].size());
  size_t index = 0;
  for (const Json& range_json : object[key]) {
    const std::string range_path =
        absl::StrFormat("%s[%zu]", field_path, index);
    if (!range_json.is_object()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s must be an object", range_path));
    }

    SnesAddressRange range;
    ASSIGN_OR_RETURN(range.start,
                     ParseLoRomAddress(range_json, "start", range_path));
    ASSIGN_OR_RETURN(range.end,
                     ParseLoRomAddress(range_json, "end", range_path));
    const uint32_t pc_start = SnesToPc(range.start);
    const uint32_t pc_end = SnesToPc(range.end);
    if (range.end <= range.start || pc_end <= pc_start) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s must be a non-empty half-open range with end > start",
          range_path));
    }

    ranges.push_back(range);
    pc_ranges.push_back({pc_start, pc_end, range_path});
    ++index;
  }

  RETURN_IF_ERROR(ValidateDisjointRanges(std::move(pc_ranges), field_path));
  std::sort(ranges.begin(), ranges.end(),
            [](const SnesAddressRange& lhs, const SnesAddressRange& rhs) {
              return lhs.start < rhs.start;
            });
  return ranges;
}

absl::StatusOr<std::vector<SnesAddressRange>> ParseEditorManagedRegions(
    const Json& root, int manifest_version) {
  constexpr const char* kSection = "editor_managed_regions";
  if (!root.contains(kSection)) {
    return std::vector<SnesAddressRange>{};
  }
  if (manifest_version < 3) {
    return absl::InvalidArgumentError(
        "editor_managed_regions requires manifest_version 3 or newer");
  }

  const Json& section = root[kSection];
  if (!section.is_object() || section.empty()) {
    return absl::InvalidArgumentError(
        "editor_managed_regions must be a non-empty object");
  }
  return ParseAddressRanges(section, "regions", kSection);
}

struct ParsedProtectedRegions {
  int total_hooks = 0;
  std::vector<ProtectedRegion> regions;
};

absl::StatusOr<uint32_t> ParseProtectedAddress(const Json& object,
                                               const std::string& key,
                                               const std::string& path,
                                               bool require_mapped_lorom) {
  if (require_mapped_lorom) {
    return ParseLoRomAddress(object, key, path);
  }
  if (!object.contains(key)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.%s is required", path, key));
  }

  uint32_t address = 0;
  ASSIGN_OR_RETURN(address, ParseStrictHexValue(object[key], path + "." + key,
                                                /*maximum=*/0xFFFFFF));
  return NormalizeSnesAddress(address);
}

absl::StatusOr<ParsedProtectedRegions> ParseProtectedRegions(
    const Json& root, int manifest_version) {
  ParsedProtectedRegions parsed;
  constexpr const char* kSection = "protected_regions";
  if (!root.contains(kSection)) {
    return parsed;
  }

  const Json& section = root[kSection];
  if (!section.is_object()) {
    return absl::InvalidArgumentError("protected_regions must be an object");
  }
  if (!section.contains("regions") || !section["regions"].is_array()) {
    return absl::InvalidArgumentError(
        "protected_regions.regions must be an array");
  }

  parsed.total_hooks = section.value("total_hooks", 0);
  parsed.regions.reserve(section["regions"].size());
  // Version 3 is the first schema that can exempt editor-managed ranges, so
  // its protected endpoints must be canonical mapped LoROM addresses. Legacy
  // manifests still require structurally valid ranges, but retain low-half
  // addresses emitted by older Oracle sources (for example $1E7F21).
  const bool require_mapped_lorom = manifest_version >= 3;
  size_t index = 0;
  for (const Json& region_json : section["regions"]) {
    const std::string path =
        absl::StrFormat("protected_regions.regions[%zu]", index);
    if (!region_json.is_object()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s must be an object", path));
    }

    ProtectedRegion region;
    ASSIGN_OR_RETURN(region.start,
                     ParseProtectedAddress(region_json, "start", path,
                                           require_mapped_lorom));
    ASSIGN_OR_RETURN(region.end, ParseProtectedAddress(region_json, "end", path,
                                                       require_mapped_lorom));
    if (region.end <= region.start ||
        SnesToPc(region.end) <= SnesToPc(region.start)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s must be a non-empty half-open range with end > start", path));
    }

    region.hook_count = region_json.value("hook_count", 0);
    region.module = region_json.value("module", "");
    parsed.regions.push_back(std::move(region));
    ++index;
  }

  // Unlike editor-managed and allocator ranges, protected hooks may overlap.
  // FindProtectedRegion() deliberately walks backward across all candidates.
  std::sort(parsed.regions.begin(), parsed.regions.end(),
            [](const ProtectedRegion& lhs, const ProtectedRegion& rhs) {
              return lhs.start < rhs.start;
            });
  return parsed;
}

bool PcRangeContains(const SnesAddressRange& outer,
                     const SnesAddressRange& inner) {
  return SnesToPc(outer.start) <= SnesToPc(inner.start) &&
         SnesToPc(inner.end) <= SnesToPc(outer.end);
}

absl::StatusOr<DungeonStreamLayout> ParseDungeonStreamLayout(
    DungeonStreamType stream, const Json& json) {
  const std::string path = absl::StrFormat("dungeon_stream_regions.%s",
                                           DungeonStreamTypeToString(stream));
  if (!json.is_object()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an object", path));
  }

  DungeonStreamLayout layout;
  ASSIGN_OR_RETURN(layout.pointer_table,
                   ParseLoRomAddress(json, "pointer_table", path));
  ASSIGN_OR_RETURN(layout.pointer_count, ParsePointerCount(json, path));
  ASSIGN_OR_RETURN(layout.pointer_encoding, ParsePointerEncoding(json, path));
  ASSIGN_OR_RETURN(layout.strategy, ParseWriteStrategy(json, path));
  ASSIGN_OR_RETURN(layout.data_regions,
                   ParseAddressRanges(json, "data_regions", path));
  ASSIGN_OR_RETURN(layout.allocation_regions,
                   ParseAddressRanges(json, "allocation_regions", path));

  if (layout.pointer_encoding == DungeonPointerEncoding::kBank16) {
    if (!json.contains("pointer_bank")) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.pointer_bank is required for bank16", path));
    }
    uint32_t bank = 0;
    ASSIGN_OR_RETURN(
        bank, ParseStrictHexValue(json["pointer_bank"], path + ".pointer_bank",
                                  /*maximum=*/0xFF));
    if (bank >= 0x80) {
      bank &= 0x7F;
    }
    if (bank == 0x7E || bank == 0x7F) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s.pointer_bank must not use SNES WRAM bank 0x%02X", path, bank));
    }
    layout.pointer_bank = static_cast<uint8_t>(bank);

    const uint32_t bank_start_snes = (bank << 16) | 0x8000;
    const uint32_t bank_start_pc = SnesToPc(bank_start_snes);
    const uint64_t bank_end_pc = static_cast<uint64_t>(bank_start_pc) + 0x8000;
    for (const SnesAddressRange& range : layout.data_regions) {
      if (SnesToPc(range.start) < bank_start_pc ||
          SnesToPc(range.end) > bank_end_pc) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s.data_regions must stay within pointer_bank 0x%02X for "
            "bank16 encoding",
            path, bank));
      }
    }
  } else if (json.contains("pointer_bank")) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.pointer_bank is not allowed for long24", path));
  }

  for (const SnesAddressRange& allocation : layout.allocation_regions) {
    const bool contained =
        std::any_of(layout.data_regions.begin(), layout.data_regions.end(),
                    [&allocation](const SnesAddressRange& data) {
                      return PcRangeContains(data, allocation);
                    });
    if (!contained) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s allocation range [0x%06X, 0x%06X) is not fully contained in "
          "a data_region",
          path, allocation.start, allocation.end));
    }
  }

  const uint64_t pointer_width =
      layout.pointer_encoding == DungeonPointerEncoding::kLong24 ? 3 : 2;
  const uint64_t table_start_pc = SnesToPc(layout.pointer_table);
  const uint64_t table_size =
      pointer_width * static_cast<uint64_t>(layout.pointer_count);
  const uint64_t table_end_pc = table_start_pc + table_size;
  if (table_start_pc > kCanonicalLoRomSize ||
      table_end_pc > kCanonicalLoRomSize) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s pointer table extends beyond canonical LoROM address space", path));
  }
  if (layout.pointer_encoding == DungeonPointerEncoding::kBank16) {
    const uint64_t runtime_table_end =
        static_cast<uint64_t>(layout.pointer_table & 0xFFFFu) + table_size;
    if (runtime_table_end > 0x10000u) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s bank16 pointer table crosses its runtime CPU bank", path));
    }
  }

  return layout;
}

absl::StatusOr<std::unordered_map<DungeonStreamType, DungeonStreamLayout>>
ParseDungeonStreamLayouts(const Json& root) {
  std::unordered_map<DungeonStreamType, DungeonStreamLayout> layouts;
  if (!root.contains("dungeon_stream_regions")) {
    return layouts;
  }

  const Json& section = root["dungeon_stream_regions"];
  if (!section.is_object() || section.empty()) {
    return absl::InvalidArgumentError(
        "dungeon_stream_regions must be a non-empty object");
  }

  constexpr std::array<std::pair<const char*, DungeonStreamType>, 3> kStreams =
      {{{"objects", DungeonStreamType::kObjects},
        {"sprites", DungeonStreamType::kSprites},
        {"pot_items", DungeonStreamType::kPotItems}}};
  for (const auto& item : section.items()) {
    const auto& key = item.key();
    bool known = false;
    for (const auto& entry : kStreams) {
      if (key == entry.first) {
        known = true;
        break;
      }
    }
    if (!known) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "dungeon_stream_regions contains unknown stream '%s'", key));
    }
  }

  std::vector<NamedPcRange> occupied_ranges;
  std::vector<NamedPcRange> allocation_ranges;
  for (const auto& [key, stream] : kStreams) {
    if (!section.contains(key)) {
      continue;
    }

    DungeonStreamLayout layout;
    ASSIGN_OR_RETURN(layout, ParseDungeonStreamLayout(stream, section[key]));

    const uint64_t pointer_width =
        layout.pointer_encoding == DungeonPointerEncoding::kLong24 ? 3 : 2;
    const uint64_t table_start_pc = SnesToPc(layout.pointer_table);
    const uint64_t table_end_pc =
        table_start_pc +
        pointer_width * static_cast<uint64_t>(layout.pointer_count);
    occupied_ranges.push_back({static_cast<uint32_t>(table_start_pc),
                               static_cast<uint32_t>(table_end_pc),
                               absl::StrFormat("%s.pointer_table", key)});

    for (size_t index = 0; index < layout.data_regions.size(); ++index) {
      const auto& range = layout.data_regions[index];
      occupied_ranges.push_back(
          {SnesToPc(range.start), SnesToPc(range.end),
           absl::StrFormat("%s.data_regions[%zu]", key, index)});
    }
    for (size_t index = 0; index < layout.allocation_regions.size(); ++index) {
      const auto& range = layout.allocation_regions[index];
      allocation_ranges.push_back(
          {SnesToPc(range.start), SnesToPc(range.end),
           absl::StrFormat("%s.allocation_regions[%zu]", key, index)});
    }
    layouts.emplace(stream, std::move(layout));
  }

  RETURN_IF_ERROR(ValidateDisjointRanges(std::move(occupied_ranges),
                                         "dungeon stream pointer/data ranges"));
  RETURN_IF_ERROR(ValidateDisjointRanges(std::move(allocation_ranges),
                                         "dungeon stream allocation ranges"));
  return layouts;
}

absl::StatusOr<std::string> ParseGraphicsSheetSha1(const Json& value,
                                                   const std::string& field) {
  if (!value.is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be exactly 40 hexadecimal digits", field));
  }
  std::string sha1 = value.get<std::string>();
  if (sha1.size() != 40) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be exactly 40 hexadecimal digits", field));
  }
  for (char& digit : sha1) {
    if (digit >= 'A' && digit <= 'F') {
      digit = static_cast<char>(digit - 'A' + 'a');
    } else if (!((digit >= '0' && digit <= '9') ||
                 (digit >= 'a' && digit <= 'f'))) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s must be exactly 40 hexadecimal digits", field));
    }
  }
  return sha1;
}

absl::StatusOr<GraphicsSheetPointerLayout> ParseGraphicsSheetPointerLayout(
    const Json& json) {
  constexpr const char* kPath = "graphics_sheet_regions.pointer_layout";
  constexpr std::array<const char*, 10> kFields = {"bank_pc",
                                                   "high_pc",
                                                   "low_pc",
                                                   "physical_table_rows",
                                                   "usable_sheet_count",
                                                   "default_sheet_id",
                                                   "rom_sha1",
                                                   "rom_role",
                                                   "source_path",
                                                   "source_sha1"};
  if (!json.is_object()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an object", kPath));
  }
  for (const char* field : kFields) {
    if (!json.contains(field)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.%s is required", kPath, field));
    }
  }
  for (const auto& item : json.items()) {
    if (std::none_of(kFields.begin(), kFields.end(),
                     [&](const char* field) { return item.key() == field; })) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s contains unknown key '%s'", kPath, item.key()));
    }
  }

  GraphicsSheetPointerLayout layout;
  ASSIGN_OR_RETURN(
      layout.bank_pc,
      ParseStrictHexValue(json["bank_pc"], std::string(kPath) + ".bank_pc",
                          0xFFFFFF));
  ASSIGN_OR_RETURN(
      layout.high_pc,
      ParseStrictHexValue(json["high_pc"], std::string(kPath) + ".high_pc",
                          0xFFFFFF));
  ASSIGN_OR_RETURN(
      layout.low_pc,
      ParseStrictHexValue(json["low_pc"], std::string(kPath) + ".low_pc",
                          0xFFFFFF));
  ASSIGN_OR_RETURN(const int rows,
                   ParseBoundedNonnegativeInteger(
                       json["physical_table_rows"],
                       std::string(kPath) + ".physical_table_rows", 256));
  ASSIGN_OR_RETURN(const int usable,
                   ParseBoundedNonnegativeInteger(
                       json["usable_sheet_count"],
                       std::string(kPath) + ".usable_sheet_count", 255));
  ASSIGN_OR_RETURN(const int sentinel,
                   ParseBoundedNonnegativeInteger(
                       json["default_sheet_id"],
                       std::string(kPath) + ".default_sheet_id", 255));
  if (!((rows == 223 && usable == 223) || (rows == 256 && usable == 255))) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s requires physical_table_rows/usable_sheet_count of 223/223 or "
        "256/255",
        kPath));
  }
  if (sentinel != 255) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.default_sheet_id must be 255 (the default-sheet sentinel)", kPath));
  }
  layout.physical_table_rows = static_cast<uint16_t>(rows);
  layout.usable_sheet_count = static_cast<uint16_t>(usable);
  layout.default_sheet_id = static_cast<uint16_t>(sentinel);

  std::vector<NamedPcRange> table_ranges;
  for (const auto& [field, begin] :
       {std::pair<const char*, uint32_t>{"bank_pc", layout.bank_pc},
        {"high_pc", layout.high_pc},
        {"low_pc", layout.low_pc}}) {
    const uint32_t end = begin + layout.physical_table_rows;
    if (end > 0x1000000) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s.%s table span exceeds the 24-bit PC address range", kPath,
          field));
    }
    table_ranges.push_back({begin, end, std::string(kPath) + "." + field});
  }
  RETURN_IF_ERROR(ValidateDisjointRanges(std::move(table_ranges),
                                         std::string(kPath) + " table spans"));

  ASSIGN_OR_RETURN(layout.rom_sha1,
                   ParseGraphicsSheetSha1(json["rom_sha1"],
                                          std::string(kPath) + ".rom_sha1"));
  if (!json["rom_role"].is_string() ||
      (json["rom_role"] != "development" && json["rom_role"] != "compiled")) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.rom_role must be 'development' or 'compiled'", kPath));
  }
  layout.rom_role = json["rom_role"].get<std::string>();
  constexpr const char* kSourcePath = "Data/graphics/source_sprite_sheets.json";
  if (!json["source_path"].is_string() || json["source_path"] != kSourcePath) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.source_path must be '%s'", kPath, kSourcePath));
  }
  layout.source_path = kSourcePath;
  ASSIGN_OR_RETURN(layout.source_sha1,
                   ParseGraphicsSheetSha1(json["source_sha1"],
                                          std::string(kPath) + ".source_sha1"));
  return layout;
}

// Legacy default when no descriptor is present. Core does not depend on
// zelda3's graphics models or their maximum storage capacity.
constexpr uint32_t kLegacyGraphicsSheetCount = 223;

// These IDs protect logical source sheets against ROM writes. They do not
// declare native pointer rows or authorize a source publication. The producer's
// spec path is provenance in the manifest namespace; it is never opened here.
absl::StatusOr<std::vector<uint32_t>> ParseSourceGraphicsReservationIds(
    const Json& source) {
  constexpr const char* kSection = "source_sprite_sheets";
  if (!source.is_object() || !source.contains("schema_version") ||
      !source["schema_version"].is_number_integer() ||
      source["schema_version"] != 1 || !source.contains("spec") ||
      !source["spec"].is_string() ||
      source["spec"].get<std::string>().empty() ||
      source["spec"].get<std::string>().find('\0') != std::string::npos ||
      !source.contains("global_sheet_ids") ||
      !source["global_sheet_ids"].is_array()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s requires integer schema_version 1, nonempty spec "
                        "provenance and global_sheet_ids array",
                        kSection));
  }
  // The generator records its source digest and packing report here. Only
  // global_sheet_ids declares the reservations used by this reader.
  constexpr std::array<absl::string_view, 14> kAllowedKeys = {
      "schema_version",      "spec",
      "spec_sha256",         "generated_include",
      "feature_flag",        "sprite_sheet_ids",
      "global_sheet_ids",    "world_sheet_ids",
      "global_only_ids",     "owned_region",
      "global_region",       "global_overflow_region",
      "global_spill_region", "window_region"};
  for (const auto& item : source.items()) {
    if (std::find(kAllowedKeys.begin(), kAllowedKeys.end(), item.key()) ==
        kAllowedKeys.end()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s contains unknown key '%s'", kSection, item.key()));
    }
  }
  if (source.contains("generated_include")) {
    if (!source["generated_include"].is_string() ||
        source["generated_include"].get<std::string>().empty() ||
        source["generated_include"].get<std::string>().find('\0') !=
            std::string::npos) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s.generated_include must be a nonempty string", kSection));
    }
  }
  if (source.contains("feature_flag") && !source["feature_flag"].is_null()) {
    if (!source["feature_flag"].is_string() ||
        source["feature_flag"].get<std::string>().find('\0') !=
            std::string::npos) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.feature_flag must be a string", kSection));
    }
  }

  std::vector<uint32_t> ids;
  size_t index = 0;
  for (const Json& value : source["global_sheet_ids"]) {
    uint32_t id = 0;
    ASSIGN_OR_RETURN(
        id,
        ParseStrictHexValue(
            value, absl::StrFormat("%s.global_sheet_ids[%zu]", kSection, index),
            /*maximum=*/0xFE));
    if (std::find(ids.begin(), ids.end(), id) != ids.end()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s.global_sheet_ids contains duplicate sheet 0x%02X", kSection, id));
    }
    ids.push_back(id);
    ++index;
  }

  if (source.contains("global_only_ids")) {
    const Json& global_only = source["global_only_ids"];
    if (!global_only.is_array()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.global_only_ids must be an array", kSection));
    }
    std::vector<uint32_t> global_ids;
    size_t g_index = 0;
    for (const Json& value : global_only) {
      uint32_t id = 0;
      ASSIGN_OR_RETURN(
          id, ParseStrictHexValue(
                  value,
                  absl::StrFormat("%s.global_only_ids[%zu]", kSection, g_index),
                  /*maximum=*/kLegacyGraphicsSheetCount - 1));
      if (std::find(global_ids.begin(), global_ids.end(), id) !=
          global_ids.end()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s.global_only_ids contains duplicate sheet 0x%02X", kSection,
            id));
      }
      global_ids.push_back(id);
      ++g_index;
    }
  }

  if (source.contains("world_sheet_ids")) {
    const Json& world_map = source["world_sheet_ids"];
    if (!world_map.is_object()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.world_sheet_ids must be an object", kSection));
    }
    for (const auto& [world_key, list] : world_map.items()) {
      if (world_key != "0" && world_key != "1" && world_key != "2" &&
          world_key != "3" && world_key != "4") {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s.world_sheet_ids has invalid world key '%s' (expected 0-4)",
            kSection, world_key));
      }
      if (!list.is_array()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s.world_sheet_ids.%s must be an array", kSection, world_key));
      }
      std::vector<uint32_t> world_ids;
      size_t w_index = 0;
      for (const Json& value : list) {
        const auto field = absl::StrFormat("%s.world_sheet_ids.%s[%zu]",
                                           kSection, world_key, w_index);
        uint32_t id = 0;
        ASSIGN_OR_RETURN(id,
                         ParseStrictHexValue(value, field, /*maximum=*/0xFE));
        if (id < kLegacyGraphicsSheetCount) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "%s sheet 0x%02X must be >= 0x%02X", field, id,
              static_cast<unsigned>(kLegacyGraphicsSheetCount)));
        }
        if (std::find(world_ids.begin(), world_ids.end(), id) !=
            world_ids.end()) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "%s.world_sheet_ids.%s contains duplicate sheet 0x%02X", kSection,
              world_key, id));
        }
        world_ids.push_back(id);
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
          ids.push_back(id);
        }
        ++w_index;
      }
    }
  }
  return ids;
}

absl::StatusOr<GraphicsSheetLayout> ParseGraphicsSheetLayout(
    const Json& root, int manifest_version,
    const std::unordered_map<DungeonStreamType, DungeonStreamLayout>&
        dungeon_stream_layouts) {
  constexpr const char* kSection = "graphics_sheet_regions";
  GraphicsSheetLayout layout;
  if (!root.contains(kSection)) {
    return layout;
  }
  if (manifest_version < 3) {
    return absl::InvalidArgumentError(
        "graphics_sheet_regions requires manifest_version 3 or newer");
  }

  const Json& section = root[kSection];
  if (!section.is_object() || section.empty()) {
    return absl::InvalidArgumentError(
        "graphics_sheet_regions must be a non-empty object");
  }
  for (const auto& item : section.items()) {
    if (item.key() != "allocation_regions" && item.key() != "reserved_sheets" &&
        item.key() != "description" && item.key() != "pointer_layout") {
      return absl::InvalidArgumentError(absl::StrFormat(
          "graphics_sheet_regions contains unknown key '%s'", item.key()));
    }
  }

  if (section.contains("pointer_layout")) {
    ASSIGN_OR_RETURN(layout.pointer_layout, ParseGraphicsSheetPointerLayout(
                                                section["pointer_layout"]));
  }

  if (section.contains("allocation_regions")) {
    ASSIGN_OR_RETURN(
        layout.allocation_regions,
        ParseAddressRanges(section, "allocation_regions", kSection));

    // Graphics relocation and dungeon stream allocation must never hand out
    // the same bytes.
    std::vector<NamedPcRange> ranges;
    for (size_t index = 0; index < layout.allocation_regions.size(); ++index) {
      const auto& range = layout.allocation_regions[index];
      ranges.push_back(
          {SnesToPc(range.start), SnesToPc(range.end),
           absl::StrFormat("%s.allocation_regions[%zu]", kSection, index)});
    }
    for (const auto& [stream, stream_layout] : dungeon_stream_layouts) {
      for (size_t index = 0; index < stream_layout.data_regions.size();
           ++index) {
        const auto& range = stream_layout.data_regions[index];
        ranges.push_back(
            {SnesToPc(range.start), SnesToPc(range.end),
             absl::StrFormat("dungeon_stream_regions.%s."
                             "data_regions[%zu]",
                             DungeonStreamTypeToString(stream), index)});
      }
    }
    RETURN_IF_ERROR(ValidateDisjointRanges(
        std::move(ranges), "graphics allocation and dungeon stream ranges"));
  }

  if (section.contains("reserved_sheets")) {
    const Json& reserved = section["reserved_sheets"];
    if (!reserved.is_array()) {
      return absl::InvalidArgumentError(
          "graphics_sheet_regions.reserved_sheets must be an array");
    }
    const uint32_t native_count =
        layout.pointer_layout.has_value()
            ? layout.pointer_layout->usable_sheet_count
            : kLegacyGraphicsSheetCount;
    std::optional<std::vector<uint32_t>> source_ids;
    size_t index = 0;
    for (const Json& value : reserved) {
      const auto field =
          absl::StrFormat("graphics_sheet_regions.reserved_sheets[%zu]", index);
      uint32_t sheet = 0;
      ASSIGN_OR_RETURN(sheet,
                       ParseStrictHexValue(value, field, /*maximum=*/0xFE));
      if (sheet >= native_count) {
        if (!root.contains("source_sprite_sheets")) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "%s exceeds native graphics rows without a source declaration",
              field));
        }
        if (!source_ids) {
          ASSIGN_OR_RETURN(source_ids, ParseSourceGraphicsReservationIds(
                                           root["source_sprite_sheets"]));
        }
        if (std::find(source_ids->begin(), source_ids->end(), sheet) ==
            source_ids->end()) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "%s is not declared by source_sprite_sheets.global_sheet_ids",
              field));
        }
      }
      layout.reserved_sheets.push_back(static_cast<uint16_t>(sheet));
      ++index;
    }
  }
  return layout;
}

absl::StatusOr<std::optional<GraphicsSheetWindowManifest>>
ParseGraphicsSheetWindow(const Json& root, int manifest_version) {
  constexpr const char* kSection = "graphics_sheet_window";
  if (!root.contains(kSection)) {
    return std::optional<GraphicsSheetWindowManifest>{std::nullopt};
  }
  if (manifest_version < 3) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s requires manifest_version 3 or newer", kSection));
  }
  const Json& section = root[kSection];
  if (!section.is_object()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an object", kSection));
  }
  constexpr std::array<absl::string_view, 16> kAllowedKeys = {
      "schema_version",   "header_magic",
      "header_version",   "header_snes",
      "header_pc",        "header_size",
      "window_base",      "window_count",
      "default_sheet_id", "world_count",
      "plane_stride",     "window_tables_snes",
      "window_tables_pc", "window_tables_size",
      "layout",           "worlds"};
  for (const auto& item : section.items()) {
    if (std::find(kAllowedKeys.begin(), kAllowedKeys.end(), item.key()) ==
        kAllowedKeys.end()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s contains unknown key '%s'", kSection, item.key()));
    }
  }
  for (absl::string_view required : kAllowedKeys) {
    if (!section.contains(required)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.%s is required", kSection, required));
    }
  }

  GraphicsSheetWindowManifest parsed;
  ASSIGN_OR_RETURN(parsed.schema_version,
                   ParseBoundedNonnegativeInteger(
                       section["schema_version"],
                       "graphics_sheet_window.schema_version", 10));
  if (parsed.schema_version != 1) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.schema_version must be integer 1");
  }

  if (!section["header_magic"].is_string()) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.header_magic must be a string");
  }
  parsed.header_magic = section["header_magic"].get<std::string>();
  if (parsed.header_magic.size() != 4 ||
      static_cast<uint8_t>(parsed.header_magic[0]) != 0x4F ||
      static_cast<uint8_t>(parsed.header_magic[1]) != 0x4F ||
      static_cast<uint8_t>(parsed.header_magic[2]) != 0x53 ||
      static_cast<uint8_t>(parsed.header_magic[3]) != 0x47) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.header_magic must be the 4-byte 'OOSG' "
        "signature");
  }

  ASSIGN_OR_RETURN(parsed.header_version,
                   ParseBoundedNonnegativeInteger(
                       section["header_version"],
                       "graphics_sheet_window.header_version", 10));
  if (parsed.header_version != 1 && parsed.header_version != 2) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.header_version must be integer 1 or 2");
  }

  ASSIGN_OR_RETURN(parsed.header_snes,
                   ParseLoRomAddress(section, "header_snes", kSection));
  ASSIGN_OR_RETURN(parsed.header_pc,
                   ParseStrictHexValue(section["header_pc"],
                                       "graphics_sheet_window.header_pc",
                                       /*maximum=*/0xFFFFFF));
  if (SnesToPc(parsed.header_snes) != parsed.header_pc) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "graphics_sheet_window.header_snes ($%06X -> PC 0x%06X) does not match "
        "header_pc (0x%06X)",
        parsed.header_snes, SnesToPc(parsed.header_snes), parsed.header_pc));
  }

  ASSIGN_OR_RETURN(
      const int header_size_int,
      ParseBoundedNonnegativeInteger(section["header_size"],
                                     "graphics_sheet_window.header_size", 256));
  if (header_size_int != 32) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.header_size must be integer 32");
  }
  parsed.header_size = static_cast<uint32_t>(header_size_int);

  ASSIGN_OR_RETURN(const uint32_t window_base_u32,
                   ParseStrictHexValue(section["window_base"],
                                       "graphics_sheet_window.window_base",
                                       /*maximum=*/0xFE));
  if (window_base_u32 != kLegacyGraphicsSheetCount) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.window_base must be 0xDF");
  }
  parsed.window_base = static_cast<uint16_t>(window_base_u32);

  ASSIGN_OR_RETURN(
      const int window_count_int,
      ParseBoundedNonnegativeInteger(
          section["window_count"], "graphics_sheet_window.window_count", 256));
  if (window_count_int != 32) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.window_count must be integer 32");
  }
  parsed.window_count = static_cast<uint16_t>(window_count_int);

  ASSIGN_OR_RETURN(const uint32_t default_sheet_u32,
                   ParseStrictHexValue(section["default_sheet_id"],
                                       "graphics_sheet_window.default_sheet_id",
                                       /*maximum=*/0xFF));
  if (default_sheet_u32 != 0xFFu) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.default_sheet_id must be 0xFF");
  }
  parsed.default_sheet_id = static_cast<uint16_t>(default_sheet_u32);

  ASSIGN_OR_RETURN(
      const int world_count_int,
      ParseBoundedNonnegativeInteger(section["world_count"],
                                     "graphics_sheet_window.world_count", 16));
  // Version 1 has four worlds (lw, dw, special, dungeon); version 2 adds a
  // fifth (minish) and a world-select block.
  const int expected_world_count = parsed.header_version == 2 ? 5 : 4;
  if (world_count_int != expected_world_count) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "graphics_sheet_window.world_count must be integer %d for "
        "header_version %d",
        expected_world_count, parsed.header_version));
  }
  parsed.world_count = static_cast<uint8_t>(world_count_int);

  ASSIGN_OR_RETURN(
      const int plane_stride_int,
      ParseBoundedNonnegativeInteger(
          section["plane_stride"], "graphics_sheet_window.plane_stride", 4096));
  if (plane_stride_int != parsed.window_count * parsed.world_count) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "graphics_sheet_window.plane_stride must equal window_count * "
        "world_count (%d)",
        parsed.window_count * parsed.world_count));
  }
  parsed.plane_stride = static_cast<uint16_t>(plane_stride_int);

  ASSIGN_OR_RETURN(parsed.window_tables_snes,
                   ParseLoRomAddress(section, "window_tables_snes", kSection));
  ASSIGN_OR_RETURN(parsed.window_tables_pc,
                   ParseStrictHexValue(section["window_tables_pc"],
                                       "graphics_sheet_window.window_tables_pc",
                                       /*maximum=*/0xFFFFFF));
  if (SnesToPc(parsed.window_tables_snes) != parsed.window_tables_pc) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "graphics_sheet_window.window_tables_snes ($%06X -> PC 0x%06X) does "
        "not match window_tables_pc (0x%06X)",
        parsed.window_tables_snes, SnesToPc(parsed.window_tables_snes),
        parsed.window_tables_pc));
  }

  ASSIGN_OR_RETURN(const int window_tables_size_int,
                   ParseBoundedNonnegativeInteger(
                       section["window_tables_size"],
                       "graphics_sheet_window.window_tables_size", 0x8000));
  if (window_tables_size_int != 3 * parsed.plane_stride) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "graphics_sheet_window.window_tables_size must equal 3 * plane_stride "
        "(%d)",
        3 * parsed.plane_stride));
  }
  parsed.window_tables_size = static_cast<uint32_t>(window_tables_size_int);
  if ((parsed.window_tables_snes & 0xFFFFu) + parsed.window_tables_size >
      0x10000u) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.window_tables_snes crosses a LoROM bank "
        "boundary");
  }
  if ((parsed.header_snes & 0xFFFFu) + parsed.header_size > 0x10000u) {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.header_snes crosses a LoROM bank boundary");
  }
  RETURN_IF_ERROR(ValidateDisjointRanges(
      {{parsed.header_pc, parsed.header_pc + parsed.header_size,
        "graphics_sheet_window.header_pc"},
       {parsed.window_tables_pc,
        parsed.window_tables_pc + parsed.window_tables_size,
        "graphics_sheet_window.window_tables_pc"}},
      "graphics_sheet_window spans"));

  if (!section["layout"].is_string() || section["layout"] != "plane_soa") {
    return absl::InvalidArgumentError(
        "graphics_sheet_window.layout must be 'plane_soa'");
  }
  parsed.layout = "plane_soa";

  const Json& worlds = section["worlds"];
  if (!worlds.is_array() || worlds.size() != parsed.world_count) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "graphics_sheet_window.worlds must be an array of %d objects",
        parsed.world_count));
  }
  std::array<bool, 5> seen_worlds{};
  constexpr std::array<absl::string_view, 4> kWorldKeys = {
      "id", "name", "selector", "reserved_sheets"};
  for (size_t w_idx = 0; w_idx < worlds.size(); ++w_idx) {
    const Json& world_json = worlds[w_idx];
    const std::string world_path =
        absl::StrFormat("graphics_sheet_window.worlds[%zu]", w_idx);
    if (!world_json.is_object()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s must be an object", world_path));
    }
    for (const auto& item : world_json.items()) {
      if (std::find(kWorldKeys.begin(), kWorldKeys.end(), item.key()) ==
          kWorldKeys.end()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s contains unknown key '%s'", world_path, item.key()));
      }
    }
    for (absl::string_view req : kWorldKeys) {
      if (!world_json.contains(req)) {
        return absl::InvalidArgumentError(
            absl::StrFormat("%s.%s is required", world_path, req));
      }
    }
    GraphicsSheetWindowWorldManifest world;
    ASSIGN_OR_RETURN(world.id, ParseBoundedNonnegativeInteger(
                                   world_json["id"], world_path + ".id",
                                   parsed.world_count - 1));
    if (seen_worlds[static_cast<size_t>(world.id)]) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "graphics_sheet_window.worlds has duplicate world id %d", world.id));
    }
    seen_worlds[static_cast<size_t>(world.id)] = true;
    if (!world_json["name"].is_string() ||
        world_json["name"].get<std::string>().empty() ||
        world_json["name"].get<std::string>().find('\0') != std::string::npos) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.name must be a nonempty string", world_path));
    }
    world.name = world_json["name"].get<std::string>();
    if (!world_json["selector"].is_string() ||
        world_json["selector"].get<std::string>().empty() ||
        world_json["selector"].get<std::string>().find('\0') !=
            std::string::npos) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.selector must be a nonempty string", world_path));
    }
    world.selector = world_json["selector"].get<std::string>();

    const Json& reserved = world_json["reserved_sheets"];
    if (!reserved.is_array()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.reserved_sheets must be an array", world_path));
    }
    for (size_t s_idx = 0; s_idx < reserved.size(); ++s_idx) {
      uint32_t sheet = 0;
      ASSIGN_OR_RETURN(
          sheet, ParseStrictHexValue(reserved[s_idx],
                                     absl::StrFormat("%s.reserved_sheets[%zu]",
                                                     world_path, s_idx),
                                     /*maximum=*/0xFE));
      if (sheet < parsed.window_base) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s.reserved_sheets[%zu] (0x%02X) must be in 0xDF-0xFE", world_path,
            s_idx, sheet));
      }
      if (std::find(world.reserved_sheets.begin(), world.reserved_sheets.end(),
                    static_cast<uint16_t>(sheet)) !=
          world.reserved_sheets.end()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "%s.reserved_sheets contains duplicate sheet 0x%02X", world_path,
            sheet));
      }
      world.reserved_sheets.push_back(static_cast<uint16_t>(sheet));
    }
    parsed.worlds.push_back(std::move(world));
  }
  return std::optional<GraphicsSheetWindowManifest>{std::move(parsed)};
}

absl::StatusOr<uint32_t> ParseExpandedLoRomAddress(const Json& object,
                                                   const std::string& key,
                                                   const std::string& path) {
  if (!object.contains(key) || !object[key].is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.%s must be a hexadecimal string", path, key));
  }
  std::string raw = object[key].get<std::string>();
  const size_t colon = raw.find(':');
  if (colon != std::string::npos) {
    // Allow "$BB:OOOO" or "0xBB:OOOO" in addition to contiguous "$BBOOOO".
    if (raw.find(':', colon + 1) != std::string::npos ||
        raw.size() - colon - 1 != 4) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s.%s contains malformed SNES bank:offset '%s'", path, key, raw));
    }
    raw.erase(colon, 1);
  }
  Json normalized = Json::object();
  normalized[key] = std::move(raw);
  return ParseLoRomAddress(normalized, key, path);
}

bool IsLowercaseSha256Hex(absl::string_view value) {
  if (value.size() != 64) {
    return false;
  }
  for (const unsigned char ch : value) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return false;
    }
  }
  return true;
}

absl::StatusOr<std::optional<ExpandedEntityManifest>>
ParseExpandedEntitySection(const Json& root, absl::string_view section_name,
                           absl::string_view expected_magic,
                           std::optional<uint8_t> expected_opcode,
                           bool require_opcode) {
  const std::string section_str(section_name);
  if (!root.contains(section_str)) {
    return std::optional<ExpandedEntityManifest>{};
  }
  const Json& section = root[section_str];
  if (!section.is_object()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an object", section_str));
  }

  constexpr std::array<absl::string_view, 6> kAllowedKeys = {
      "schema_version", "header_magic", "header_snes",
      "opcode",         "catalog_path", "catalog_sha256"};
  for (const auto& item : section.items()) {
    if (std::find(kAllowedKeys.begin(), kAllowedKeys.end(), item.key()) ==
        kAllowedKeys.end()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s contains unknown key '%s'", section_str, item.key()));
    }
  }
  for (absl::string_view required :
       {"schema_version", "header_magic", "header_snes", "catalog_path",
        "catalog_sha256"}) {
    if (!section.contains(required)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.%s is required", section_str, required));
    }
  }
  if (require_opcode && !section.contains("opcode")) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.opcode is required", section_str));
  }

  ExpandedEntityManifest parsed;
  ASSIGN_OR_RETURN(
      parsed.schema_version,
      ParseBoundedNonnegativeInteger(section["schema_version"],
                                     section_str + ".schema_version", 10));
  if (parsed.schema_version != 1) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.schema_version must be integer 1", section_str));
  }

  if (!section["header_magic"].is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.header_magic must be a string", section_str));
  }
  parsed.header_magic = section["header_magic"].get<std::string>();
  if (parsed.header_magic != expected_magic) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.header_magic must be '%s'", section_str, expected_magic));
  }

  ASSIGN_OR_RETURN(
      parsed.header_snes,
      ParseExpandedLoRomAddress(section, "header_snes", section_str));
  parsed.header_pc = SnesToPc(parsed.header_snes);

  if (section.contains("opcode")) {
    uint32_t opcode_u32 = 0;
    const Json& op_val = section["opcode"];
    if (op_val.is_string()) {
      ASSIGN_OR_RETURN(opcode_u32, ParseStrictHexValue(
                                       op_val, section_str + ".opcode", 0xFF));
    } else {
      ASSIGN_OR_RETURN(const int op_int,
                       ParseBoundedNonnegativeInteger(
                           op_val, section_str + ".opcode", 0xFF));
      opcode_u32 = static_cast<uint32_t>(op_int);
    }
    if (expected_opcode.has_value() && opcode_u32 != *expected_opcode) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s.opcode must be 0x%02X (got 0x%02X)", section_str,
                          *expected_opcode, opcode_u32));
    }
    parsed.opcode = static_cast<uint8_t>(opcode_u32);
    parsed.has_opcode = true;
  }

  if (!section["catalog_path"].is_string()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s.catalog_path must be a string", section_str));
  }
  parsed.catalog_path = section["catalog_path"].get<std::string>();
  RETURN_IF_ERROR(ValidateProjectRelativeSourcePath(
      parsed.catalog_path, section_str + ".catalog_path"));

  if (!section["catalog_sha256"].is_string() ||
      !IsLowercaseSha256Hex(section["catalog_sha256"].get<std::string>())) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s.catalog_sha256 must be 64 lowercase hex characters", section_str));
  }
  parsed.catalog_sha256 = section["catalog_sha256"].get<std::string>();

  return std::optional<ExpandedEntityManifest>{std::move(parsed)};
}

}  // namespace

void HackManifest::Reset() {
  loaded_ = false;
  lyra_private_reservation_.reset();
  manifest_version_ = 0;
  hack_name_.clear();
  total_hooks_ = 0;
  protected_regions_.clear();
  editor_managed_regions_.clear();
  owned_banks_.clear();
  room_tag_map_.clear();
  room_tags_.clear();
  feature_flag_map_.clear();
  feature_flags_.clear();
  sram_map_.clear();
  sram_variables_.clear();
  message_layout_ = MessageLayout{};
  minecart_track_layout_ = MinecartTrackLayout{};
  dungeon_stream_layouts_.clear();
  graphics_sheet_layout_ = GraphicsSheetLayout{};
  graphics_sheet_window_.reset();
  expanded_objects_.reset();
  expanded_doors_.reset();
  build_pipeline_ = BuildPipeline{};
  project_registry_ = ProjectRegistry{};
  oracle_progression_state_.reset();
}

absl::Status HackManifest::LoadFromFile(const std::string& filepath) {
  std::ifstream file(filepath);
  if (!file.is_open()) {
    return absl::NotFoundError("Could not open manifest: " + filepath);
  }
  std::stringstream buffer;
  buffer << file.rdbuf();
  return LoadFromString(buffer.str());
}

absl::Status HackManifest::LoadFromString(const std::string& json_content) {
  Reset();

  Json root;
  try {
    root = Json::parse(json_content);
  } catch (const std::exception& exc) {
    return absl::InvalidArgumentError(
        std::string("Failed to parse manifest JSON: ") + exc.what());
  }

  if (!root.is_object()) {
    return absl::InvalidArgumentError("Hack manifest root must be an object");
  }

  if (root.contains("lyra_private_reservation")) {
    // Fail closed: this private branch recognizes exactly the reviewed source
    // and geometry. JSON numbers are decimal PC offsets, never SNES addresses.
    try {
      const auto& v = root.at("lyra_private_reservation");
      const auto expected = PrivateLyraExactSaveReservation();
      if (!v.is_object() ||
          v.at("kind") != "lyra.private_exact_save_producer_reservation.v1" ||
          v.at("scope") != "private_candidate_only" ||
          !v.at("production_admission").is_boolean() ||
          v.at("production_admission") != false ||
          v.at("producer_transfer").at("from") !=
              "yaze.native_overworld_terrain" ||
          v.at("producer_transfer").at("to") !=
              "oracle.lyra_private_candidate" ||
          v.at("producer_transfer").at("native_terrain_policy") !=
              "refuse_changes" ||
          v.at("source_rom_sha256") != expected.source_rom_sha256) {
        return absl::InvalidArgumentError(
            "Invalid private Lyra producer transfer");
      }
      auto exact_numbers = [](const Json& value, const auto& expected_values) {
        if (!value.is_array() || value.size() != expected_values.size())
          return false;
        for (size_t i = 0; i < value.size(); ++i) {
          if (!value[i].is_number_integer() || value[i].is_boolean() ||
              value[i] != expected_values[i])
            return false;
        }
        return true;
      };
      if (!exact_numbers(v.at("tile32_id_range"), expected.tile32_id_range) ||
          !exact_numbers(v.at("stream_pc_range"), expected.stream_pc_range) ||
          !exact_numbers(v.at("dictionary_bases_pc"),
                         expected.dictionary_bases_pc) ||
          !v.at("packed_preimages").is_array() ||
          v.at("packed_preimages").size() != 4) {
        return absl::InvalidArgumentError(
            "Private Lyra reservation geometry mismatch");
      }
      for (size_t i = 0; i < 4; ++i) {
        const auto& p = v.at("packed_preimages")[i];
        if (!exact_numbers(p.at("pc"), expected.packed_preimages[i].pc) ||
            p.at("sha256") != expected.packed_preimages[i].sha256) {
          return absl::InvalidArgumentError(
              "Private Lyra packed preimage mismatch");
        }
      }
      const auto& p = v.at("stream_preimage");
      if (!exact_numbers(p.at("pc"), expected.stream_preimage.pc) ||
          p.at("sha256") != expected.stream_preimage.sha256) {
        return absl::InvalidArgumentError(
            "Private Lyra stream preimage mismatch");
      }
      lyra_private_reservation_ = expected;
    } catch (const std::exception&) {
      return absl::InvalidArgumentError("Malformed private Lyra reservation");
    }
  }

  ASSIGN_OR_RETURN(manifest_version_, ParseManifestVersion(root));
  hack_name_ = root.value("hack_name", "");

  std::vector<SnesAddressRange> editor_managed_regions;
  ASSIGN_OR_RETURN(editor_managed_regions,
                   ParseEditorManagedRegions(root, manifest_version_));

  std::unordered_map<DungeonStreamType, DungeonStreamLayout>
      dungeon_stream_layouts;
  ASSIGN_OR_RETURN(dungeon_stream_layouts, ParseDungeonStreamLayouts(root));

  GraphicsSheetLayout graphics_sheet_layout;
  ASSIGN_OR_RETURN(graphics_sheet_layout,
                   ParseGraphicsSheetLayout(root, manifest_version_,
                                            dungeon_stream_layouts));

  std::optional<GraphicsSheetWindowManifest> graphics_sheet_window;
  ASSIGN_OR_RETURN(graphics_sheet_window,
                   ParseGraphicsSheetWindow(root, manifest_version_));
  std::optional<ExpandedEntityManifest> expanded_objects;
  ASSIGN_OR_RETURN(expanded_objects,
                   ParseExpandedEntitySection(root, "expanded_objects", "OOSO",
                                              0xF7, /*require_opcode=*/true));
  std::optional<ExpandedEntityManifest> expanded_doors;
  ASSIGN_OR_RETURN(
      expanded_doors,
      ParseExpandedEntitySection(root, "expanded_doors", "OOSD", std::nullopt,
                                 /*require_opcode=*/false));
  if (graphics_sheet_window.has_value() &&
      root.contains("source_sprite_sheets")) {
    RETURN_IF_ERROR(
        ParseSourceGraphicsReservationIds(root["source_sprite_sheets"])
            .status());
  }

  ParsedProtectedRegions protected_regions;
  ASSIGN_OR_RETURN(protected_regions,
                   ParseProtectedRegions(root, manifest_version_));

  // Build pipeline
  if (root.contains("build_pipeline")) {
    auto& pipeline = root["build_pipeline"];
    build_pipeline_.dev_rom = pipeline.value("dev_rom", "");
    build_pipeline_.patched_rom = pipeline.value("patched_rom", "");
    build_pipeline_.assembler = pipeline.value("assembler", "");
    build_pipeline_.entry_point = pipeline.value("entry_point", "");
    build_pipeline_.build_script = pipeline.value("build_script", "");
  }

  // Owned banks
  if (root.contains("owned_banks") && root["owned_banks"].contains("banks")) {
    for (auto& bank_json : root["owned_banks"]["banks"]) {
      OwnedBank bank;
      uint32_t bank_u32 = 0;
      ASSIGN_OR_RETURN(bank_u32,
                       ParseHexAddress(bank_json.value("bank", "0x00")));
      bank.bank = static_cast<uint8_t>(bank_u32 & 0xFF);
      if (bank.bank >= 0x80) {
        bank.bank &= 0x7F;
      }
      ASSIGN_OR_RETURN(bank.bank_start, ParseHexAddress(bank_json.value(
                                            "bank_start", "0x000000")));
      ASSIGN_OR_RETURN(bank.bank_end, ParseHexAddress(bank_json.value(
                                          "bank_end", "0x000000")));
      bank.bank_start = NormalizeSnesAddress(bank.bank_start);
      bank.bank_end = NormalizeSnesAddress(bank.bank_end);
      ASSIGN_OR_RETURN(bank.ownership, ParseOwnership(bank_json.value(
                                           "ownership", "asm_owned")));
      bank.ownership_note = bank_json.value("ownership_note", "");
      owned_banks_[bank.bank] = bank;
    }
  }

  // Room tags
  if (root.contains("room_tags") && root["room_tags"].contains("tags")) {
    for (auto& tag_json : root["room_tags"]["tags"]) {
      RoomTagEntry tag;
      uint32_t tag_id_u32 = 0;
      ASSIGN_OR_RETURN(tag_id_u32,
                       ParseHexAddress(tag_json.value("tag_id", "0x00")));
      tag.tag_id = static_cast<uint8_t>(tag_id_u32 & 0xFF);
      ASSIGN_OR_RETURN(tag.address,
                       ParseHexAddress(tag_json.value("address", "0x000000")));
      tag.address = NormalizeSnesAddress(tag.address);
      tag.name = tag_json.value("name", "");
      tag.purpose = tag_json.value("purpose", "");
      tag.source = tag_json.value("source", "");
      tag.feature_flag = tag_json.value("feature_flag", "");
      tag.enabled = tag_json.value("enabled", true);
      room_tag_map_[tag.tag_id] = tag;
      room_tags_.push_back(tag);
    }
  }

  // Feature flags
  if (root.contains("feature_flags") &&
      root["feature_flags"].contains("flags")) {
    for (auto& flag_json : root["feature_flags"]["flags"]) {
      FeatureFlag flag;
      flag.name = flag_json.value("name", "");
      flag.value = flag_json.value("value", 0);
      flag.enabled = flag_json.value("enabled", false);
      flag.source = flag_json.value("source", "");
      feature_flag_map_[flag.name] = flag;
      feature_flags_.push_back(flag);
    }
  }

  // SRAM variables
  if (root.contains("sram") && root["sram"].contains("variables")) {
    for (auto& var_json : root["sram"]["variables"]) {
      SramVariable var;
      var.name = var_json.value("name", "");
      ASSIGN_OR_RETURN(var.address,
                       ParseHexAddress(var_json.value("address", "0x000000")));
      var.purpose = var_json.value("purpose", "");
      sram_map_[var.address] = var;
      sram_variables_.push_back(var);
    }
  }

  // Message layout
  if (root.contains("messages")) {
    auto& msg = root["messages"];
    if (!msg.is_object()) {
      return absl::InvalidArgumentError("messages must be an object");
    }
    if (msg.contains("hook_address") && msg["hook_address"].is_string()) {
      ASSIGN_OR_RETURN(message_layout_.hook_address,
                       ParseHexAddress(msg["hook_address"].get<std::string>()));
      message_layout_.hook_address =
          NormalizeSnesAddress(message_layout_.hook_address);
    }
    if (msg.contains("data_start")) {
      ASSIGN_OR_RETURN(message_layout_.data_start,
                       ParseHexAddress(msg.value("data_start", "0x000000")));
      message_layout_.data_start =
          NormalizeSnesAddress(message_layout_.data_start);
    }
    if (msg.contains("data_end")) {
      ASSIGN_OR_RETURN(message_layout_.data_end,
                       ParseHexAddress(msg.value("data_end", "0x000000")));
      message_layout_.data_end = NormalizeSnesAddress(message_layout_.data_end);
    }
    if (msg.contains("vanilla_count")) {
      ASSIGN_OR_RETURN(
          message_layout_.vanilla_count,
          ParseBoundedNonnegativeInteger(
              msg["vanilla_count"], "messages.vanilla_count",
              static_cast<uint64_t>(std::numeric_limits<int>::max())));
    } else {
      message_layout_.vanilla_count = 397;
    }
    if (msg.contains("expanded_range")) {
      auto& expanded = msg["expanded_range"];
      if (!expanded.is_object()) {
        return absl::InvalidArgumentError(
            "messages.expanded_range must be an object");
      }
      uint32_t first_id = 0;
      uint32_t last_id = 0;
      ASSIGN_OR_RETURN(first_id,
                       ParseHexAddress(expanded.value("first", "0x000")));
      ASSIGN_OR_RETURN(last_id,
                       ParseHexAddress(expanded.value("last", "0x000")));
      message_layout_.first_expanded_id =
          static_cast<uint16_t>(first_id & 0xFFFF);
      message_layout_.last_expanded_id =
          static_cast<uint16_t>(last_id & 0xFFFF);
      if (expanded.contains("count")) {
        constexpr uint64_t kMaximumExpandedMessageCount =
            static_cast<uint64_t>(std::numeric_limits<uint16_t>::max()) + 1;
        ASSIGN_OR_RETURN(message_layout_.expanded_count,
                         ParseBoundedNonnegativeInteger(
                             expanded["count"], "messages.expanded_range.count",
                             kMaximumExpandedMessageCount));
      } else {
        message_layout_.expanded_count = 0;
      }
    }
    if (msg.contains("source")) {
      const auto& source = msg["source"];
      if (!source.is_object()) {
        return absl::InvalidArgumentError("messages.source must be an object");
      }
      constexpr std::array<absl::string_view, 4> kSourceKeys = {
          "format", "version", "canonical_bundle_path",
          "generated_asm_include_path"};
      for (const auto& item : source.items()) {
        if (std::find(kSourceKeys.begin(), kSourceKeys.end(), item.key()) ==
            kSourceKeys.end()) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "messages.source contains unknown field '%s'", item.key()));
        }
      }
      for (absl::string_view key : kSourceKeys) {
        if (!source.contains(key)) {
          return absl::InvalidArgumentError(
              absl::StrFormat("messages.source.%s is required", key));
        }
      }
      if (!source["format"].is_string() ||
          source["format"].get<std::string>() != "yaze-message-bundle") {
        return absl::InvalidArgumentError(
            "messages.source.format must be 'yaze-message-bundle'");
      }
      int source_version = 0;
      auto source_version_or = ParseBoundedNonnegativeInteger(
          source["version"], "messages.source.version",
          static_cast<uint64_t>(std::numeric_limits<int>::max()));
      if (!source_version_or.ok() || *source_version_or != 1) {
        return absl::InvalidArgumentError(
            "messages.source.version must be integer 1");
      }
      source_version = *source_version_or;
      if (!source["canonical_bundle_path"].is_string() ||
          source["canonical_bundle_path"].get<std::string>().empty()) {
        return absl::InvalidArgumentError(
            "messages.source.canonical_bundle_path must be a non-empty "
            "string");
      }
      if (!source["generated_asm_include_path"].is_string() ||
          source["generated_asm_include_path"].get<std::string>().empty()) {
        return absl::InvalidArgumentError(
            "messages.source.generated_asm_include_path must be a non-empty "
            "string");
      }
      message_layout_.source = MessageLayout::Source{
          .format = source["format"].get<std::string>(),
          .version = source_version,
          .canonical_bundle_path =
              source["canonical_bundle_path"].get<std::string>(),
          .generated_asm_include_path =
              source["generated_asm_include_path"].get<std::string>(),
      };
    }
  }

  // Minecart track source contract
  if (root.contains("minecart_tracks")) {
    const auto& minecart_tracks = root["minecart_tracks"];
    if (!minecart_tracks.is_object()) {
      return absl::InvalidArgumentError("minecart_tracks must be an object");
    }
    constexpr std::array<absl::string_view, 1> kMinecartTrackKeys = {"source"};
    for (const auto& item : minecart_tracks.items()) {
      if (std::find(kMinecartTrackKeys.begin(), kMinecartTrackKeys.end(),
                    item.key()) == kMinecartTrackKeys.end()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "minecart_tracks contains unknown field '%s'", item.key()));
      }
    }
    if (!minecart_tracks.contains("source")) {
      return absl::InvalidArgumentError(
          "minecart_tracks.source is required when minecart_tracks is present");
    }

    const auto& source = minecart_tracks["source"];
    if (!source.is_object()) {
      return absl::InvalidArgumentError(
          "minecart_tracks.source must be an object");
    }
    constexpr std::array<absl::string_view, 3> kSourceKeys = {
        "format", "version", "path"};
    for (const auto& item : source.items()) {
      if (std::find(kSourceKeys.begin(), kSourceKeys.end(), item.key()) ==
          kSourceKeys.end()) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "minecart_tracks.source contains unknown field '%s'", item.key()));
      }
    }
    for (absl::string_view key : kSourceKeys) {
      if (!source.contains(key)) {
        return absl::InvalidArgumentError(
            absl::StrFormat("minecart_tracks.source.%s is required", key));
      }
    }
    if (!source["format"].is_string() ||
        source["format"].get<std::string>() != "yaze-minecart-track-table") {
      return absl::InvalidArgumentError(
          "minecart_tracks.source.format must be "
          "'yaze-minecart-track-table'");
    }
    const auto source_version_or = ParseBoundedNonnegativeInteger(
        source["version"], "minecart_tracks.source.version",
        static_cast<uint64_t>(std::numeric_limits<int>::max()));
    if (!source_version_or.ok() || *source_version_or != 1) {
      return absl::InvalidArgumentError(
          "minecart_tracks.source.version must be integer 1");
    }
    if (!source["path"].is_string()) {
      return absl::InvalidArgumentError(
          "minecart_tracks.source.path must be a string");
    }
    const std::string source_path = source["path"].get<std::string>();
    RETURN_IF_ERROR(ValidateProjectRelativeSourcePath(
        source_path, "minecart_tracks.source.path"));
    minecart_track_layout_.source = MinecartTrackLayout::Source{
        .format = source["format"].get<std::string>(),
        .version = *source_version_or,
        .path = source_path,
    };
  }

  total_hooks_ = protected_regions.total_hooks;
  protected_regions_ = std::move(protected_regions.regions);
  editor_managed_regions_ = std::move(editor_managed_regions);
  dungeon_stream_layouts_ = std::move(dungeon_stream_layouts);
  graphics_sheet_layout_ = std::move(graphics_sheet_layout);
  graphics_sheet_window_ = std::move(graphics_sheet_window);
  expanded_objects_ = std::move(expanded_objects);
  expanded_doors_ = std::move(expanded_doors);
  loaded_ = true;
  return absl::OkStatus();
}

AddressOwnership HackManifest::ClassifyAddress(uint32_t address) const {
  if (!loaded_)
    return AddressOwnership::kVanillaSafe;

  address = NormalizeSnesAddress(address);

  // Explicit hooks always win, including hooks that overlap an exact
  // editor-managed exemption inside an ASM-owned bank.
  if (IsProtected(address)) {
    return AddressOwnership::kHookPatched;
  }

  if (IsEditorManaged(address)) {
    return AddressOwnership::kVanillaSafe;
  }

  const uint8_t bank = static_cast<uint8_t>((address >> 16) & 0xFF);
  const auto bank_it = owned_banks_.find(bank);
  if (bank_it != owned_banks_.end()) {
    return bank_it->second.ownership;
  }

  return AddressOwnership::kVanillaSafe;
}

bool HackManifest::IsWriteOverwritten(uint32_t address) const {
  const AddressOwnership ownership = ClassifyAddress(address);
  return ownership == AddressOwnership::kHookPatched ||
         ownership == AddressOwnership::kAsmOwned ||
         ownership == AddressOwnership::kAsmExpansion;
}

const ProtectedRegion* HackManifest::FindProtectedRegion(
    uint32_t address) const {
  address = NormalizeSnesAddress(address);

  // Start with the last possible region, then walk backwards so nested or
  // overlapping protected regions cannot hide an earlier containing hook.
  const auto upper = std::upper_bound(
      protected_regions_.begin(), protected_regions_.end(), address,
      [](uint32_t addr, const ProtectedRegion& region) {
        return addr < region.start;
      });

  for (auto iter = std::make_reverse_iterator(upper);
       iter != protected_regions_.rend(); ++iter) {
    if (address >= iter->start && address < iter->end) {
      return &*iter;
    }
  }
  return nullptr;
}

bool HackManifest::IsProtected(uint32_t address) const {
  return FindProtectedRegion(address) != nullptr;
}

bool HackManifest::IsEditorManaged(uint32_t address) const {
  address = NormalizeSnesAddress(address);
  const auto upper = std::upper_bound(
      editor_managed_regions_.begin(), editor_managed_regions_.end(), address,
      [](uint32_t addr, const SnesAddressRange& region) {
        return addr < region.start;
      });
  if (upper == editor_managed_regions_.begin()) {
    return false;
  }
  const SnesAddressRange& region = *std::prev(upper);
  return region.start <= address && address < region.end;
}

std::optional<AddressOwnership> HackManifest::GetBankOwnership(
    uint8_t bank) const {
  if (bank >= 0x80) {
    bank &= 0x7F;
  }
  auto iter = owned_banks_.find(bank);
  if (iter == owned_banks_.end())
    return std::nullopt;
  return iter->second.ownership;
}

std::string HackManifest::GetRoomTagLabel(uint8_t tag_id) const {
  auto iter = room_tag_map_.find(tag_id);
  if (iter == room_tag_map_.end())
    return "";
  return iter->second.name;
}

std::optional<RoomTagEntry> HackManifest::GetRoomTag(uint8_t tag_id) const {
  auto iter = room_tag_map_.find(tag_id);
  if (iter == room_tag_map_.end())
    return std::nullopt;
  return iter->second;
}

bool HackManifest::IsFeatureEnabled(const std::string& flag_name) const {
  auto iter = feature_flag_map_.find(flag_name);
  if (iter == feature_flag_map_.end())
    return false;
  return iter->second.enabled;
}

std::vector<WriteConflict> HackManifest::AnalyzeWriteRanges(
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges) const {
  std::vector<WriteConflict> conflicts;
  if (!loaded_) {
    return conflicts;
  }

  for (const auto& range : ranges) {
    const uint32_t start = NormalizeSnesAddress(range.first);
    const uint32_t end = NormalizeSnesAddress(range.second);
    if (end <= start) {
      continue;
    }

    // Classify one segment at a time. Every possible ownership transition is
    // a boundary: bank edges, exact editor-managed edges, and hook edges.
    // This prevents a partially exempt write from bypassing an owned neighbor.
    std::vector<uint32_t> boundaries = {start, end};
    const uint64_t first_bank_boundary =
        (static_cast<uint64_t>(start) & 0xFF0000u) + 0x010000u;
    for (uint64_t boundary = first_bank_boundary; boundary < end;
         boundary += 0x010000u) {
      boundaries.push_back(static_cast<uint32_t>(boundary));
    }
    auto add_range_boundaries = [start, end, &boundaries](const auto& regions) {
      for (const auto& region : regions) {
        if (region.start < end && start < region.end) {
          boundaries.push_back(std::max(start, region.start));
          boundaries.push_back(std::min(end, region.end));
        }
      }
    };
    add_range_boundaries(editor_managed_regions_);
    add_range_boundaries(protected_regions_);

    std::sort(boundaries.begin(), boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end()),
                     boundaries.end());

    bool previous_was_conflict = false;
    AddressOwnership previous_ownership = AddressOwnership::kVanillaSafe;
    std::string previous_module;
    for (size_t index = 0; index + 1 < boundaries.size(); ++index) {
      const uint32_t segment_start = boundaries[index];
      if (segment_start >= boundaries[index + 1]) {
        continue;
      }

      const AddressOwnership ownership = ClassifyAddress(segment_start);
      if (!IsAsmOwned(ownership)) {
        previous_was_conflict = false;
        continue;
      }

      std::string module;
      if (ownership == AddressOwnership::kHookPatched) {
        if (const ProtectedRegion* protected_region =
                FindProtectedRegion(segment_start);
            protected_region != nullptr) {
          module = protected_region->module;
        }
      } else {
        const uint8_t bank = static_cast<uint8_t>((segment_start >> 16) & 0xFF);
        if (const auto bank_it = owned_banks_.find(bank);
            bank_it != owned_banks_.end()) {
          module = bank_it->second.ownership_note;
        }
      }

      if (!previous_was_conflict || ownership != previous_ownership ||
          module != previous_module) {
        conflicts.push_back({segment_start, ownership, module});
      }
      previous_was_conflict = true;
      previous_ownership = ownership;
      previous_module = std::move(module);
    }
  }

  return conflicts;
}

std::vector<WriteConflict> HackManifest::AnalyzePcWriteRanges(
    const std::vector<std::pair<uint32_t, uint32_t>>& pc_ranges) const {
  if (!loaded_) {
    return {};
  }

  std::vector<std::pair<uint32_t, uint32_t>> snes_ranges;
  snes_ranges.reserve(pc_ranges.size());

  for (const auto& range : pc_ranges) {
    uint32_t pc_start = range.first;
    const uint32_t pc_end = range.second;
    if (pc_end <= pc_start) {
      continue;
    }

    // Split at LoROM bank boundaries (0x8000 bytes per bank segment in PC
    // space). PcToSnes() is linear within these segments.
    while (pc_start < pc_end) {
      const uint32_t next_boundary = (pc_start & ~0x7FFFu) + 0x8000u;
      const uint32_t seg_end = std::min(pc_end, next_boundary);
      const uint32_t seg_len = seg_end - pc_start;
      const uint32_t snes_start = PcToSnes(pc_start);
      const uint32_t snes_end = snes_start + seg_len;
      snes_ranges.emplace_back(snes_start, snes_end);
      pc_start = seg_end;
    }
  }

  return AnalyzeWriteRanges(snes_ranges);
}

std::string HackManifest::GetSramVariableName(uint32_t address) const {
  auto iter = sram_map_.find(address);
  if (iter == sram_map_.end())
    return "";
  return iter->second.name;
}

bool HackManifest::IsExpandedMessage(uint16_t message_id) const {
  return message_id >= message_layout_.first_expanded_id &&
         message_id <= message_layout_.last_expanded_id;
}

const DungeonStreamLayout* HackManifest::GetDungeonStreamLayout(
    DungeonStreamType stream) const {
  const auto iter = dungeon_stream_layouts_.find(stream);
  return iter == dungeon_stream_layouts_.end() ? nullptr : &iter->second;
}

// ============================================================================
// Project Registry Loading
// ============================================================================

absl::Status HackManifest::LoadProjectRegistry(const std::string& code_folder) {
  namespace fs = std::filesystem;

  project_registry_ = ProjectRegistry{};
  fs::path base(code_folder);

  // Look for data files in Docs/Dev/Planning/ (generated output location)
  fs::path planning = base / "Docs" / "Dev" / "Planning";

  // ── Load dungeons.json ──────────────────────────────────────────────────
  fs::path dungeons_path = planning / "dungeons.json";
  if (fs::exists(dungeons_path)) {
    std::ifstream file(dungeons_path);
    if (file.is_open()) {
      std::stringstream buffer;
      buffer << file.rdbuf();
      try {
        Json root = Json::parse(buffer.str());
        if (root.contains("dungeons") && root["dungeons"].is_array()) {
          for (const auto& dj : root["dungeons"]) {
            DungeonEntry entry;
            entry.id = dj.value("id", "");
            entry.name = dj.value("name", "");
            entry.vanilla_name = dj.value("vanilla_name", "");

            // Rooms
            if (dj.contains("rooms") && dj["rooms"].is_array()) {
              for (const auto& rj : dj["rooms"]) {
                DungeonRoom room;
                std::string id_str = rj.value("id", "0x00");
                auto parsed = ParseHexAddress(id_str);
                room.id = parsed.ok() ? static_cast<int>(*parsed) : 0;
                room.name = rj.value("name", "");
                room.floor = rj.value("floor", "");
                room.has_grid_position =
                    rj.contains("grid_row") && rj.contains("grid_col");
                room.grid_row = rj.value("grid_row", 0);
                room.grid_col = rj.value("grid_col", 0);
                room.type = rj.value("type", "normal");
                room.palette = rj.value("palette", 0);
                room.blockset = rj.value("blockset", 0);
                room.spriteset = rj.value("spriteset", 0);
                room.tag1 = static_cast<uint8_t>(rj.value("tag1", 0));
                room.tag2 = static_cast<uint8_t>(rj.value("tag2", 0));
                entry.rooms.push_back(std::move(room));
              }
            }

            // Stairs
            if (dj.contains("stairs") && dj["stairs"].is_array()) {
              for (const auto& sj : dj["stairs"]) {
                DungeonConnection conn;
                std::string from_str = sj.value("from", "0x00");
                std::string to_str = sj.value("to", "0x00");
                auto from_parsed = ParseHexAddress(from_str);
                auto to_parsed = ParseHexAddress(to_str);
                conn.from_room =
                    from_parsed.ok() ? static_cast<int>(*from_parsed) : 0;
                conn.to_room =
                    to_parsed.ok() ? static_cast<int>(*to_parsed) : 0;
                conn.label = sj.value("label", "");
                entry.stairs.push_back(std::move(conn));
              }
            }

            // Holewarps
            if (dj.contains("holewarps") && dj["holewarps"].is_array()) {
              for (const auto& hj : dj["holewarps"]) {
                DungeonConnection conn;
                std::string from_str = hj.value("from", "0x00");
                std::string to_str = hj.value("to", "0x00");
                auto from_parsed = ParseHexAddress(from_str);
                auto to_parsed = ParseHexAddress(to_str);
                conn.from_room =
                    from_parsed.ok() ? static_cast<int>(*from_parsed) : 0;
                conn.to_room =
                    to_parsed.ok() ? static_cast<int>(*to_parsed) : 0;
                conn.label = hj.value("label", "");
                entry.holewarps.push_back(std::move(conn));
              }
            }

            // Doors
            if (dj.contains("doors") && dj["doors"].is_array()) {
              for (const auto& doorj : dj["doors"]) {
                DungeonConnection conn;
                std::string from_str = doorj.value("from", "0x00");
                std::string to_str = doorj.value("to", "0x00");
                auto from_parsed = ParseHexAddress(from_str);
                auto to_parsed = ParseHexAddress(to_str);
                conn.from_room =
                    from_parsed.ok() ? static_cast<int>(*from_parsed) : 0;
                conn.to_room =
                    to_parsed.ok() ? static_cast<int>(*to_parsed) : 0;
                conn.label = doorj.value("label", "");
                conn.direction = doorj.value("direction", "");
                entry.doors.push_back(std::move(conn));
              }
            }

            project_registry_.dungeons.push_back(std::move(entry));
          }
        }
      } catch (const std::exception& exc) {
        LOG_WARN("HackManifest", "Failed to parse dungeons.json: %s",
                 exc.what());
      }
    }
  }

  // ── Load overworld.json ─────────────────────────────────────────────────
  fs::path overworld_path = planning / "overworld.json";
  if (fs::exists(overworld_path)) {
    std::ifstream file(overworld_path);
    if (file.is_open()) {
      std::stringstream buffer;
      buffer << file.rdbuf();
      try {
        Json root = Json::parse(buffer.str());
        if (root.contains("areas") && root["areas"].is_array()) {
          for (const auto& aj : root["areas"]) {
            OverworldArea area;
            std::string id_str = aj.value("area_id", "0x00");
            auto parsed = ParseHexAddress(id_str);
            area.area_id = parsed.ok() ? static_cast<int>(*parsed) : 0;
            area.name = aj.value("name", "");
            area.world = aj.value("world", "");
            area.grid_row = aj.value("grid_row", 0);
            area.grid_col = aj.value("grid_col", 0);
            project_registry_.overworld_areas.push_back(std::move(area));
          }
        }
      } catch (const std::exception& exc) {
        LOG_WARN("HackManifest", "Failed to parse overworld.json: %s",
                 exc.what());
      }
    }
  }

  // ── Load resource labels ────────────────────────────────────────────────
  // Priority 1: Unified oracle_resource_labels.json (all types)
  // Priority 2: Legacy oracle_room_labels.json (room type only)
  fs::path unified_path = planning / "oracle_resource_labels.json";
  fs::path legacy_path = planning / "oracle_room_labels.json";

  auto normalize_label_id = [](const std::string& raw) -> std::string {
    // Project resource_labels keys are decimal strings (std::to_string(id)).
    // Support either decimal ("57") or explicit hex ("0x39") here.
    std::string s = raw;
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
      s.erase(s.begin());
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
      s.pop_back();
    }
    if (s.empty()) {
      return raw;
    }

    int base = 10;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
      base = 16;
      s = s.substr(2);
      if (s.empty()) {
        return raw;
      }
    }

    try {
      size_t idx = 0;
      const unsigned long value = std::stoul(s, &idx, base);
      if (idx != s.size()) {
        return raw;
      }
      if (value > static_cast<unsigned long>(std::numeric_limits<int>::max())) {
        return raw;
      }
      return std::to_string(static_cast<int>(value));
    } catch (...) {
      return raw;
    }
  };

  if (fs::exists(unified_path)) {
    std::ifstream file(unified_path);
    if (file.is_open()) {
      std::stringstream buffer;
      buffer << file.rdbuf();
      try {
        Json root = Json::parse(buffer.str());
        // Parse all type sections (room, sprite, item, entrance, etc.)
        const std::vector<std::string> label_types = {
            "room",     "sprite",        "item", "item_receipt",
            "entrance", "overworld_map", "music"};
        for (const auto& type_key : label_types) {
          if (root.contains(type_key) && root[type_key].is_object()) {
            for (const auto& [key, value] : root[type_key].items()) {
              if (value.is_string()) {
                const std::string normalized_key = normalize_label_id(key);
                project_registry_
                    .all_resource_labels[type_key][normalized_key] =
                    value.get<std::string>();
              }
            }
          }
        }
      } catch (const std::exception& exc) {
        LOG_WARN("HackManifest",
                 "Failed to parse oracle_resource_labels.json: %s", exc.what());
      }
    }
  } else if (fs::exists(legacy_path)) {
    // Backward compat: load room-only labels from legacy file
    std::ifstream file(legacy_path);
    if (file.is_open()) {
      std::stringstream buffer;
      buffer << file.rdbuf();
      try {
        Json root = Json::parse(buffer.str());
        if (root.contains("resource_labels") &&
            root["resource_labels"].contains("room")) {
          for (const auto& [key, value] :
               root["resource_labels"]["room"].items()) {
            const std::string normalized_key = normalize_label_id(key);
            project_registry_.all_resource_labels["room"][normalized_key] =
                value.get<std::string>();
          }
        }
      } catch (const std::exception& exc) {
        LOG_WARN("HackManifest", "Failed to parse oracle_room_labels.json: %s",
                 exc.what());
      }
    }
  }

  // The same OOSI table produces the game's extended chest receipts. A
  // generated label export can predate a reassignment. Validate the entire
  // v1 range before replacing any labels. Never touch inventory item IDs.
  const fs::path receipts_path =
      base / "Data" / "items" / "extended_receipts.json";
  if (std::ifstream receipts_file{receipts_path}; receipts_file) {
    try {
      const auto registry = Json::parse(receipts_file);
      const auto& entries = registry.at("receipts");
      const auto label_id = [&](const Json& entry) {
        return normalize_label_id(entry.get<std::string>());
      };
      constexpr int kFirst = 0x4c, kLast = 0x7f;
      bool valid = registry.at("schema_version") == 1 &&
                   label_id(registry.at("base_id")) == std::to_string(kFirst) &&
                   label_id(registry.at("max_id")) == std::to_string(kLast) &&
                   entries.is_array() && !entries.empty() &&
                   entries.size() <= kLast - kFirst + 1;
      std::vector<std::string> names;
      if (valid) {
        for (const auto& entry : entries) {
          const auto name = entry.at("name").get<std::string>();
          if (label_id(entry.at("id")) !=
                  std::to_string(kFirst + names.size()) ||
              name.empty() || name.find_first_of("\r\n") != std::string::npos ||
              name.find('\0') != std::string::npos) {
            valid = false;
            break;
          }
          names.push_back(name);
        }
      }
      if (valid) {
        auto& labels = project_registry_.all_resource_labels["item_receipt"];
        for (size_t i = 0; i < names.size(); ++i)
          labels[std::to_string(kFirst + i)] = names[i];
      } else {
        LOG_WARN("HackManifest", "Ignoring invalid extended receipt range");
      }
    } catch (const std::exception& exc) {
      LOG_WARN("HackManifest", "Could not read extended receipts: %s",
               exc.what());
    }
  }

  // `dungeons.json` is the canonical Oracle room/dungeon structure. Mirror its
  // room names into the generic resource-label registry so opening an Oracle
  // project can populate YazeProject::resource_labels and serialize those names
  // into the project file. This intentionally runs after oracle_*_labels.json
  // so stale generated label bundles cannot mask the current dungeon registry.
  project_registry_.unlisted_room_labels =
      project_registry_.all_resource_labels["room"];
  size_t dungeon_room_labels = 0;
  for (const auto& dungeon : project_registry_.dungeons) {
    for (const auto& room : dungeon.rooms) {
      if (room.id >= 0 && !room.name.empty()) {
        project_registry_.all_resource_labels["room"][std::to_string(room.id)] =
            room.name;
        ++dungeon_room_labels;
      }
    }
  }
  if (dungeon_room_labels > 0) {
    LOG_DEBUG("HackManifest",
              "Mirrored %zu dungeon room names into project resource labels",
              dungeon_room_labels);
  }

  // ── Load story events ──────────────────────────────────────────────────
  fs::path story_events_path = planning / "story_events.json";
  if (fs::exists(story_events_path)) {
    auto story_status =
        project_registry_.story_events.LoadFromJson(story_events_path.string());
    if (story_status.ok()) {
      project_registry_.story_events.AutoLayout();
      if (oracle_progression_state_.has_value()) {
        project_registry_.story_events.UpdateStatus(*oracle_progression_state_);
      } else {
        // Default to an initial "no progress" state so the graph renders with
        // sensible locked/available coloring even before live SRAM is wired up.
        project_registry_.story_events.UpdateStatus(/*crystal_bitfield=*/0,
                                                    /*game_state=*/0);
      }
      LOG_DEBUG("HackManifest", "Loaded story events: %zu nodes, %zu edges",
                project_registry_.story_events.nodes().size(),
                project_registry_.story_events.edges().size());
    } else {
      LOG_WARN("HackManifest", "Failed to load story_events.json: %s",
               std::string(story_status.message()).c_str());
    }
  }

  size_t total_labels = 0;
  for (const auto& [type, labels] : project_registry_.all_resource_labels) {
    total_labels += labels.size();
  }

  if (!project_registry_.dungeons.empty() ||
      !project_registry_.overworld_areas.empty() || total_labels > 0) {
    LOG_DEBUG("HackManifest",
              "Loaded project registry: %zu dungeons, %zu overworld areas, "
              "%zu resource labels (%zu types)",
              project_registry_.dungeons.size(),
              project_registry_.overworld_areas.size(), total_labels,
              project_registry_.all_resource_labels.size());
  }

  return absl::OkStatus();
}

void HackManifest::SetOracleProgressionState(
    const OracleProgressionState& state) {
  oracle_progression_state_ = state;
  if (project_registry_.story_events.loaded()) {
    project_registry_.story_events.UpdateStatus(state);
  }
}

void HackManifest::ClearOracleProgressionState() {
  oracle_progression_state_.reset();
  if (project_registry_.story_events.loaded()) {
    project_registry_.story_events.UpdateStatus(/*crystal_bitfield=*/0,
                                                /*game_state=*/0);
  }
}

}  // namespace yaze::core
