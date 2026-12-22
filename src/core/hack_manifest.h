#ifndef YAZE_CORE_HACK_MANIFEST_H
#define YAZE_CORE_HACK_MANIFEST_H

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "core/story_event_graph.h"
#include "hacks/oracle/oracle_progression.h"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::core {

// Private, exact-save producer transfer. Every PC range is half-open.
// This is deliberately one fixed source contract, not an allocator capability.
struct LyraPrivateReservation {
  struct Preimage {
    std::array<uint32_t, 2> pc{};
    std::string sha256;
    bool operator==(const Preimage&) const = default;
  };
  std::string source_rom_sha256;
  std::array<uint32_t, 2> tile32_id_range{};
  std::array<uint32_t, 2> stream_pc_range{};
  std::array<uint32_t, 4> dictionary_bases_pc{};
  std::array<Preimage, 4> packed_preimages{};
  Preimage stream_preimage;
  bool operator==(const LyraPrivateReservation&) const = default;
};

LyraPrivateReservation PrivateLyraExactSaveReservation();

/**
 * @brief Ownership classification for ROM addresses and banks.
 *
 * The hack manifest distinguishes between addresses that:
 * - yaze can freely edit (vanilla data in the dev ROM)
 * - asar patches on every build (hook addresses — yaze edits are lost)
 * - asar fully owns (expanded banks — don't exist in dev ROM)
 * - both yaze and asar write (shared banks like ZSCustomOverworld)
 */
enum class AddressOwnership : uint8_t {
  kVanillaSafe,   // Yaze can edit; asar doesn't touch
  kHookPatched,   // Asar patches this; yaze edits are overwritten on build
  kAsmOwned,      // Entire bank owned by ASM hack
  kShared,        // Both yaze and ASM write (e.g., ZSCustomOverworld)
  kAsmExpansion,  // ROM expansion bank — only exists in patched ROM
  kRam,           // WRAM definition (not ROM data)
  kMirror,        // HiROM mirror of vanilla bank
};

std::string AddressOwnershipToString(AddressOwnership ownership);

/**
 * @brief A contiguous protected ROM region owned by the ASM hack.
 */
struct ProtectedRegion {
  uint32_t start;
  uint32_t end;
  int hook_count;
  std::string module;
};

/**
 * @brief An expanded bank with ownership classification.
 */
struct OwnedBank {
  uint8_t bank;
  uint32_t bank_start;
  uint32_t bank_end;
  AddressOwnership ownership;
  std::string ownership_note;
};

/**
 * @brief A room tag entry from the dispatch table.
 */
struct RoomTagEntry {
  uint8_t tag_id;
  uint32_t address;
  std::string name;
  std::string purpose;
  std::string source;
  std::string feature_flag;  // Empty if always enabled
  bool enabled = true;
};

/**
 * @brief A compile-time feature flag.
 */
struct FeatureFlag {
  std::string name;
  int value;
  bool enabled;
  std::string source;
};

/**
 * @brief A custom SRAM variable definition.
 */
struct SramVariable {
  std::string name;
  uint32_t address;
  std::string purpose;
};

/**
 * @brief Message range information for the expanded message system.
 */
struct MessageLayout {
  struct Source {
    std::string format;
    int version = 0;
    std::string canonical_bundle_path;
    std::string generated_asm_include_path;
  };

  uint32_t hook_address;       // $0ED436
  uint32_t data_start;         // $2F8000
  uint32_t data_end;           // $2FFFFF
  uint16_t first_expanded_id;  // $18D
  uint16_t last_expanded_id;   // $1D1
  int expanded_count;
  int vanilla_count;  // 397
  std::optional<Source> source;
};

/**
 * @brief Canonical source metadata for the ASM-owned minecart track table.
 */
struct MinecartTrackLayout {
  struct Source {
    std::string format;
    int version = 0;
    std::string path;

    bool operator==(const Source&) const = default;
  };

  std::optional<Source> source;
};

/**
 * @brief Build pipeline information.
 */
struct BuildPipeline {
  std::string dev_rom;
  std::string patched_rom;
  std::string assembler;
  std::string entry_point;
  std::string build_script;
};

/**
 * @brief Dungeon stream kinds with allocator layouts in the hack manifest.
 */
enum class DungeonStreamType : uint8_t {
  kObjects,
  kSprites,
  kPotItems,
};

/**
 * @brief Encoding used by entries in a dungeon stream pointer table.
 */
enum class DungeonPointerEncoding : uint8_t {
  kLong24,
  kBank16,
};

/**
 * @brief Save strategy allowed for a dungeon stream layout.
 */
enum class DungeonWriteStrategy : uint8_t {
  kCopyOnWrite,
  kRepackAll,
};

/**
 * @brief A half-open [start, end) range of canonical LoROM SNES addresses.
 */
struct SnesAddressRange {
  uint32_t start = 0;
  uint32_t end = 0;
};

/**
 * @brief Explicit pointer and storage layout for one dungeon stream.
 *
 * data_regions describe all live stream storage that may be referenced by the
 * pointer table. allocation_regions are the stricter subset that new writes
 * may allocate from. Keeping these concepts separate prevents an allocator
 * from treating merely readable legacy data as free space.
 */
struct DungeonStreamLayout {
  uint32_t pointer_table = 0;
  uint32_t pointer_count = 0;
  DungeonPointerEncoding pointer_encoding = DungeonPointerEncoding::kLong24;
  std::optional<uint8_t> pointer_bank;
  DungeonWriteStrategy strategy = DungeonWriteStrategy::kCopyOnWrite;
  std::vector<SnesAddressRange> data_regions;
  std::vector<SnesAddressRange> allocation_regions;
};

/**
 * @brief Identity-bound graphics pointer-table declaration, not write authority.
 *
 * PC offsets address three parallel byte arrays. physical_table_rows includes
 * the default-sheet sentinel row when present; usable_sheet_count excludes it.
 * The source identity declares the canonical build input without authorizing
 * writes to that file or to protected ROM bytes.
 */
struct GraphicsSheetPointerLayout {
  uint32_t bank_pc = 0;
  uint32_t high_pc = 0;
  uint32_t low_pc = 0;
  uint16_t physical_table_rows = 0;
  uint16_t usable_sheet_count = 0;
  uint16_t default_sheet_id = 0xFF;
  std::string rom_sha1;
  std::string rom_role;
  std::string source_path;
  std::string source_sha1;
};

/**
 * @brief Graphics-sheet storage rules declared by the hack
 * (`graphics_sheet_regions`).
 *
 * allocation_regions is free space a sheet may move to when its edited
 * stream no longer fits in place; bytes there that no sheet pointer
 * references are free. reserved_sheets are sheet ids yaze must never write
 * (for example sheets the hack keeps empty on purpose).
 */
struct GraphicsSheetLayout {
  std::vector<SnesAddressRange> allocation_regions;
  std::vector<uint16_t> reserved_sheets;
  std::optional<GraphicsSheetPointerLayout> pointer_layout;
};

/**
 * @brief Per-world metadata entry inside a graphics sheet window declaration.
 */
struct GraphicsSheetWindowWorldManifest {
  int id = 0;
  std::string name;
  std::string selector;
  std::vector<uint16_t> reserved_sheets;
};

/**
 * @brief Metadata contract for the ROM's $0F:FED0 per-world $DF-$FE window.
 */
struct GraphicsSheetWindowManifest {
  int schema_version = 1;
  std::string header_magic;
  int header_version = 1;
  uint32_t header_snes = 0;
  uint32_t header_pc = 0;
  uint32_t header_size = 32;
  uint16_t window_base = 0xDF;
  uint16_t window_count = 32;
  uint16_t default_sheet_id = 0xFF;
  uint8_t world_count = 4;
  uint16_t plane_stride = 128;
  uint32_t window_tables_snes = 0;
  uint32_t window_tables_pc = 0;
  uint32_t window_tables_size = 384;
  std::string layout;
  std::vector<GraphicsSheetWindowWorldManifest> worlds;
};

/**
 * @brief Manifest pointer and catalog metadata for OOSO/OOSD expanded
 * dungeon objects or expanded doors.
 */
struct ExpandedEntityManifest {
  int schema_version = 1;
  std::string header_magic;
  uint32_t header_snes = 0;
  uint32_t header_pc = 0;
  uint8_t opcode = 0;
  bool has_opcode = false;
  std::string catalog_path;
  std::string catalog_sha256;
};

/**
 * @brief A conflict detected when yaze wants to write to an ASM-owned address.
 */
struct WriteConflict {
  uint32_t address;
  AddressOwnership ownership;
  std::string module;  // From protected region, if applicable
};

// ─── Project Registry (Dungeon + Overworld data) ─────────────────────────

/**
 * @brief A room within a dungeon, with spatial and metadata info.
 */
struct DungeonRoom {
  int id;
  std::string name;
  std::string floor;  // "F1", "B1", etc. Optional project-map label.
  int grid_row, grid_col;
  bool has_grid_position = false;
  std::string type;  // "entrance", "boss", "mini_boss", "connector", "normal"
  int palette, blockset, spriteset;
  uint8_t tag1, tag2;
};

/**
 * @brief A connection between two rooms (stair, holewarp, or door).
 */
struct DungeonConnection {
  int from_room, to_room;
  std::string label;
  std::string direction;  // For doors: "north"/"south"/"east"/"west"
};

/**
 * @brief A complete dungeon entry with rooms and connections.
 */
struct DungeonEntry {
  std::string id;            // "D4"
  std::string name;          // "Zora Temple"
  std::string vanilla_name;  // "Thieves' Town"
  std::vector<DungeonRoom> rooms;
  std::vector<DungeonConnection> stairs;
  std::vector<DungeonConnection> holewarps;
  std::vector<DungeonConnection> doors;
};

/**
 * @brief An overworld area from the overworld registry.
 */
struct OverworldArea {
  int area_id;
  std::string name;
  std::string world;  // "LW", "DW", "SW"
  int grid_row, grid_col;
};

/**
 * @brief Project-level registry data loaded from the Oracle planning outputs.
 *
 * This data supplements the hack manifest with game-world structural info
 * that yaze uses for dungeon map visualization and room labeling.
 */
struct ProjectRegistry {
  std::vector<DungeonEntry> dungeons;
  std::vector<OverworldArea> overworld_areas;
  StoryEventGraph story_events;

  // Universal resource labels: type -> {id_str -> label}
  //
  // Notes:
  // - Keys are normalized to decimal strings for project::YazeProject::resource_labels.
  // - Input JSON may use either decimal ("57") or hex ("0x39") IDs.
  //
  // Types: "room", "sprite", "item", "entrance", "overworld_map", "music".
  // Oracle `dungeons.json` room names are mirrored into "room" labels so the
  // opened project file can serialize the current registry names.
  std::unordered_map<std::string, std::unordered_map<std::string, std::string>>
      all_resource_labels;
  // Room names from the label files alone, before dungeons.json names replace
  // them. A room outside every dungeon shows these.
  std::unordered_map<std::string, std::string> unlisted_room_labels;

  // Backward-compat accessor for room labels only
  const std::unordered_map<std::string, std::string>& room_labels() const {
    static const std::unordered_map<std::string, std::string> empty;
    auto it = all_resource_labels.find("room");
    return it != all_resource_labels.end() ? it->second : empty;
  }
};

/**
 * @class HackManifest
 * @brief Loads and queries the hack manifest JSON for yaze-ASM integration.
 *
 * The manifest describes which ROM addresses belong to the ASM hack layer
 * versus the yaze editing layer. This enables yaze to:
 *
 * 1. Skip writing to hook addresses (asar overwrites them anyway)
 * 2. Warn when the user edits shared data that requires a rebuild
 * 3. Display room tag labels and SRAM variable names
 * 4. Show feature flag status in the project settings panel
 *
 * Usage:
 *   HackManifest manifest;
 *   auto status = manifest.LoadFromFile("hack_manifest.json");
 *   if (status.ok()) {
 *     auto ownership = manifest.ClassifyAddress(0x0085C4);
 *     // ownership == AddressOwnership::kHookPatched
 *
 *     auto tag_name = manifest.GetRoomTagLabel(0x39);
 *     // tag_name == "CustomTag"
 *   }
 */
class HackManifest {
 public:
  HackManifest() = default;

  /**
   * @brief Load manifest from a JSON file path.
   */
  absl::Status LoadFromFile(const std::string& filepath);

  /**
   * @brief Load manifest from a JSON string.
   */
  absl::Status LoadFromString(const std::string& json_content);

  /**
   * @brief Check if the manifest has been loaded.
   */
  [[nodiscard]] bool loaded() const { return loaded_; }

  /**
   * @brief Clear any loaded manifest state.
   *
   * This is primarily used when switching projects to ensure we never keep a
   * stale manifest across loads.
   */
  void Clear() { Reset(); }

  // ─── Address Classification ───────────────────────────────

  /**
   * @brief Classify a ROM address by ownership.
   *
   * Checks in order:
   * 1. Is it in a protected region (vanilla hook)?
   * 2. Is it in an exact editor-managed region?
   * 3. Is it in an owned/shared/expansion bank?
   * 4. Otherwise: vanilla safe
   */
  [[nodiscard]] AddressOwnership ClassifyAddress(uint32_t address) const;

  /**
   * @brief Check if a ROM write at this address would be overwritten by asar.
   *
   * Returns true for hook_patched, asm_owned, and asm_expansion addresses.
   * For shared addresses, returns false (yaze can write, but must rebuild).
   */
  [[nodiscard]] bool IsWriteOverwritten(uint32_t address) const;

  /**
   * @brief Check if an address is in a protected region.
   */
  [[nodiscard]] bool IsProtected(uint32_t address) const;

  /**
   * @brief Check if an address is explicitly managed by yaze.
   *
   * Protected regions still take precedence when an editor-managed range
   * overlaps a hook. Call ClassifyAddress() when deciding whether a write is
   * safe.
   */
  [[nodiscard]] bool IsEditorManaged(uint32_t address) const;

  /**
   * @brief Get the bank ownership for a given bank number.
   */
  [[nodiscard]] std::optional<AddressOwnership> GetBankOwnership(
      uint8_t bank) const;

  // ─── Room Tags ────────────────────────────────────────────

  /**
   * @brief Get the human-readable label for a room tag ID.
   */
  [[nodiscard]] std::string GetRoomTagLabel(uint8_t tag_id) const;

  /**
   * @brief Get the full room tag entry for a tag ID.
   */
  [[nodiscard]] std::optional<RoomTagEntry> GetRoomTag(uint8_t tag_id) const;

  /**
   * @brief Get all room tags.
   */
  [[nodiscard]] const std::vector<RoomTagEntry>& room_tags() const {
    return room_tags_;
  }

  // ─── Feature Flags ────────────────────────────────────────

  [[nodiscard]] bool IsFeatureEnabled(const std::string& flag_name) const;

  [[nodiscard]] const std::vector<FeatureFlag>& feature_flags() const {
    return feature_flags_;
  }

  // ─── SRAM ─────────────────────────────────────────────────

  [[nodiscard]] std::string GetSramVariableName(uint32_t address) const;

  [[nodiscard]] const std::vector<SramVariable>& sram_variables() const {
    return sram_variables_;
  }

  // ─── Messages ─────────────────────────────────────────────

  [[nodiscard]] const MessageLayout& message_layout() const {
    return message_layout_;
  }

  [[nodiscard]] bool IsExpandedMessage(uint16_t message_id) const;

  // ─── Minecart Tracks ──────────────────────────────────────

  [[nodiscard]] const MinecartTrackLayout& minecart_track_layout() const {
    return minecart_track_layout_;
  }

  // One-time split bundle migration for the two copies held by the editor.
  static absl::Status RefreshPublishedCartBinding(
      project::YazeProject& active, project::YazeProject& session,
      const std::string& completed_sha, bool has_cart_draft);

  // ─── Dungeon Stream Allocation Layouts ────────────────────────────

  /**
   * @brief Get an explicitly declared dungeon stream layout.
   *
   * Returns nullptr when the optional manifest section or requested stream is
   * absent. A present but malformed section causes LoadFromString() to fail.
   */
  [[nodiscard]] const DungeonStreamLayout* GetDungeonStreamLayout(
      DungeonStreamType stream) const;

  [[nodiscard]] bool HasDungeonStreamLayouts() const {
    return !dungeon_stream_layouts_.empty();
  }

  // ─── Graphics Sheet Layout ────────────────────────────────

  /**
   * @brief Graphics-sheet free space and reserved sheets. Empty when the
   * optional `graphics_sheet_regions` section is absent.
   */
  [[nodiscard]] const GraphicsSheetLayout& graphics_sheet_layout() const {
    return graphics_sheet_layout_;
  }

  /**
   * @brief Per-world $DF-$FE graphics sheet window declaration when present.
   */
  [[nodiscard]] const std::optional<GraphicsSheetWindowManifest>&
  graphics_sheet_window() const {
    return graphics_sheet_window_;
  }

  /**
   * @brief Optional OOSO expanded dungeon object declaration when present.
   */
  [[nodiscard]] const std::optional<ExpandedEntityManifest>& expanded_objects()
      const {
    return expanded_objects_;
  }

  /**
   * @brief Optional OOSD expanded dungeon door declaration when present.
   */
  [[nodiscard]] const std::optional<ExpandedEntityManifest>& expanded_doors()
      const {
    return expanded_doors_;
  }

  // ─── Protected Regions ──────────────────────────────────

  [[nodiscard]] const std::vector<ProtectedRegion>& protected_regions() const {
    return protected_regions_;
  }

  [[nodiscard]] const std::vector<SnesAddressRange>& editor_managed_regions()
      const {
    return editor_managed_regions_;
  }

  [[nodiscard]] const std::unordered_map<uint8_t, OwnedBank>& owned_banks()
      const {
    return owned_banks_;
  }

  // ─── Write Conflict Analysis ─────────────────────────────

  /**
   * @brief Analyze a set of address ranges for write conflicts.
   *
   * For each range [start, end), checks if any addresses are owned by the
   * ASM layer. Returns one WriteConflict per conflicting region (not per byte).
   * Useful for pre-save diagnostics in the dungeon/overworld editors.
   */
  [[nodiscard]] std::vector<WriteConflict> AnalyzeWriteRanges(
      const std::vector<std::pair<uint32_t, uint32_t>>& ranges) const;

  /**
   * @brief Analyze a set of PC-offset ranges for write conflicts.
   *
   * Editors typically operate on raw ROM offsets (PC). The hack manifest uses
   * SNES addresses (LoROM) as emitted by `org $XXXXXX` in ASM.
   *
   * This helper converts PC ranges to SNES ranges (splitting at LoROM bank
   * boundaries) and then runs the same conflict analysis.
   */
  [[nodiscard]] std::vector<WriteConflict> AnalyzePcWriteRanges(
      const std::vector<std::pair<uint32_t, uint32_t>>& pc_ranges) const;

  // ─── Project Registry ────────────────────────────────────

  /**
   * @brief Load project registry data from the code folder.
   *
   * Loads dungeons.json, overworld.json, and resource labels from
   * oracle_resource_labels.json (unified) or oracle_room_labels.json (legacy).
   */
  absl::Status LoadProjectRegistry(const std::string& code_folder);

  [[nodiscard]] const ProjectRegistry& project_registry() const {
    return project_registry_;
  }

  [[nodiscard]] bool HasProjectRegistry() const {
    return !project_registry_.dungeons.empty() ||
           !project_registry_.all_resource_labels.empty() ||
           project_registry_.story_events.loaded();
  }

  // ─── Oracle Progression (SRAM) ─────────────────────────────

  // Updates story event completion coloring based on progression state parsed
  // from an emulator SRAM file (.srm).
  void SetOracleProgressionState(const OracleProgressionState& state);

  // Clears any loaded progression state and resets story graph status to
  // default (no progress).
  void ClearOracleProgressionState();

  [[nodiscard]] std::optional<OracleProgressionState> oracle_progression_state()
      const {
    return oracle_progression_state_;
  }

  // ─── Build Pipeline ───────────────────────────────────────

  [[nodiscard]] const BuildPipeline& build_pipeline() const {
    return build_pipeline_;
  }

  // ─── Metadata ─────────────────────────────────────────────

  [[nodiscard]] const std::string& hack_name() const { return hack_name_; }
  [[nodiscard]] int manifest_version() const { return manifest_version_; }
  [[nodiscard]] int total_hooks() const { return total_hooks_; }

  const std::optional<LyraPrivateReservation>& lyra_private_reservation()
      const {
    return lyra_private_reservation_;
  }

 private:
  void Reset();
  [[nodiscard]] const ProtectedRegion* FindProtectedRegion(
      uint32_t address) const;

  std::optional<LyraPrivateReservation> lyra_private_reservation_;
  bool loaded_ = false;
  int manifest_version_ = 0;
  std::string hack_name_;
  int total_hooks_ = 0;

  // Protected regions (vanilla bank hooks) — sorted by start address
  std::vector<ProtectedRegion> protected_regions_;

  // Exact manifest-v3 regions that remain yaze-owned inside otherwise owned
  // banks. Sorted, disjoint, and stored as canonical LoROM addresses.
  std::vector<SnesAddressRange> editor_managed_regions_;

  // Bank ownership lookup
  std::unordered_map<uint8_t, OwnedBank> owned_banks_;

  // Room tag lookup by tag ID
  std::unordered_map<uint8_t, RoomTagEntry> room_tag_map_;
  std::vector<RoomTagEntry> room_tags_;

  // Feature flags by name
  std::unordered_map<std::string, FeatureFlag> feature_flag_map_;
  std::vector<FeatureFlag> feature_flags_;

  // SRAM variable lookup by address
  std::unordered_map<uint32_t, SramVariable> sram_map_;
  std::vector<SramVariable> sram_variables_;

  // Message layout
  MessageLayout message_layout_{};

  // Optional canonical source contract for the minecart track table.
  MinecartTrackLayout minecart_track_layout_{};

  // Explicit dungeon stream layouts, indexed by stream kind.
  std::unordered_map<DungeonStreamType, DungeonStreamLayout>
      dungeon_stream_layouts_;

  // Optional graphics-sheet free space and reserved sheets.
  GraphicsSheetLayout graphics_sheet_layout_{};
  std::optional<GraphicsSheetWindowManifest> graphics_sheet_window_;

  // Optional OOSO expanded dungeon objects and OOSD expanded doors contracts.
  std::optional<ExpandedEntityManifest> expanded_objects_;
  std::optional<ExpandedEntityManifest> expanded_doors_;

  // Build pipeline
  BuildPipeline build_pipeline_;

  // Project registry (loaded from code_folder JSON files)
  ProjectRegistry project_registry_;

  // Optional: live progression state derived from SRAM/.srm. This is used to
  // color story event nodes and can be updated at runtime by editor panels.
  std::optional<OracleProgressionState> oracle_progression_state_;
};

}  // namespace yaze::core

#endif  // YAZE_CORE_HACK_MANIFEST_H
