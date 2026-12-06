#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_REFS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_REFS_H_

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "rom/rom.h"

namespace yaze {
namespace project {
class YazeProject;
}
namespace cli {
namespace overworld {

// ZSCustomOverworld overlay streams: one 24-bit SNES pointer per map at this
// PC, valid for maps $00-$9F. Each stream is LDA #imm16 / STA abs / STA abs,X /
// INC A, ending in RTL. Every STA draws the current A as a Tile16 ID.
inline constexpr int kOverlayStreamPointerPc = 0x77677;
inline constexpr int kOverlayStreamMapCount = 0xA0;
// Expanded Tile16 definitions: four SNES words (8 bytes) per ID.
inline constexpr int kExpandedTile16Pc = 0x1E8000;
inline constexpr int kExpandedTile16Count = 0x1000;
// A stream with more stores than this is treated as missing its RTL.
inline constexpr int kOverlayStreamMaxStores = 1024;

// Tile16 ID -> overlay users ("ov1B" for a stream, an ASM label otherwise).
using Tile16Users = std::map<uint16_t, std::set<std::string>>;

// Decodes every active overworld event overlay stream (both ZSCustomOverworld
// 24-bit pointer tables at $077677 for ov00-ov9F and vanilla bank-$0E 16-bit
// tables at $077664, supporting LDA/LDX #imm, STA abs/abs,X/long, INC A,
// REP/SEP, and RTL/RTS). Fails on an unknown opcode, an invalid/out-of-range
// pointer, or a stream without RTL/RTS.
absl::StatusOr<Tile16Users> CollectOverlayStreamTile16Refs(const Rom& rom);

// Adds `LDA.w #$hhhh` immediates below kExpandedTile16Count from overlay ASM
// source, attributed to the most recent `Label:` (or `fallback_user`).
void AddOverlayAsmTile16Refs(const std::string& asm_text,
                             const std::string& fallback_user,
                             Tile16Users* refs);

// Tile16 IDs referenced in ASM source via `#$0hhh` immediates, Tile16-scoped
// `!Symbol = $0hhh` defines, or `dw $0hhh` words inside Tile16-related tables
// and hook patches. Used as a conservative exclusion for --free / auto IDs.
std::set<uint16_t> CollectAsmTile16Constants(const std::string& asm_text);

// Recursively scans `.asm` files under `root` (skipping dot-prefixed entries)
// and merges CollectAsmTile16Constants results.
absl::StatusOr<std::set<uint16_t>> CollectAsmTile16ConstantsFromDir(
    const std::string& root, int* files_scanned = nullptr);

// Tile16 IDs below `limit` that no map screen, overlay stream, pin ledger, or
// (when `asm_root` is set) ASM Tile16 reference uses. Loads the overworld from
// `rom`. `stats` (optional) receives the counts the refs command prints.
struct FreeTile16Stats {
  int screens_scanned = 0;
  int map_used_ids = 0;
  int stream_ids = 0;
  int asm_files_scanned = 0;
  int asm_constant_ids = 0;
};
absl::StatusOr<std::vector<uint16_t>> CollectFreeTile16Ids(
    Rom* rom, const Tile16Users& extra_refs,
    const std::optional<std::string>& asm_root, int limit,
    FreeTile16Stats* stats = nullptr);

// Lowercase hex of the ID's 8-byte definition (pin file format).
absl::StatusOr<std::string> Tile16DefinitionHex(const Rom& rom, uint16_t id);

// Read blocking IDs and consumers from a Tile16 pin ledger.
absl::StatusOr<Tile16Users> LoadTile16Pins(const std::string& path,
                                           bool include_warnings = false);

// Read and merge blocking IDs from repeatable and/or comma-separated `--pins`
// arguments.
absl::StatusOr<Tile16Users> LoadTile16PinFiles(
    const std::vector<std::string>& raw_pin_args);

// Auto-discover `Data/tile16_pins.json` and `Data/overlay_tile16_pins.json`
// from a code/ASM directory (or parent root when given an `Overworld` subdir).
absl::StatusOr<Tile16Users> DiscoverTile16PinsNearPath(
    const std::filesystem::path& path);

// A ledger under the project's code folder opts the project into protection.
absl::StatusOr<Tile16Users> LoadProjectTile16Protection(
    const project::YazeProject& project, const Rom& rom);

// Aggregate protected Tile16 IDs from event overlay streams, loaded project
// context, optional `--project` path, ROM-adjacent `project.yaze` / ancestor
// `Data/` ledgers, optional `--asm-root` directory, and explicit `--pins`.
absl::StatusOr<Tile16Users> ResolveTile16Protection(
    const Rom& rom, const project::YazeProject* project_context,
    const std::optional<std::string>& project_arg,
    const std::optional<std::string>& asm_root,
    const std::vector<std::string>& raw_pin_args);

// Allocation also excludes warning-class consumers. Manual writes continue
// to use the blocking-only ledger.
absl::StatusOr<Tile16Users> LoadTile16AllocationRefs(
    const std::filesystem::path& root, int* files_scanned = nullptr,
    int* constant_count = nullptr);

struct Tile16PinChange {
  uint16_t id = 0;
  std::string pinned;
  std::string current;
  std::set<std::string> users;
};

struct Tile16PinReport {
  int pinned = 0;
  int matched = 0;
  std::vector<Tile16PinChange> changed;
  std::vector<uint16_t> unpinned;  // referenced but missing from the pin file
};

// Compares each referenced ID with Oracle's Data/overlay_tile16_pins.json
// ({"tile16": {"611": {"def": "<16 hex>", "users": [...]}}}).
absl::StatusOr<Tile16PinReport> CompareTile16Pins(const Rom& rom,
                                                  const Tile16Users& refs,
                                                  const std::string& pins_json);

}  // namespace overworld

namespace handlers {

class OverworldTile16RefsCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-tile16-refs"; }
  std::string GetOutputTitle() const override {
    return "Overworld Tile16 References";
  }
  std::string GetDescription() const {
    return "List Tile16 IDs drawn by overworld overlay streams, find IDs no "
           "map or overlay uses, or check overlay IDs against a pin file";
  }
  std::string GetUsage() const override {
    return "overworld-tile16-refs [--overlay-asm <file.asm>] "
           "[--free [--asm-root <dir>]] [--pins <pins.json>] "
           "[--format <json|text>]";
  }
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    return absl::OkStatus();
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_REFS_H_
