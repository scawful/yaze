#ifndef YAZE_ZELDA3_DUNGEON_ROOM_STATE_MANIFEST_H
#define YAZE_ZELDA3_DUNGEON_ROOM_STATE_MANIFEST_H

#include <array>
#include <bitset>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"
#include "zelda3/dungeon/room_collision.h"

namespace yaze {
class Rom;
}

namespace yaze::zelda3 {

class ExpandedEntityCatalog;
class Room;

// A room-state manifest names the alternative states of a dungeon room that
// the game selects at runtime from a save-RAM bit (for example a water room
// that is drained or flooded). Each state says where its object stream and
// its collision run list come from: a file, or "native" for the saved room.
//
// The manifest describes; it never writes. A state is a read-only view of a
// room, and loading one leaves the ROM and the saved room untouched.
//
// Schema, version 1 (unknown keys are rejected):
//   {
//     "version": 1,
//     "description": "...",                       optional
//     "source": "Dungeons/d4_water_control.asm",  optional
//     "rooms": [
//       {
//         "room_id": "0x25",                      int or hex string
//         "label": "...",                         optional
//         "states": [
//           {
//             "name": "high",                     [a-z0-9_-]+, unique per room
//             "label": "...",                     optional
//             "note": "...",                      optional
//             "when": [                           all must hold; may be empty
//               { "address": "0x7EF411", "mask": "0x04", "set": true,
//                 "symbol": "WaterGateStates" }   symbol optional
//             ],
//             "objects": "native" | { "file": "<path relative to the root>" },
//             "collision": "native" | { "file": "<path relative to the root>" }
//           }
//         ]
//       }
//     ]
//   }
inline constexpr int kRoomStateManifestVersion = 1;
inline constexpr char kDefaultD4WaterControlAsmPath[] =
    "Dungeons/d4_water_control.asm";
inline constexpr char kDefaultSramAsmPath[] = "Core/sram.asm";

// Returns true when `path` targets a gitignored build-generated room-state
// artifact under `Dungeons/generated/`.
bool IsBuildGeneratedRoomStatePath(const std::filesystem::path& path);

// Returns the producer command responsible for generating `path` under
// `Dungeons/generated/` (empty when `path` is not build-generated).
std::string BuildGeneratedRoomStateProducer(const std::filesystem::path& path);

// One save-RAM bit test. `set` true means (byte & mask) != 0.
struct RoomStateCondition {
  uint32_t address = 0;  // SNES address, for example 0x7EF411.
  uint8_t mask = 0;
  bool set = false;
  std::string symbol;

  bool operator==(const RoomStateCondition&) const = default;
};

// Where a state's data comes from. `native` means the saved room.
struct RoomStateSource {
  bool native = true;
  std::string file;  // Relative path; empty when native or composite.
  // True when ASM discovery finds an incbin slice (:a..b), multiple incbins,
  // or inline db/dw/dl/dd directives under the label rather than one whole bin.
  bool composite_asm = false;
  // True when `file` lives under `Dungeons/generated/` (a gitignored build
  // output regenerated during ROM build, never edited in place).
  bool build_generated = false;
  std::string asm_label;
  std::string unsupported_reason;
  std::string build_producer;
  // Every file path referenced by `incbin "..."` directives under this ASM
  // label, including sliced/composite labels.
  std::vector<std::string> referenced_files;

  bool operator==(const RoomStateSource&) const = default;
};

struct RoomStateDefinition {
  std::string name;
  std::string label;
  std::string note;
  std::vector<RoomStateCondition> when;
  RoomStateSource objects;
  RoomStateSource collision;
};

struct RoomStateSet {
  int room_id = 0;
  std::string label;
  std::vector<RoomStateDefinition> states;

  const RoomStateDefinition* FindState(std::string_view name) const;
};

struct RoomStateManifest {
  int version = kRoomStateManifestVersion;
  std::string description;
  std::string source;
  std::vector<RoomStateSet> rooms;

  const RoomStateSet* FindRoom(int room_id) const;
};

absl::StatusOr<RoomStateManifest> ParseRoomStateManifest(
    std::string_view json_text);
absl::StatusOr<RoomStateManifest> LoadRoomStateManifestFile(
    const std::filesystem::path& path);

// Discovers D4 room water states dynamically by tracing D4Water_SelectObjects
// and D4Water_ApplyCollision in Dungeons/d4_water_control.asm. Labels built
// from incbin slices (:a..b), multiple incbins, or inline db/dw data are
// marked composite_asm with an explicit unsupported_reason instead of being
// flattened to a raw .bin file. Labels pointing under Dungeons/generated/ keep
// their generated path and are marked build_generated (read-only) with their
// producer command.
absl::StatusOr<RoomStateManifest> DiscoverRoomStatesFromD4WaterAsm(
    const std::filesystem::path& root,
    const std::filesystem::path& asm_path = {});

// Object streams selected by the compiled game, including the native fallback
// for the open Spillway and full Center Pool. These are inspection views only.
struct WaterRoomObjects {
  int room_id;
  std::string state;
  uint32_t pc;
  uint32_t size;
};
absl::StatusOr<std::vector<WaterRoomObjects>> InspectD4WaterObjects(
    const Rom& rom, uint8_t water_gate_states);

// Identifies a composite ASM data label (incbin slice `:a..b`, multiple
// incbins, or inline db/dw/dl/dd directives) that references a `.bin` file.
struct CompositeAsmBinReference {
  std::string asm_path;
  std::string asm_label;
  std::string bin_path;
  std::string reason;
};

// Scans `asm_path` (defaulting to `<root>/Dungeons/d4_water_control.asm`) for
// any composite/sliced/inline data label whose `incbin` references
// `target_bin_path`. Returns std::nullopt when the ASM file does not exist or
// no composite label references `target_bin_path`.
absl::StatusOr<std::optional<CompositeAsmBinReference>>
FindCompositeAsmReferenceForBin(const std::filesystem::path& root,
                                const std::filesystem::path& target_bin_path,
                                const std::filesystem::path& asm_path = {});

// One record of the paired-water collision run format:
// `dw offset : db count, value`, list ended by `dw $FFFF`. Offsets 0..4095
// address COLMAPA ($7F2000) and 4096..8191 address COLMAPB ($7F3000), the same
// index space as RoomCollisionMaps::attributes.
struct RoomStateCollisionRun {
  uint16_t offset = 0;
  uint8_t count = 0;
  uint8_t value = 0;

  bool operator==(const RoomStateCollisionRun&) const = default;
};

// Strict decoder. A terminator-only list is valid and writes nothing. Rejects
// a missing terminator, trailing bytes, a truncated run, a zero count, a run
// that leaves the two maps, and a cell written twice.
absl::StatusOr<std::vector<RoomStateCollisionRun>> DecodeRoomStateCollisionRuns(
    absl::Span<const uint8_t> bytes);

int RoomStateCollisionCellCount(const std::vector<RoomStateCollisionRun>& runs);

// A state with its files read and validated.
struct ResolvedRoomState {
  int room_id = 0;
  RoomStateDefinition definition;
  // Encoded object stream, two header bytes first. Empty when the state uses
  // the saved room's objects.
  std::vector<uint8_t> object_stream;
  // Empty when the state writes no collision.
  std::vector<RoomStateCollisionRun> collision_runs;

  bool has_object_stream() const {
    return !definition.objects.native && !definition.objects.composite_asm;
  }
};

// Reads the named state's files below `root` and validates them. Every error
// names the room and the state.
absl::StatusOr<ResolvedRoomState> ResolveRoomState(
    const RoomStateManifest& manifest, int room_id, std::string_view state_name,
    const std::filesystem::path& root);

// Reads and validates only the named state's object stream below `root`.
// Refuses composite/sliced ASM object labels and 0-byte .bin files while
// leaving collision resolution independent.
absl::StatusOr<ResolvedRoomState> ResolveRoomStateObjects(
    const RoomStateManifest& manifest, int room_id, std::string_view state_name,
    const std::filesystem::path& root);

// True when the state's object stream is byte-identical to the stream the ROM
// stores for the room (or the state is native). A state whose stream differs
// from every saved stream is one the editor cannot edit yet.
absl::StatusOr<bool> RoomStateObjectsMatchSaved(const Rom& rom,
                                                const ResolvedRoomState& state);

// Loads the room as the state shows it. The result has no unsaved changes.
Room LoadRoomForState(Rom* rom, const ResolvedRoomState& state,
                      const ExpandedEntityCatalog* catalog = nullptr,
                      bool expanded_object_records = false);

// The collision the game ends up with for a state, in load order: tile
// attributes from the drawn room, then the room's custom collision (COLMAPA),
// then the state's run list. `room` must be loaded and rendered.
struct RoomStateCollision {
  RoomCollisionMaps maps;
  // Cells the state's run list wrote.
  std::bitset<kRoomCollisionBytes> state_written;
};
RoomStateCollision ComputeRoomStateCollision(
    const Rom& rom, const Room& room,
    const std::vector<RoomStateCollisionRun>& runs);

// What the collision says a cell is, for water authoring.
enum class WaterCellClass : uint8_t {
  kDry = 0,
  kShallow,       // $09 on either map.
  kDeep,          // $08 on either map: swim.
  kDive,          // $08 on COLMAPB over passable $00 on COLMAPA.
  kUnknownWater,  // Water-related, not classified.
};
inline constexpr int kWaterCellClassCount = 5;

const char* WaterCellClassName(WaterCellClass cell_class);

// The tint every consumer uses for a class, so the z3ed render and the editor
// overlay agree. Dry is fully transparent.
struct WaterCellClassRgba {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
  uint8_t a = 0;
};
WaterCellClassRgba WaterCellClassTint(WaterCellClass cell_class);

// `water_sourced` is true when a water stair, water hop or water ladder object
// wrote the cell (CollisionSource::kWater).
//
// The dive rule is Oracle of Secrets' Zora Mask rule (Masks/zora_mask.asm,
// Dungeons/dive_gate.asm): a dive moves Link from the lower map to the upper
// map and holds only while the upper-map cell is passable. Dive is a player
// state, not a tile value, so no collision byte alone means "dive".
WaterCellClass ClassifyWaterCell(uint8_t upper, uint8_t lower,
                                 bool water_sourced);

struct RoomWaterClassMap {
  std::array<WaterCellClass, kCollisionMapTiles> cells{};
  std::array<int, kWaterCellClassCount> counts{};

  WaterCellClass at(int x, int y) const { return cells[y * 64 + x]; }
  int count(WaterCellClass cell_class) const {
    return counts[static_cast<size_t>(cell_class)];
  }
};
RoomWaterClassMap ClassifyRoomWater(const RoomCollisionMaps& maps);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_ROOM_STATE_MANIFEST_H
