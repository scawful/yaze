#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/source_artifact_publisher.h"
#include "nlohmann/json_fwd.hpp"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

namespace yaze::zelda3 {

// Resolve the same project-authored SNES words used by both room rendering
// and the editable frame. A document can be inline or referenced by a kit.
absl::StatusOr<DoorFramePatternSet> ReadProjectDoorFrameSet(
    const nlohmann::json& binding, const nlohmann::json& document,
    const std::filesystem::path& frame_source);

// A project stamp is consumed twice: by the source preview (JSON) and by
// the cartridge assembler (literal dw rows). Capture both before editing.
struct DoorFrameDocument {
  static absl::StatusOr<DoorFrameDocument> Open(
      const std::filesystem::path& code, const std::string& kit,
      std::string_view role, std::optional<uint16_t> native_offset);
  absl::StatusOr<std::vector<core::SourceArtifactUpdate>> Changes() const;
  std::string label;
  ResolvedTilePatternGrid grid;
  std::filesystem::path json_path;
  std::filesystem::path asm_path;
  std::string json_before;
  std::string asm_before;
  std::vector<size_t> asm_digits;
  std::vector<uint16_t> native_offsets;
  std::vector<uint16_t> original;
};

absl::Status PublishFrameChanges(
    std::vector<core::SourceArtifactUpdate> changes);
}  // namespace yaze::zelda3
