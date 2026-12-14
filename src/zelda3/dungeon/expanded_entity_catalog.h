#ifndef YAZE_ZELDA3_DUNGEON_EXPANDED_ENTITY_CATALOG_H_
#define YAZE_ZELDA3_DUNGEON_EXPANDED_ENTITY_CATALOG_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/door_types.h"

namespace yaze {
class Rom;
namespace core {
class HackManifest;
}
}  // namespace yaze

namespace yaze::zelda3 {

inline constexpr uint8_t kExpandedObjectOpcode = 0xF7;
// Type 2 objects keep their three-byte encoding even when byte 3 is $F7.
inline constexpr bool IsExpandedObjectRecord(uint8_t b1, uint8_t b3) {
  return b1 < 0xFC && b3 == kExpandedObjectOpcode;
}

inline constexpr uint16_t kMinExpandedObjectId = 0x001;
inline constexpr uint16_t kMaxExpandedObjectId = 0xFFF;

inline constexpr uint8_t kMinExpandedDoorType = 0x80;
inline constexpr uint8_t kMaxExpandedDoorType = 0xFE;

inline constexpr uint32_t kDefaultExpandedObjectsHeaderSnes = 0x739000;
inline constexpr uint32_t kDefaultExpandedDoorsHeaderSnes = 0x73D000;

// Vanilla Type 1 object $F7 is also a three-byte record, so a ROM decodes
// five-byte $F7 records only when it carries the OOSO table. Streams read
// from a ROM without the OOSO header magic keep the vanilla encoding.
bool RomHasExpandedObjectTable(
    std::span<const uint8_t> rom_bytes,
    uint32_t header_snes = kDefaultExpandedObjectsHeaderSnes);

// Project build-recipe and code-folder sources that declare whether the
// compiled game installs the OOSO expanded-object ($F7) table. Used for
// read-only decoding of an editable base ROM before the ASM build runs; never
// inspects room bytes or guesses from stream contents.
struct ExpandedObjectBuildSources {
  const core::HackManifest* manifest = nullptr;
  std::filesystem::path symbols_path;
  std::filesystem::path output_rom_path;
  std::filesystem::path code_folder;
  std::filesystem::path asm_entry_point;
  uint32_t header_snes = kDefaultExpandedObjectsHeaderSnes;
};

// Returns true when the project's build recipe or code-folder symbols declare
// an OOSO expanded-object table ($F7 five-byte records).
bool ProjectBuildDeclaresExpandedObjectTable(
    const ExpandedObjectBuildSources& sources);

inline constexpr uint8_t kExpandedFlagHFlip = 0x01;
inline constexpr uint8_t kExpandedFlagVFlip = 0x02;
inline constexpr uint8_t kExpandedFlagBothBgs = 0x04;
inline constexpr uint8_t kExpandedFlagNoCollision = 0x08;

inline constexpr uint8_t kExpandedEntryFlagAllowHvFlip = 0x01;
inline constexpr uint8_t kExpandedEntryFlagForceBothBgs = 0x02;
inline constexpr uint8_t kExpandedEntryFlagSpritePage = 0x04;
inline constexpr uint8_t kExpandedEntryFlagExt8Param = 0x08;
inline constexpr uint8_t kExpandedEntryFlagBg2Underlay = 0x10;

inline constexpr uint8_t kExpandedDoorFlagLowerLayer = 0x01;
inline constexpr uint8_t kExpandedDoorFlagDrawSurround = 0x02;
inline constexpr uint8_t kExpandedDoorFlagMinecartPortal = 0x04;
inline constexpr uint8_t kExpandedDoorFlagPersistent068C = 0x08;
inline constexpr uint8_t kExpandedDoorFlagCustomGfx = 0x10;

inline constexpr char kExpandedResidentArtFormatV1[] = "oos.uw-resident-art.v1";

enum class ExpandedObjectDrawKind : uint8_t {
  kNull = 0,
  kBytecodeTilemap = 1,
  kOrientedVariants = 2,
  kParametricRoutine = 3,
};

enum class ExpandedObjectCollisionKind : uint8_t {
  kNone = 0,
  kUniformRect = 1,
  kParamTableRect = 2,
  kAutoCartStop = 3,
  kCustomCallback = 4,
  kPatternGrid = 5,
};

enum class ExpandedDoorOpenConditionKind : uint8_t {
  kVanilla = 0,
  kSramBitSet = 1,
  kSramByteGte = 2,
  kCallbackTable = 3,
};

struct ExpandedParamOption {
  uint8_t value = 0;
  std::string name;
  std::string label;
  std::string collision_tile;
};

struct ExpandedObjectVariant {
  uint32_t bytecode_snes = 0;
  uint32_t bytecode_pc = 0;
  std::string name;
  std::string asset_path;
  bool h_flip = false;
  bool v_flip = false;
  CustomObject decoded_tilemap;
};

struct ExpandedPatternGrid {
  uint8_t width_tiles = 0;
  uint8_t height_tiles = 0;
  uint8_t preserve_sentinel = 0xFF;
  uint32_t snes_addr = 0;
  uint32_t pc_addr = 0;
  std::vector<uint8_t> tiles;
};

struct ExpandedPaletteOwnership {
  int palette_row = -1;
  std::string half;
  std::string wall_kit;
  std::string cgram_words_sha256;
};

struct ExpandedResidentArtSpec {
  std::string format;
  std::string material;
  std::string logical_artwork;
  std::string state;
  std::string facing;
  std::string source_hash;
  ExpandedPaletteOwnership palette_ownership;
  std::map<uint16_t, std::string> sha256_by_character;
};

struct ExpandedTilesetHint {
  std::vector<std::string> wall_kits;
  std::vector<uint16_t> tile_ids;
  int palette_row = -1;
  std::optional<ExpandedResidentArtSpec> resident_fingerprints;
};

struct ExpandedObjectDef {
  uint16_t id = 0;
  std::string slug;
  std::string display_name;
  std::string category;
  ExpandedObjectDrawKind draw_kind = ExpandedObjectDrawKind::kNull;
  uint8_t entry_flags = 0;
  uint8_t width_tiles = 0;
  uint8_t height_tiles = 0;
  ExpandedObjectCollisionKind collision_kind =
      ExpandedObjectCollisionKind::kNone;
  uint8_t collision_arg = 0;
  uint8_t variant_count = 0;
  uint8_t default_param = 0;
  uint32_t payload_snes = 0;
  uint32_t payload_pc = 0;
  uint32_t aux_snes = 0;
  uint32_t aux_pc = 0;
  uint16_t legacy_alias = 0xFFFF;
  bool compiled_in_rom = false;
  bool has_json_overlay = false;
  std::string param_schema_kind;
  std::vector<ExpandedParamOption> param_options;
  std::optional<CustomObject> default_tilemap;
  std::vector<ExpandedObjectVariant> variants;
  std::optional<ExpandedPatternGrid> pattern_grid;
  ExpandedTilesetHint tileset_hint;
  std::optional<ExpandedResidentArtSpec> resident_fingerprints;
  std::vector<std::string> tags;

  const ExpandedResidentArtSpec* ActiveResidentFingerprints() const {
    if (resident_fingerprints.has_value()) {
      return &(*resident_fingerprints);
    }
    if (tileset_hint.resident_fingerprints.has_value()) {
      return &(*tileset_hint.resident_fingerprints);
    }
    return nullptr;
  }
};

struct ExpandedTileRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

struct ExpandedDoorComposition {
  std::string coordinate_unit = "tile8";
  uint16_t floor_word = 0xFFFF;
  int origin_x = 0;
  int origin_y = 0;
  int width_tiles = 0;
  int height_tiles = 0;
  std::vector<DoorDirection> supported_faces;
  std::optional<ExpandedTileRect> inset_redraw_rect;
  std::array<std::string, 4> intermediate_leaf{};
  std::array<std::optional<std::pair<int, int>>, 4> sampled_floor{};
  bool walkable_sill_independent = true;

  bool SupportsFace(DoorDirection dir) const;
};

struct ExpandedDoorDef {
  uint8_t door_type = 0;
  uint8_t index = 0;
  std::string slug;
  std::string display_name;
  DoorType base_behavior = DoorType::NormalDoor;
  uint8_t flags = 0;
  uint8_t collision_closed = 0xFF;
  uint8_t collision_open = 0xFF;
  ExpandedDoorOpenConditionKind open_cond_kind =
      ExpandedDoorOpenConditionKind::kVanilla;
  uint8_t open_cond_mask = 0;
  uint16_t open_cond_addr16 = 0;
  std::array<uint16_t, 4> closed_gfx_off{};
  std::array<uint16_t, 4> open_gfx_off{};
  std::array<std::array<uint16_t, 12>, 4> closed_tile_words{};
  std::array<bool, 4> has_closed_tile_words{};
  std::array<std::array<uint16_t, 12>, 4> open_tile_words{};
  std::array<bool, 4> has_open_tile_words{};
  bool compiled_in_rom = false;
  bool has_json_overlay = false;
  std::optional<ExpandedDoorComposition> composition;
  std::optional<ExpandedResidentArtSpec> resident_fingerprints;
};

struct ResidentArtVerificationResult {
  bool ok = false;
  std::string material;
  std::string logical_artwork;
  size_t expected_characters = 0;
  std::vector<uint16_t> mismatched_characters;
  std::vector<uint16_t> missing_characters;
  std::string diagnostic;

  absl::Status ToStatus() const;
};

struct ResolvedExpandedObjectDraw {
  const ExpandedObjectDef* def = nullptr;
  const CustomObject* tilemap = nullptr;
  bool variant_h_flip = false;
  bool variant_v_flip = false;
  int width_tiles = 0;
  int height_tiles = 0;
  uint32_t BytecodePc(uint8_t param) const;
};

// Addresses of the literal words in segment order, excluding headers and
// the terminator. A source binary uses start_pc=0.
absl::StatusOr<std::vector<uint32_t>> ExpandedBytecodeWordAddresses(
    std::span<const uint8_t> bytes, uint32_t start_pc);

// Selects the same variant as the ROM renderer, using catalog parameter values
// and project-relative binary asset names.
absl::StatusOr<std::string> FindExpandedObjectAsset(
    std::string_view catalog_json, const ResolvedExpandedObjectDraw& draw,
    uint8_t param);

class ExpandedEntityCatalog {
 public:
  void Clear();
  // Source-only catalogs can share a binary across definitions and facings.
  // Returned pointers remain valid for the lifetime of this unchanged catalog.
  absl::StatusOr<std::vector<CustomObject*>> FindProjectAssetTilemaps(
      std::string_view catalog_json, std::string_view filename);

  bool has_objects_table() const { return has_objects_table_; }
  bool has_doors_table() const { return has_doors_table_; }
  uint32_t objects_header_snes() const { return objects_header_snes_; }
  uint16_t objects_table_flags() const { return objects_table_flags_; }
  uint32_t doors_header_snes() const { return doors_header_snes_; }
  uint16_t doors_table_flags() const { return doors_table_flags_; }
  uint32_t doors_surround_policy_snes() const {
    return doors_surround_policy_snes_;
  }

  absl::Status LoadFromRomBytes(std::span<const uint8_t> rom_bytes,
                                const core::HackManifest* manifest = nullptr);
  absl::Status LoadFromRom(const Rom& rom,
                           const core::HackManifest* manifest = nullptr);

  absl::Status LoadObjectsJsonFromString(
      std::string_view json_content,
      const std::filesystem::path& project_root = {});
  absl::Status LoadObjectsJsonFromFile(
      const std::filesystem::path& json_path,
      const std::filesystem::path& project_root = {});

  absl::Status LoadDoorsJsonFromString(
      std::string_view json_content,
      const std::filesystem::path& project_root = {});
  absl::Status LoadDoorsJsonFromFile(
      const std::filesystem::path& json_path,
      const std::filesystem::path& project_root = {});

  static absl::StatusOr<ExpandedEntityCatalog> LoadFromRomAndManifest(
      const Rom& rom, const core::HackManifest* manifest = nullptr,
      const std::filesystem::path& project_root = {});

  static absl::StatusOr<std::optional<ExpandedEntityCatalog>>
  LoadFromCodeFolder(const std::filesystem::path& code_folder);

  // Loads from ROM + manifest overlay when available, falling back to
  // `<code_folder>/Data/dungeons/expanded_{objects,doors}.json` for any table
  // absent from the ROM (for example on uncompiled base ROMs).
  static absl::StatusOr<ExpandedEntityCatalog> LoadFromRomWithProjectFallback(
      const Rom& rom, const core::HackManifest* manifest = nullptr,
      const std::filesystem::path& manifest_root = {},
      const std::filesystem::path& code_folder = {});

  const ExpandedObjectDef* FindObject(uint16_t expanded_id) const;
  const ExpandedObjectDef* FindObjectBySlug(std::string_view slug) const;
  const std::map<uint16_t, ExpandedObjectDef>& objects() const {
    return objects_;
  }

  const ExpandedDoorDef* FindDoor(uint8_t door_type) const;
  const ExpandedDoorDef* FindDoorBySlug(std::string_view slug) const;
  const std::map<uint8_t, ExpandedDoorDef>& doors() const { return doors_; }

  bool IsObjectResizable(uint16_t expanded_id) const;
  std::pair<int, int> ResolveObjectDimensionsTiles(uint16_t expanded_id,
                                                   uint8_t param = 0) const;
  absl::StatusOr<ResolvedExpandedObjectDraw> ResolveObjectForDraw(
      uint16_t expanded_id, uint8_t param) const;

  absl::Status ValidateDoorFace(uint8_t door_type, DoorDirection dir) const;

  // Resident-art fingerprint helpers (`oos.uw-resident-art.v1`).
  static absl::StatusOr<ExpandedResidentArtSpec> ParseResidentArtJsonString(
      std::string_view json_content);
  static absl::Status ValidateResidentArtSpec(
      const ExpandedResidentArtSpec& spec);
  static std::array<uint8_t, 32> EncodeLinear8bppTileToSnes4bpp(
      std::span<const uint8_t> room_gfx_buffer, uint16_t char_id);
  static ResidentArtVerificationResult VerifyResidentVram4bpp(
      const ExpandedResidentArtSpec& spec, std::span<const uint8_t> vram_bytes);
  static ResidentArtVerificationResult VerifyResidentGfxBuffer(
      const ExpandedResidentArtSpec& spec,
      std::span<const uint8_t> room_gfx_buffer);

  absl::Status VerifyObjectResidentArt(
      uint16_t expanded_id, std::span<const uint8_t> room_gfx_buffer) const;
  absl::Status VerifyDoorResidentArt(
      uint8_t door_type, std::span<const uint8_t> room_gfx_buffer) const;

  static void SetActiveCatalog(const ExpandedEntityCatalog* catalog);
  static const ExpandedEntityCatalog* ActiveCatalog();

  class ScopedActiveCatalog {
   public:
    explicit ScopedActiveCatalog(const ExpandedEntityCatalog* catalog);
    ~ScopedActiveCatalog();
    ScopedActiveCatalog(const ScopedActiveCatalog&) = delete;
    ScopedActiveCatalog& operator=(const ScopedActiveCatalog&) = delete;

   private:
    const ExpandedEntityCatalog* previous_ = nullptr;
  };

 private:
  absl::Status DecodeOosoBinary(std::span<const uint8_t> rom_bytes,
                                uint32_t header_snes, bool required);
  absl::Status DecodeOosdBinary(std::span<const uint8_t> rom_bytes,
                                uint32_t header_snes, bool required);

  bool has_objects_table_ = false;
  bool has_doors_table_ = false;
  uint32_t objects_header_snes_ = 0;
  uint16_t objects_table_flags_ = 0;
  uint32_t doors_header_snes_ = 0;
  uint16_t doors_table_flags_ = 0;
  uint32_t doors_surround_policy_snes_ = 0;

  std::map<uint16_t, ExpandedObjectDef> objects_;
  std::map<uint8_t, ExpandedDoorDef> doors_;
};

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_EXPANDED_ENTITY_CATALOG_H_
