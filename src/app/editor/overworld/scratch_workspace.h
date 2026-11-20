#ifndef YAZE_APP_EDITOR_OVERWORLD_SCRATCH_WORKSPACE_H_
#define YAZE_APP_EDITOR_OVERWORLD_SCRATCH_WORKSPACE_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "app/editor/overworld/painting/tile_brush.h"

namespace yaze::editor {

// Human- and agent-readable semantic label attached to a single Tile16 ID.
struct ScratchTileLabel {
  int tile_id = 0;  // 0..0xFFFF
  std::string name;
  std::string category;  // e.g. "sand", "grass", "transition", "water", "cliff"
  std::vector<std::string> tags;
  std::string notes;    // placement / adjacency guidance
  int source_map = -1;  // optional map context (-1 = any)

  bool operator==(const ScratchTileLabel& other) const = default;
};

// Named sub-region inside a ScratchPage capturing a canonical tile pattern
// (such as a sand-to-grass corner, beach curve, or cliff transition).
struct ScratchPatternAnnotation {
  uint64_t id = 0;
  std::string name;
  std::string
      role;  // e.g. "corner", "edge", "transition", "island", "landmark"
  int x = 0;
  int y = 0;
  int width = 1;
  int height = 1;
  std::vector<std::string> tags;
  std::string notes;

  bool operator==(const ScratchPatternAnnotation& other) const = default;
};

// Detached layouts contain Tile16 references, never world-map mutations.
struct ScratchPage {
  uint64_t id = 1;
  std::string name = "Scratch Space";
  int width = 16;
  int height = 16;
  bool in_use = false;
  int source_map = -1;
  std::array<std::array<int, 32>, 32> tile_data{};  // [x][y]
  std::vector<std::string> tags;
  std::string notes;
  std::vector<ScratchPatternAnnotation> patterns;
  uint64_t next_pattern_id = 1;

  bool operator==(const ScratchPage& other) const;
  TileBrush AsBrush() const;
  TileBrush PatternAsBrush(const ScratchPatternAnnotation& pattern) const;
};

struct ScratchWorkspaceState {
  std::vector<ScratchPage> pages = {ScratchPage{}};
  uint64_t selected_id = 1;
  uint64_t next_id = 2;
  std::map<int, ScratchTileLabel> tile_labels;

  bool operator==(const ScratchWorkspaceState& other) const;
};

class ScratchWorkspace {
 public:
  static constexpr size_t kMaxPages = 32;
  static constexpr size_t kMaxPatternsPerPage = 128;
  static constexpr size_t kMaxTileLabels = 1024;

  static std::vector<std::string> ParseTagsCsv(absl::string_view csv);
  static std::string JoinTagsCsv(const std::vector<std::string>& tags);

  const ScratchWorkspaceState& state() const { return state_; }
  void Restore(const ScratchWorkspaceState& state);
  ScratchPage& current();
  const ScratchPage& current() const;
  bool Select(uint64_t id);
  absl::Status AddPage(bool duplicate = false);
  absl::Status DeletePage();
  absl::Status Rename(absl::string_view name);
  absl::Status Resize(int width, int height);
  absl::Status Stamp(const TileBrush& brush, int x, int y);
  absl::Status Capture(const TileBrush& brush, int source_map);
  void Clear();

  // Page-level metadata (tags & authoring notes).
  absl::Status SetPageMetadata(std::vector<std::string> tags,
                               absl::string_view notes);

  // Sub-region pattern annotations on the current page.
  absl::StatusOr<uint64_t> AddPattern(ScratchPatternAnnotation pattern);
  absl::Status UpdatePattern(const ScratchPatternAnnotation& pattern);
  absl::Status RemovePattern(uint64_t pattern_id);
  const ScratchPatternAnnotation* FindPattern(uint64_t pattern_id) const;
  std::vector<const ScratchPatternAnnotation*> PatternsAtCell(int x,
                                                              int y) const;

  // Workspace-wide labeled Tile16 reference dictionary.
  absl::Status SetTileLabel(ScratchTileLabel label);
  bool RemoveTileLabel(int tile_id);
  const ScratchTileLabel* FindTileLabel(int tile_id) const;

  // V1 is the original single ScratchPad.dat; V2 supports multi-page workspaces
  // plus optional page notes/tags, named pattern regions, and Tile16 labels.
  // Invalid input never mutates state.
  absl::Status Parse(absl::string_view contents);
  std::string Serialize() const;
  absl::Status Load(const std::filesystem::path& path);
  // Reject another session's changes instead of silently overwriting its pages.
  absl::Status Save(const std::filesystem::path& path);

  // Exports a clean, agent- and human-readable JSON Pattern Book
  // ("yaze.overworld_pattern_book.v1") containing labeled Tile16 definitions,
  // named pattern sub-regions with resolved tile legends, and active layouts.
  std::string ExportPatternBookJson() const;
  absl::Status ExportPatternBook(const std::filesystem::path& path) const;
  // Merges Tile16 labels, layouts, and pattern annotations from a Pattern Book
  // JSON document into this workspace without discarding existing pages.
  absl::Status ImportPatternBookJson(absl::string_view contents);
  absl::Status ImportPatternBook(const std::filesystem::path& path);

 private:
  ScratchWorkspaceState state_;
  std::optional<std::string> saved_contents_;
  bool file_loaded_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_SCRATCH_WORKSPACE_H_
