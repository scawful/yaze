#ifndef YAZE_CLI_HANDLERS_GAME_DUNGEON_EDIT_COMMANDS_INTERNAL_H_
#define YAZE_CLI_HANDLERS_GAME_DUNGEON_EDIT_COMMANDS_INTERNAL_H_

#include "cli/handlers/game/dungeon_edit_commands.h"

#include "zelda3/dungeon/room_pattern.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "app/gfx/types/snes_palette.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/handlers/game/dungeon_render_object_plan.h"
#include "cli/util/hex_util.h"
#include "core/dungeon_stream_layout_adapter.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "rom/write_fence.h"
#include "util/macro.h"
#include "zelda3/dungeon/chest_edit.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/object_draw_code.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/pot_item_position.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_header_allocator.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/dungeon/track_collision_generator.h"
#include "zelda3/game_data.h"
#include "zelda3/resource_labels.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {
namespace cli {
namespace handlers {

absl::StatusOr<uint32_t> ResolveRoomHeaderPcStrict(const Rom& rom, int room_id);
absl::Status CheckReopenedRoomObjects(const std::vector<uint8_t>& image,
                                      int room_id,
                                      const zelda3::Room& expected);
absl::Status CheckReopenedRoomChests(const std::vector<uint8_t>& image,
                                     int room_id, const zelda3::Room& expected);

namespace dungeon_edit_internal {

using util::ParseHexString;

absl::StatusOr<std::string> GetRequiredString(
    const resources::ArgumentParser& parser, const char* name);
absl::StatusOr<int> GetRequiredInt(const resources::ArgumentParser& parser,
                                   const char* name);
absl::StatusOr<int> GetOptionalInt(const resources::ArgumentParser& parser,
                                   const char* name, int default_value);
absl::StatusOr<int> GetRequiredHex(const resources::ArgumentParser& parser,
                                   const char* name);
absl::Status ValidateRoomId(int room_id, const Rom* rom = nullptr);
absl::Status SaveRomWithBackup(Rom* rom, resources::OutputFormatter& formatter);

template <typename Mutation>
absl::Status MutateAndSaveRomWithBackup(Rom* rom,
                                        resources::OutputFormatter& formatter,
                                        Mutation&& mutation) {
  ScopedRomTransaction transaction(*rom);

  auto write_status = std::forward<Mutation>(mutation)();
  if (!write_status.ok()) {
    formatter.AddField("write_error", std::string(write_status.message()));
    return write_status;
  }
  formatter.AddField("write_status", "success");

  RETURN_IF_ERROR(SaveRomWithBackup(rom, formatter));
  transaction.Commit();
  return absl::OkStatus();
}

struct StreamSaveManifestContext {
  core::HackManifest manifest;
  zelda3::DungeonStreamLayout allocator_layout;
  // A standalone --manifest is a safety capability, not permission to ignore
  // ownership. Unlike a project, the CLI has no separate policy setting, so
  // protected writes are always blocked.
  project::RomWritePolicy write_policy = project::RomWritePolicy::kBlock;
};

absl::StatusOr<std::optional<StreamSaveManifestContext>>
LoadStreamSaveManifestContext(const resources::ArgumentParser& parser,
                              core::DungeonStreamType stream_type);
absl::StatusOr<std::optional<std::string>> LayoutIntent(
    const resources::ArgumentParser& parser);
absl::StatusOr<std::unique_ptr<Rom>> LoadScratchRom(
    const std::vector<uint8_t>& image, const Rom* admission_source = nullptr);
int TotalWriteRangeBytes(
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges);
void EmitWriteRanges(resources::OutputFormatter& formatter,
                     const std::vector<std::pair<uint32_t, uint32_t>>& ranges);
absl::Status SaveNativeRoomObjects(
    Rom* rom, int room_id, const zelda3::Room& room,
    const StreamSaveManifestContext* manifest_context, bool do_write,
    resources::OutputFormatter& formatter);
absl::Status ValidateObjectSaveManifestConflicts(
    const Rom& source_rom, int room_id, const zelda3::Room& pending_room,
    const StreamSaveManifestContext& context);
bool ContainsRoomId(const std::vector<uint32_t>& room_ids, int room_id);
bool IsLoRomDataPointer(uint32_t snes_address);
bool IsValidRomRange(const Rom& rom, uint64_t start, uint64_t length);
absl::Status ValidateDungeonWriteBaseline(const Rom& rom,
                                          bool strip_header = false);

}  // namespace dungeon_edit_internal
}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_CLI_HANDLERS_GAME_DUNGEON_EDIT_COMMANDS_INTERNAL_H_
