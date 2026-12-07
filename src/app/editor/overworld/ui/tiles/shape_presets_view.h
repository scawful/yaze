#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_TILES_SHAPE_PRESETS_VIEW_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_TILES_SHAPE_PRESETS_VIEW_H_

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "app/editor/overworld/painting/tile_brush.h"
#include "app/editor/overworld/painting/tile_painting_manager.h"
#include "app/editor/overworld/shape_presets.h"

namespace yaze::editor {

class OverworldEditor;

/// Primary structural category for Overworld pattern / stamp brushes.
enum class PatternBrushCategory {
  kAll = 0,
  kCliff,
  kStair,
  kBridge,
  kCorner,
  kCustom,
};

inline constexpr std::array<PatternBrushCategory, 5> kPatternBrushCategories = {
    PatternBrushCategory::kCliff,  PatternBrushCategory::kStair,
    PatternBrushCategory::kBridge, PatternBrushCategory::kCorner,
    PatternBrushCategory::kCustom,
};

const char* PatternBrushCategoryLabel(PatternBrushCategory category);
const char* PatternBrushCategoryTag(PatternBrushCategory category);
PatternBrushCategory PatternBrushCategoryFromTag(absl::string_view tag);
PatternBrushCategory InferPatternBrushCategory(const ShapePreset& preset);

/// Return `extra_tags` with the canonical tag for `category` placed first and
/// any conflicting primary category tags stripped.
std::vector<std::string> MergeCategoryWithTags(
    PatternBrushCategory category, std::vector<std::string> extra_tags);

/// Curated Crenel (Red Rock / Mt. Crenel 5-tier) and Kalyxo pattern brushes.
const std::vector<ShapePreset>& BuiltinCrenelAndKalyxoPatterns();
const ShapePreset* FindBuiltinPatternPreset(absl::string_view id);

struct PatternBrushBrowserItem {
  ShapePresetScope scope = ShapePresetScope::kProject;
  bool is_builtin = false;
  PatternBrushCategory category = PatternBrushCategory::kCustom;
  const ShapePreset* preset = nullptr;
};

/// Filter user-saved presets alongside curated built-in brushes by source
/// scope, structural category, tag, and substring query.
std::vector<PatternBrushBrowserItem> FilterPatternBrushItems(
    const ShapePresetLibrary& library,
    std::optional<ShapePresetScope> scope_filter, bool include_library,
    bool include_builtin, PatternBrushCategory category_filter,
    absl::string_view tag_filter, absl::string_view query);

/// Options for saving an active selection or brush as a named, categorized
/// pattern brush persisted to `overworld_shape_presets` JSON.
struct SaveSelectionBrushOptions {
  std::string name;
  PatternBrushCategory category = PatternBrushCategory::kCustom;
  std::vector<std::string> extra_tags;
  std::optional<int> world;
  std::optional<int> area_gfx;
  std::string note;
  ShapePresetScope scope = ShapePresetScope::kProject;
  std::optional<int> mask_tile_id;
};

/// Create, insert, and persist (when `library.has_path(options.scope)`) a named
/// pattern brush from a validated `TileBrush`.
absl::StatusOr<ShapePreset> SaveSelectionAsBrush(
    ShapePresetLibrary& library, const TileBrush& selection,
    const SaveSelectionBrushOptions& options);

/// Capture the active canvas selection from `tile_painting` (`selected_tiles_` /
/// `selection_brush()` / active world) and persist it as a named pattern brush.
absl::StatusOr<ShapePreset> SaveManagerSelectionAsBrush(
    ShapePresetLibrary& library, const TilePaintingManager& tile_painting,
    const SaveSelectionBrushOptions& options);

/// Release transient per-editor brush browser UI state on editor teardown.
void ClearBrushBrowserUiState(const OverworldEditor* editor);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_TILES_SHAPE_PRESETS_VIEW_H_
