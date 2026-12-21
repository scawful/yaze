#ifndef YAZE_APP_EDITOR_OVERWORLD_SHAPE_PRESETS_H_
#define YAZE_APP_EDITOR_OVERWORLD_SHAPE_PRESETS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "app/editor/overworld/painting/tile_brush.h"

namespace yaze::editor {

enum class ShapePresetScope { kProject = 0, kGlobal = 1 };

/// Optional compatibility hint for a shape preset (advisory only; never blocks
/// painting across worlds or graphics sets).
struct ShapePresetCompatibility {
  std::optional<int> world;     // 0 = Light, 1 = Dark, 2 = Special
  std::optional<int> area_gfx;  // Area graphics ID (0..0xFF)
  std::string note;             // Free-form human compatibility note

  bool operator==(const ShapePresetCompatibility& other) const = default;

  bool empty() const {
    return !world.has_value() && !area_gfx.has_value() && note.empty();
  }

  /// True when every specified world/area_gfx constraint matches the target map.
  bool Matches(int target_world, int target_area_gfx) const;

  /// Human-readable one-line summary for tooltips and badges.
  std::string Summary() const;
};

/// Named WxH Tile16 shape preset with optional transparent (-1) cells.
struct ShapePreset {
  static constexpr int kMaxDimension = 32;

  std::string id;
  std::string name;
  int width = 0;
  int height = 0;
  std::vector<int> tiles;  // Row-major; TileBrush::kTransparentTile (-1) skips.
  std::vector<std::string> tags;
  ShapePresetCompatibility compatibility;

  bool operator==(const ShapePreset& other) const = default;

  bool valid() const;
  int at(int x, int y) const { return tiles[y * width + x]; }
  absl::Status SetCell(int x, int y, int tile_id);
  absl::Status ToggleTransparent(int x, int y, int opaque_fallback_tile);
  int TransparentCount() const;
  std::vector<int> UniqueOpaqueTiles() const;
  TileBrush AsBrush() const;
};

/// Snapshot of editable preset lists across scopes for Undo/Redo.
struct ShapePresetLibraryState {
  std::vector<ShapePreset> project_presets;
  std::vector<ShapePreset> global_presets;

  bool operator==(const ShapePresetLibraryState& other) const = default;
};

/// Reference to a preset entry inside one scope.
struct ShapePresetEntryRef {
  ShapePresetScope scope = ShapePresetScope::kProject;
  const ShapePreset* preset = nullptr;
};

/// Manages project-scoped and optional user-global overworld shape presets.
class ShapePresetLibrary {
 public:
  static constexpr size_t kMaxPresetsPerScope = 256;

  /// Parse JSON v1 preset list without mutating library state.
  static absl::StatusOr<std::vector<ShapePreset>> ParseList(
      absl::string_view contents);

  /// Serialize a preset list to canonical JSON v1.
  static std::string SerializeList(const std::vector<ShapePreset>& presets);

  /// Build a validated preset from a TileBrush, optionally masking one tile ID
  /// (for example a surrounding grass or deep-water tile) to transparent (-1).
  static absl::StatusOr<ShapePreset> MakeFromBrush(
      const TileBrush& brush, absl::string_view name,
      std::vector<std::string> tags, ShapePresetCompatibility compatibility,
      std::optional<int> mask_tile_id = std::nullopt,
      absl::string_view id = "");

  /// Parse comma-separated tag text into normalized, deduplicated tags.
  static std::vector<std::string> ParseTagsCsv(absl::string_view csv);
  static std::string JoinTagsCsv(const std::vector<std::string>& tags);

  ShapePresetLibraryState state() const;
  void Restore(const ShapePresetLibraryState& state);

  const std::vector<ShapePreset>& presets(ShapePresetScope scope) const;
  const ShapePreset* Find(ShapePresetScope scope, absl::string_view id) const;

  absl::Status LoadScope(ShapePresetScope scope,
                         const std::filesystem::path& path);
  absl::Status SaveScope(ShapePresetScope scope);
  absl::Status FlushDirty();
  void ClearScope(ShapePresetScope scope);

  bool has_path(ShapePresetScope scope) const;
  // A new, empty library can have a configured path without a file.
  bool loaded_from_file(ShapePresetScope scope) const {
    const auto& store = Store(scope);
    return store.file_loaded && store.saved_contents.has_value();
  }
  const std::filesystem::path& path(ShapePresetScope scope) const;
  bool dirty(ShapePresetScope scope) const;
  bool any_dirty() const;
  const absl::Status& load_status(ShapePresetScope scope) const;
  const absl::Status& save_status(ShapePresetScope scope) const;

  /// Insert or replace by id; assigns a unique slug id when `preset.id` is
  /// empty. Returns the stored preset id.
  absl::StatusOr<std::string> Upsert(ShapePresetScope scope,
                                     ShapePreset preset);
  absl::Status Remove(ShapePresetScope scope, absl::string_view id);
  absl::StatusOr<std::string> Duplicate(ShapePresetScope scope,
                                        absl::string_view id);
  absl::StatusOr<std::string> TransferScope(ShapePresetScope from_scope,
                                            absl::string_view id,
                                            ShapePresetScope to_scope,
                                            bool remove_source);

  std::vector<ShapePresetEntryRef> Filtered(
      std::optional<ShapePresetScope> scope_filter,
      absl::string_view tag_filter, absl::string_view query) const;
  std::vector<std::string> CollectTags(
      std::optional<ShapePresetScope> scope_filter) const;

 private:
  struct ScopeStore {
    std::vector<ShapePreset> presets;
    std::filesystem::path path;
    std::optional<std::string> saved_contents;
    bool file_loaded = false;
    bool dirty = false;
    absl::Status load_status;
    absl::Status save_status;
  };

  ScopeStore& Store(ShapePresetScope scope);
  const ScopeStore& Store(ShapePresetScope scope) const;
  std::string MakeUniqueId(ShapePresetScope scope,
                           absl::string_view seed_name) const;

  std::array<ScopeStore, 2> stores_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_SHAPE_PRESETS_H_
