#ifndef YAZE_APP_EDITOR_MESSAGE_MESSAGE_SOURCE_SYNC_H_
#define YAZE_APP_EDITOR_MESSAGE_MESSAGE_SOURCE_SYNC_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/message/message_data.h"
#include "core/project.h"

namespace yaze::editor {

// One declared overflow region for expanded messages that do not fit the
// manifest's primary data range. Declared in the canonical bundle's
// "overflow.slots" array, in fill order. start/end are inclusive canonical
// LoROM addresses in one bank. owner names who owns the neighbouring bytes;
// after_label/before_label (optional) are Asar labels the generated include
// asserts against so a neighbour that grows into the slot fails the build.
struct MessageOverflowSlot {
  std::string name;
  uint32_t start = 0;
  uint32_t end = 0;
  std::string owner;
  std::string after_label;
  std::string before_label;

  size_t capacity() const;
};

// The canonical bundle's optional "overflow" object. primary_tail_reserve
// keeps that many bytes free at the end of the primary range for
// hand-written text the hack assembles right after the generated $FF.
struct MessageOverflowConfig {
  size_t primary_tail_reserve = 0;
  std::vector<MessageOverflowSlot> slots;
};

// Where one expanded message landed: primary data range (slot_index < 0) or
// an overflow slot. address is the SNES address of the message's first byte.
struct MessagePlacement {
  int local_id = 0;
  int slot_index = -1;
  uint32_t address = 0;
};

struct MessageOverflowSlotUsage {
  std::string name;
  uint32_t start = 0;
  uint32_t end = 0;
  size_t used = 0;
  size_t capacity = 0;
  int message_count = 0;
  bool hosts_install_routine = false;
};

// Name of the generated routine that copies the spilled messages' 24-bit
// pointers into the WRAM pointer table ($7F71C0 + id*3). The hack calls it
// (M/X any width, DBR any) after the vanilla pointer walker has run.
inline constexpr char kMessageOverflowInstallLabel[] =
    "MessageOverflow_InstallPointers";

// A validated, complete source bank read without touching ROM bytes or generated
// output. IDs in messages remain bank-local; first_expanded_id is the display base.
struct MessageSourceSnapshot {
  std::filesystem::path canonical_bundle_path;
  std::string source_sha256;
  int first_expanded_id = 0;
  // Address is the PC offset where each message's text lands, including
  // messages placed in an overflow slot.
  std::vector<MessageData> messages;
  std::vector<MessageOverflowSlot> overflow_slots;
  size_t primary_tail_reserve = 0;
};

absl::StatusOr<MessageSourceSnapshot> LoadMessageSource(
    const project::YazeProject& project);

struct MessageSourceSyncOptions {
  // Source synchronization is a dry-run unless this is explicitly enabled.
  bool write = false;

  // Required in write mode. This is compared with the SHA-256 of the exact
  // canonical bundle bytes immediately before publication.
  std::string expected_source_sha256;
};

struct MessageSourceSyncResult {
  std::filesystem::path canonical_bundle_path;
  std::filesystem::path generated_asm_include_path;

  int first_expanded_id = 0;
  // Bank size after the merge. It may exceed the manifest count when the
  // incoming bundle appends new messages after the last canonical ID.
  int last_expanded_id = 0;
  int expanded_count = 0;
  int appended_count = 0;
  int incoming_updates = 0;
  size_t encoded_size = 0;
  size_t capacity = 0;

  // Overflow placement. primary_used counts the bytes emitted into the
  // primary range, including one $7F stub per spilled message and the final
  // $FF. Without declared slots, spilled_count is always 0.
  size_t primary_used = 0;
  // Primary bytes available to generated messages: capacity minus the
  // declared primary_tail_reserve.
  size_t primary_capacity = 0;
  int spilled_count = 0;
  int first_spilled_id = 0;
  std::vector<MessageOverflowSlotUsage> overflow_slots;

  std::string source_sha256_before;
  std::string proposed_source_sha256;
  bool changed = false;
  bool wrote = false;
};

// Compute the lowercase SHA-256 used by canonical source/include provenance.
std::string ComputeMessageSourceSha256(std::string_view content);

// ROM writes of the expanded bank stay refused. The durable copy is the
// canonical bundle; the generated include is produced by source sync.
inline constexpr char kOracleExpandedRomWriteRefusal[] =
    "Oracle of Secrets expanded messages are owned by ASM. No message "
    "bytes were written. Publish Data/dialogue/expanded_messages.json through "
    "Yaze source sync, which regenerates Core/Generated/expanded_messages.asm, "
    "then rebuild Oracle of Secrets and reopen the rebuilt ROM.";

// Merge a validated expanded-message subset into the complete canonical
// project bundle and render its deterministic Asar include.
//
// Messages are placed in ID order: the primary range holds a prefix, and
// when the canonical bundle declares overflow.slots the remaining tail spills
// into those slots in order. A spilled message keeps a one-byte $7F stub in
// the primary range so the vanilla sequential pointer walker still counts it;
// the generated MessageOverflow_InstallPointers routine then installs the
// real 24-bit pointers. Without overflow.slots the include has no org and is
// identical to the pre-overflow format.
//
// An incoming bundle may carry its own "overflow" object; it then replaces
// the canonical one. Otherwise the canonical declaration is kept.
//
// Both publication targets come from messages.source in the project's loaded
// hack manifest. The paths must remain within the project root after symlink
// resolution. No ROM is opened or mutated by this service.
absl::StatusOr<MessageSourceSyncResult> SyncMessageSource(
    const project::YazeProject& project,
    const std::filesystem::path& incoming_bundle_path,
    const MessageSourceSyncOptions& options = {});

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_MESSAGE_MESSAGE_SOURCE_SYNC_H_
