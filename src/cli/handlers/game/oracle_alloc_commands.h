#ifndef YAZE_SRC_CLI_HANDLERS_GAME_ORACLE_ALLOC_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_ORACLE_ALLOC_COMMANDS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "core/hack_manifest.h"

namespace yaze::cli::handlers {

enum class OracleAllocKind {
  kRoom,
  kDungeonEntrance,
  kOwEntrance,
  kExit,
  kHole,
  kChest,
};

absl::StatusOr<OracleAllocKind> ParseOracleAllocKind(const std::string& raw);
std::string OracleAllocKindName(OracleAllocKind kind);
std::string OracleAllocSlotRegion(OracleAllocKind kind, int slot_id,
                                  const struct OracleAllocStatusReport& report);

struct OracleAllocDomainStatus {
  std::string kind;
  std::string source;
  int capacity = 0;
  int used = 0;
  int free = 0;
  int reclaimable = 0;
  bool blocked = false;
  std::string blocked_reason;
  std::vector<int> free_ids;
  std::vector<int> reclaimable_ids;
  // Empty slots the Oracle build claims at assembly time; never allocated.
  std::vector<int> reserved_ids;
  std::string reserved_reason;
  std::optional<int> first_free() const {
    if (free_ids.empty()) {
      return std::nullopt;
    }
    return free_ids.front();
  }
};

struct OracleAllocStatusReport {
  bool oosr_present = false;
  uint16_t oosr_version = 0;
  int room_count = 0;
  int regular_entrance_count = 0;
  std::string entrance_layout_kind;

  bool oosx_present = false;
  uint16_t oosx_version = 0;
  uint16_t oosx_flags = 0;
  std::vector<std::string> oosx_flags_active;
  uint32_t chests_snes = 0;
  uint32_t chests_pc = 0;
  bool holes_merged_with_entrances = false;

  OracleAllocDomainStatus room;
  OracleAllocDomainStatus dungeon_entrance;
  OracleAllocDomainStatus ow_entrance;
  OracleAllocDomainStatus exit;
  OracleAllocDomainStatus hole;
  OracleAllocDomainStatus chest;
  OracleAllocDomainStatus dungeon_id;
};

struct OracleAllocSlotEntry {
  int id = 0;
  std::string hex;
  std::string region;
  bool reclaimable = false;
};

struct OracleAllocNextResult {
  OracleAllocKind kind = OracleAllocKind::kRoom;
  std::string kind_name;
  std::string source;
  int capacity = 0;
  int used = 0;
  int free = 0;
  int requested = 1;
  std::vector<OracleAllocSlotEntry> allocated;
};

absl::StatusOr<OracleAllocStatusReport> InspectOracleAllocStatus(
    Rom* rom, const core::HackManifest* manifest = nullptr);

absl::StatusOr<OracleAllocNextResult> AllocateNextOracleSlots(
    Rom* rom, OracleAllocKind kind, int count = 1,
    bool include_reclaimable = false,
    const core::HackManifest* manifest = nullptr);

class OracleAllocStatusCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "oracle-alloc-status"; }
  std::string GetUsage() const override {
    return "oracle-alloc-status [--project <path>] [--format <json|text>] "
           "[--json]";
  }
  std::string GetOutputTitle() const override {
    return "Oracle Free-Slot Allocation Status";
  }
  bool SupportsJsonFlag() const override { return true; }
  Descriptor Describe() const override;

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OracleAllocNextCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "oracle-alloc-next"; }
  std::string GetUsage() const override {
    return "oracle-alloc-next "
           "--kind <room|dungeon-entrance|ow-entrance|exit|hole|chest> "
           "[--count <N>] [--reclaimable] [--project <path>] "
           "[--format <json|text>] [--json]";
  }
  std::string GetOutputTitle() const override {
    return "Oracle Next Free Slot";
  }
  bool SupportsJsonFlag() const override { return true; }
  Descriptor Describe() const override;

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_ORACLE_ALLOC_COMMANDS_H_
