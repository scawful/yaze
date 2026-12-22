#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"
#include "app/editor/graphics/graphics_scratch_asset.h"
#include "app/editor/overworld/live_proposal.h"
#include "core/actor_proposal.h"

namespace yaze::editor::pencil {

// Read-only input from the paired Mac helper. Files are never discovered via
// a path in a packet, and a preview never grants permission to edit a project.
struct Source {
  std::filesystem::path home, project, rom;
  std::string project_id;
};

struct Row {
  int64_t identity;
  int source, object, x, y, size;
  bool operator==(const Row&) const = default;
};

struct Binding {
  int layer, size, options, expanded, flags;
  bool both, editable;
};

enum class Kind {
  kTerrain,
  kRoom,
  kSheet,
  kStudy,
  kSprite,
  kObjectArt,
  kDialogue
};
struct DialogueDraft {
  int id = 0;
  std::string bank, before, after;
};
struct Review {
  Kind kind;
  int id = 0, variant = 0;
  std::filesystem::path path, image;
  std::string revision, image_sha, window, summary;
  std::optional<LiveProposal> terrain;
  std::vector<Row> original, rows;
  std::vector<Binding> bindings;
  std::string pixels, study;
  int bpp = 0;
  std::vector<core::ActorPixel> edits;
  std::vector<DialogueDraft> dialogue_drafts;
  std::string dialogue_diff;
  // Sprite packs and room-bound tiles can only become independent drawings.
  std::vector<GraphicsScratchAsset> draft_pages;
  bool detached() const {
    return kind == Kind::kStudy || kind == Kind::kSprite ||
           kind == Kind::kObjectArt;
  }
  bool read_only() const { return kind == Kind::kDialogue; }
};

std::filesystem::path Home();
absl::StatusOr<std::string> SavedVersion(const Source& source);
std::vector<std::filesystem::path> List(const std::filesystem::path& home);
absl::StatusOr<Review> Read(const Source& source, const std::string& version,
                            const std::filesystem::path& path);
absl::StatusOr<DungeonRoomDocument> Place(const Review& review,
                                          const DungeonRoomDocument& room);

}  // namespace yaze::editor::pencil
