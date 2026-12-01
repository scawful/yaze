#ifndef YAZE_CLI_HANDLERS_GAME_DUNGEON_RENDER_OBJECT_PLAN_H_
#define YAZE_CLI_HANDLERS_GAME_DUNGEON_RENDER_OBJECT_PLAN_H_

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "nlohmann/json.hpp"

namespace yaze {
class Rom;
namespace core {
class HackManifest;
}
namespace cli::resources {
class OutputFormatter;
}
namespace cli::handlers {

// One floor area a plan newly erases: an appended or moved pit mask ($0C2 /
// $0C3) drawn after a floor in the same list, or a floor moved ahead of one.
// Indices are the saved stream's object indices (describe-room numbering).
struct DungeonObjectPlanPitMaskWarning {
  int mask_index = -1;
  int floor_index = -1;
  int mask_id = 0, mask_x = 0, mask_y = 0, mask_size = 0, list = 0;
  int floor_id = 0, floor_x = 0, floor_y = 0, floor_size = 0;
  // Erased Tile8 rectangle.
  int x = 0, y = 0, width = 0, height = 0;
};

struct DungeonRenderObjectPreview {
  std::unique_ptr<Rom> rom;
  // Populated instead of `rom` when previewing edits against a read-only
  // compiled ROM whose object-loader hook cannot be written back to a ROM
  // image. Callers pass this stream directly to RenderRequest::object_stream_override.
  std::optional<std::vector<uint8_t>> encoded_object_stream;
  std::string source_stream_sha256;
  std::vector<std::pair<uint32_t, uint32_t>> write_ranges;
  int objects_before = 0;
  int objects_after = 0;
  int edit_count = 0;
  std::vector<DungeonObjectPlanPitMaskWarning> pit_mask_warnings;
};

// Adds `pit_mask_warning_count` and, when nonzero, a `pit_mask_warnings` array.
void AddPitMaskWarnings(
    const std::vector<DungeonObjectPlanPitMaskWarning>& warnings,
    resources::OutputFormatter& formatter);

// The bounded JSON input used by both render preview and persisted apply.
absl::StatusOr<nlohmann::json> LoadDungeonObjectPlanFile(
    const std::filesystem::path& path);

// Uses the normal room model, object-save plan and decoder on detached RAM.
// The source ROM, its filename/dirty state and all files remain untouched.
// Refuses compiled room-object loader hooks; used by persisted apply paths.
absl::StatusOr<DungeonRenderObjectPreview> StageDungeonRenderObjectPlan(
    const Rom& source, int room_id, const nlohmann::json& plan,
    const core::HackManifest* manifest = nullptr);

// Read-only render preview of an object plan. Editable ROMs run the full
// StageDungeonRenderObjectPlan path (checking allocation and manifest
// boundaries). ROMs with a validated compiled room-object loader hook encode
// and round-trip the edited stream in memory without modifying ROM bytes
// (`encoded_object_stream` is populated and `rom` stays null).
absl::StatusOr<DungeonRenderObjectPreview> PreviewDungeonRenderObjectPlan(
    const Rom& source, int room_id, const nlohmann::json& plan,
    const core::HackManifest* manifest = nullptr);

}  // namespace cli::handlers
}  // namespace yaze

#endif  // YAZE_CLI_HANDLERS_GAME_DUNGEON_RENDER_OBJECT_PLAN_H_
