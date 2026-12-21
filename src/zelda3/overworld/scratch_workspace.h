#ifndef YAZE_ZELDA3_OVERWORLD_SCRATCH_WORKSPACE_H_
#define YAZE_ZELDA3_OVERWORLD_SCRATCH_WORKSPACE_H_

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
#include "zelda3/overworld/tile_brush.h"

namespace yaze::zelda3 {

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
// (such as a Minish Cap portal, fountain, sand-to-grass corner, or cliff ramp).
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
// Cells hold Tile16 IDs (0..0xFFFF) or TileBrush::kTransparentTile (-1).
struct ScratchPage {
  uint64_t id = 1;
  std::string name = "Scratch Space";
  std::string
      category;  // e.g. "Castle", "Kalyxo", "Lyra", "Goron", "Sky", "Abyss", "Custom"
  // Optional biome catalog id (e.g. lyra_std) for agent brush matching.
  std::string biome_id;
  int width = 16;
  int height = 16;
  bool in_use = false;
  int source_map = -1;  // bound preview_map (-1 = follow active map)
  bool lock_preview_map = false;
  std::optional<int> palette_override;    // optional 0..255 area palette ID
  std::map<int, int> gfx_slot_overrides;  // slot (0..7) -> sheet ID (0..255)
  std::array<std::array<int, 32>, 32> tile_data{};  // [x][y], -1 = transparent
  std::vector<std::string> tags;
  std::string notes;
  std::vector<ScratchPatternAnnotation> patterns;
  uint64_t next_pattern_id = 1;

  bool operator==(const ScratchPage& other) const;
  int EffectivePreviewMap(int active_map) const {
    return (lock_preview_map && source_map >= 0) ? source_map : active_map;
  }
  bool HasPreviewOverrides() const {
    return palette_override.has_value() || !gfx_slot_overrides.empty();
  }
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
  static constexpr size_t kMaxPages = 128;
  static constexpr size_t kMaxPatternsPerPage = 128;
  static constexpr size_t kMaxTileLabels = 1024;
  static constexpr const char* kPatternBookSchemaV1 =
      "yaze.overworld_pattern_book.v1";
  static constexpr const char* kPatternBookSchemaV2 =
      "yaze.overworld_pattern_book.v2";

  static std::vector<std::string> ParseTagsCsv(absl::string_view csv);
  static std::string JoinTagsCsv(const std::vector<std::string>& tags);

  const ScratchWorkspaceState& state() const { return state_; }
  void Restore(const ScratchWorkspaceState& state);
  ScratchPage& current();
  const ScratchPage& current() const;
  ScratchPage* FindPageByName(absl::string_view name);
  const ScratchPage* FindPageByName(absl::string_view name) const;
  bool Select(uint64_t id);
  absl::Status AddPage(bool duplicate = false);
  absl::Status DeletePage();
  absl::Status Rename(absl::string_view name);
  absl::Status Resize(int width, int height);
  absl::Status Stamp(const TileBrush& brush, int x, int y);
  absl::Status Capture(const TileBrush& brush, int source_map);
  // Auto-pack a brush into the current page (finding open space or expanding up
  // to 32x32) and optionally attach a pattern annotation for the stamped rect.
  absl::StatusOr<std::pair<int, int>> CaptureIntoCurrentPage(
      const TileBrush& brush, absl::string_view pattern_name = "",
      absl::string_view pattern_role = "stamp");
  void Clear(bool transparent = false);

  // Page-level metadata (tags, authoring notes, category, and preview context).
  absl::Status SetPageMetadata(std::vector<std::string> tags,
                               absl::string_view notes);
  absl::Status SetPageCategory(absl::string_view category);
  absl::Status SetPageBiomeId(absl::string_view biome_id);
  absl::Status SetPagePreviewContext(int preview_map, bool lock_preview_map,
                                     std::optional<int> palette_override,
                                     std::map<int, int> gfx_slot_overrides);

  // Sub-region pattern annotations on the current page.
  absl::StatusOr<uint64_t> AddPattern(ScratchPatternAnnotation pattern);
  absl::Status UpdatePattern(const ScratchPatternAnnotation& pattern);
  absl::Status RemovePattern(uint64_t pattern_id);
  const ScratchPatternAnnotation* FindPattern(uint64_t pattern_id) const;
  const ScratchPatternAnnotation* FindPatternByName(
      absl::string_view name) const;
  std::vector<const ScratchPatternAnnotation*> PatternsAtCell(int x,
                                                              int y) const;

  // Workspace-wide labeled Tile16 reference dictionary.
  absl::Status SetTileLabel(ScratchTileLabel label);
  bool RemoveTileLabel(int tile_id);
  const ScratchTileLabel* FindTileLabel(int tile_id) const;

  // Parses ScratchPad.dat (v1/v2/v3) AND Pattern Book JSON (v1/v2).
  // Invalid input never mutates state.
  absl::Status Parse(absl::string_view contents);
  std::string Serialize() const;
  absl::Status Load(const std::filesystem::path& path);
  // Reject another session's changes instead of silently overwriting its pages.
  absl::Status Save(const std::filesystem::path& path);
  // Marks a freshly populated workspace as ready to create a new file on Save().
  void MarkLoadedAsNew() {
    file_loaded_ = true;
    saved_contents_.reset();
  }

  // Exports a clean, agent- and human-readable JSON Pattern Book
  // ("yaze.overworld_pattern_book.v2") containing categorized sets with preview
  // map/palette/gfx overrides, named patterns, and labeled Tile16 definitions.
  std::string ExportPatternBookJson() const;
  absl::Status ExportPatternBook(const std::filesystem::path& path) const;
  // Merges Tile16 labels, sets/layouts, and pattern annotations from a Pattern
  // Book JSON document (v1 or v2) into this workspace without discarding
  // existing pages.
  absl::Status ImportPatternBookJson(absl::string_view contents);
  absl::Status ImportPatternBook(const std::filesystem::path& path);
  // Allocation needs every source cell, including pages shadowed during
  // name-based import. This never modifies the workspace.
  // Optional project scratch paths also accept native workspace files.
  static absl::StatusOr<std::vector<int>> ReadPatternBookReferences(
      const std::filesystem::path& path, bool allow_native_workspace = false);
  std::vector<int> AllocationReferences() const;

 private:
  ScratchWorkspaceState state_;
  std::optional<std::string> saved_contents_;
  bool file_loaded_ = false;
  bool loaded_as_pattern_book_ = false;
};

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_SCRATCH_WORKSPACE_H_
