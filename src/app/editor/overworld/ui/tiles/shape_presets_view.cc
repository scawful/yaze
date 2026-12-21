#include "app/editor/overworld/ui/tiles/shape_presets_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/maps/overworld_map_metadata.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/painting/tile_brush.h"
#include "app/editor/overworld/shape_presets.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/registry/undo_action.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/macro.h"
#include "util/platform_paths.h"

namespace yaze::editor {
namespace {

constexpr const char* kSavePresetPopupId = "Save Shape Preset##OverworldModal";
constexpr const char* kQuickPresetTags[] = {
    "crenel", "kalyxo", "5-tier", "tree", "palm", "rock", "water", "fence"};
constexpr const char* kCategoryNames[] = {"Cliff", "Stair", "Bridge", "Corner",
                                          "Custom"};

struct BrushBrowserUiState {
  std::array<char, 129> quick_name_buf{};
  int quick_category_idx = 0;
  int source_filter = 0;  // 0 = All, 1 = Project, 2 = Global, 3 = Built-in
  PatternBrushCategory category_filter = PatternBrushCategory::kAll;
  std::string active_builtin_id;
  bool show_tag_filters = false;
  bool modal_sync_pending = false;
  int modal_category_idx = 4;
  std::string quick_status_note;
  bool quick_status_is_error = false;
};

std::unordered_map<const OverworldEditor*, BrushBrowserUiState>&
BrushUiStateMap() {
  static std::unordered_map<const OverworldEditor*, BrushBrowserUiState> states;
  return states;
}

BrushBrowserUiState& BrushUiStateFor(const OverworldEditor* editor) {
  return BrushUiStateMap()[editor];
}

int CategoryToComboIdx(PatternBrushCategory category) {
  switch (category) {
    case PatternBrushCategory::kCliff:
      return 0;
    case PatternBrushCategory::kStair:
      return 1;
    case PatternBrushCategory::kBridge:
      return 2;
    case PatternBrushCategory::kCorner:
      return 3;
    case PatternBrushCategory::kAll:
    case PatternBrushCategory::kCustom:
      return 4;
  }
  return 4;
}

PatternBrushCategory ComboIdxToCategory(int idx) {
  switch (idx) {
    case 0:
      return PatternBrushCategory::kCliff;
    case 1:
      return PatternBrushCategory::kStair;
    case 2:
      return PatternBrushCategory::kBridge;
    case 3:
      return PatternBrushCategory::kCorner;
    default:
      return PatternBrushCategory::kCustom;
  }
}

void CopyCString(absl::string_view src, char* dst, size_t dst_size) {
  if (!dst || dst_size == 0)
    return;
  const size_t n = std::min(dst_size - 1, src.size());
  if (n > 0) {
    std::memcpy(dst, src.data(), n);
  }
  dst[n] = '\0';
}

bool ContainsAsciiCaseInsensitive(absl::string_view haystack,
                                  absl::string_view needle) {
  if (needle.empty())
    return true;
  const std::string h = absl::AsciiStrToLower(haystack);
  const std::string n = absl::AsciiStrToLower(needle);
  return h.find(n) != std::string::npos;
}

bool PresetMatchesFilter(const ShapePreset& preset,
                         PatternBrushCategory category_filter,
                         absl::string_view tag_filter,
                         absl::string_view query) {
  if (category_filter != PatternBrushCategory::kAll &&
      InferPatternBrushCategory(preset) != category_filter) {
    return false;
  }
  const std::string trimmed_tag(absl::StripAsciiWhitespace(tag_filter));
  if (!trimmed_tag.empty()) {
    const bool has_tag = std::any_of(
        preset.tags.begin(), preset.tags.end(), [&](const std::string& t) {
          return absl::EqualsIgnoreCase(t, trimmed_tag);
        });
    if (!has_tag)
      return false;
  }
  const std::string trimmed_query(absl::StripAsciiWhitespace(query));
  if (!trimmed_query.empty()) {
    bool matches =
        ContainsAsciiCaseInsensitive(preset.name, trimmed_query) ||
        ContainsAsciiCaseInsensitive(preset.compatibility.note, trimmed_query);
    if (!matches) {
      matches = std::any_of(
          preset.tags.begin(), preset.tags.end(), [&](const std::string& tag) {
            return ContainsAsciiCaseInsensitive(tag, trimmed_query);
          });
    }
    if (!matches)
      return false;
  }
  return true;
}

ShapePreset MakeCuratedPreset(std::string id, std::string name, int width,
                              int height, std::vector<int> tiles,
                              PatternBrushCategory category,
                              std::vector<std::string> extra_tags,
                              std::optional<int> world, std::string note) {
  ShapePreset preset;
  preset.id = std::move(id);
  preset.name = std::move(name);
  preset.width = width;
  preset.height = height;
  preset.tiles = std::move(tiles);
  preset.tags = MergeCategoryWithTags(category, std::move(extra_tags));
  preset.compatibility.world = world;
  preset.compatibility.note = std::move(note);
  return preset;
}

absl::StatusOr<std::filesystem::path> GetGlobalShapePresetsPath() {
  ASSIGN_OR_RETURN(auto config_dir, util::PlatformPaths::GetConfigDirectory());
  return config_dir / "overworld_shape_presets.json";
}

uint64_t ComputePresetBitmapRevision(const ShapePreset& preset,
                                     gfx::Tilemap& atlas, bool loaded) {
  uint64_t hash = 1469598103934665603ULL;
  const auto add = [&hash](uint64_t value) {
    hash = (hash ^ value) * 1099511628211ULL;
  };
  add(loaded ? 1ULL : 0ULL);
  add(static_cast<uint64_t>(preset.width));
  add(static_cast<uint64_t>(preset.height));
  add(static_cast<uint64_t>(atlas.atlas.width()));
  add(static_cast<uint64_t>(atlas.atlas.height()));
  for (const auto& color : atlas.atlas.palette()) {
    add(color.snes());
  }
  std::set<int> opaque_ids;
  for (int id : preset.tiles) {
    add(static_cast<uint64_t>(static_cast<int64_t>(id) + 1));
    if (!TileBrush::IsTransparent(id)) {
      opaque_ids.insert(id);
    }
  }
  if (loaded) {
    for (int id : opaque_ids) {
      add(static_cast<uint64_t>(id));
      for (uint8_t pixel : gfx::GetTilemapData(atlas, id)) {
        add(pixel);
      }
    }
  }
  return hash;
}

void DrawTransparentCellOverlay(ImDrawList* draw_list, ImVec2 min_pt,
                                ImVec2 max_pt) {
  if (!draw_list)
    return;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 fill_col = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.surface.WithAlpha(175.0f / 255.0f)));
  const ImU32 cross_col = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.text_secondary.WithAlpha(120.0f / 255.0f)));
  draw_list->AddRectFilled(min_pt, max_pt, fill_col);
  draw_list->AddLine(min_pt, max_pt, cross_col, 1.0f);
  draw_list->AddLine(ImVec2(max_pt.x, min_pt.y), ImVec2(min_pt.x, max_pt.y),
                     cross_col, 1.0f);
}

void DrawPresetThumbnailWithTransparency(ImDrawList* draw_list,
                                         const ShapePreset& preset,
                                         const gfx::Bitmap* bitmap,
                                         ImVec2 top_left, ImVec2 draw_size) {
  if (!draw_list || preset.width <= 0 || preset.height <= 0)
    return;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec2 bottom_right(top_left.x + draw_size.x, top_left.y + draw_size.y);
  draw_list->AddRectFilled(top_left, bottom_right,
                           ImGui::GetColorU32(static_cast<ImVec4>(
                               theme.background.WithAlpha(220.0f / 255.0f))),
                           2.0f);
  if (bitmap && bitmap->is_active() && bitmap->texture()) {
    gui::ScopedNearestSampling nearest_sampling(draw_list);
    draw_list->AddImage((ImTextureID)(intptr_t)bitmap->texture(), top_left,
                        bottom_right);
  }
  const float cell_w = draw_size.x / static_cast<float>(preset.width);
  const float cell_h = draw_size.y / static_cast<float>(preset.height);
  for (int y = 0; y < preset.height; ++y) {
    for (int x = 0; x < preset.width; ++x) {
      if (!TileBrush::IsTransparent(preset.at(x, y)))
        continue;
      const ImVec2 c0(top_left.x + x * cell_w, top_left.y + y * cell_h);
      const ImVec2 c1(c0.x + cell_w, c0.y + cell_h);
      DrawTransparentCellOverlay(draw_list, c0, c1);
    }
  }
  draw_list->AddRect(top_left, bottom_right,
                     ImGui::GetColorU32(static_cast<ImVec4>(
                         theme.border.WithAlpha(65.0f / 255.0f))),
                     2.0f);
}

class ShapePresetUndoAction final : public UndoAction {
 public:
  using Apply = std::function<absl::Status(const ShapePresetLibraryState&)>;

  ShapePresetUndoAction(ShapePresetLibraryState before,
                        ShapePresetLibraryState after, Apply apply,
                        std::string description)
      : before_(std::move(before)),
        after_(std::move(after)),
        apply_(std::move(apply)),
        description_(std::move(description)) {}

  absl::Status Undo() override { return apply_(before_); }
  absl::Status Redo() override { return apply_(after_); }
  std::string Description() const override { return description_; }
  size_t MemoryUsage() const override {
    return sizeof(*this) +
           (before_.project_presets.size() + before_.global_presets.size() +
            after_.project_presets.size() + after_.global_presets.size()) *
               sizeof(ShapePreset);
  }

 private:
  ShapePresetLibraryState before_;
  ShapePresetLibraryState after_;
  Apply apply_;
  std::string description_;
};

std::string ScopeBadge(ShapePresetScope scope) {
  return scope == ShapePresetScope::kProject ? "Project" : "Global";
}

bool BrushMatchesPreset(const TileBrush* brush, const ShapePreset& preset) {
  return brush != nullptr && brush->valid() && brush->width == preset.width &&
         brush->height == preset.height && brush->tile_ids == preset.tiles;
}

}  // namespace

const char* PatternBrushCategoryLabel(PatternBrushCategory category) {
  switch (category) {
    case PatternBrushCategory::kAll:
      return "All";
    case PatternBrushCategory::kCliff:
      return "Cliff";
    case PatternBrushCategory::kStair:
      return "Stair";
    case PatternBrushCategory::kBridge:
      return "Bridge";
    case PatternBrushCategory::kCorner:
      return "Corner";
    case PatternBrushCategory::kCustom:
      return "Custom";
  }
  return "Custom";
}

const char* PatternBrushCategoryTag(PatternBrushCategory category) {
  switch (category) {
    case PatternBrushCategory::kAll:
      return "";
    case PatternBrushCategory::kCliff:
      return "cliff";
    case PatternBrushCategory::kStair:
      return "stair";
    case PatternBrushCategory::kBridge:
      return "bridge";
    case PatternBrushCategory::kCorner:
      return "corner";
    case PatternBrushCategory::kCustom:
      return "custom";
  }
  return "custom";
}

PatternBrushCategory PatternBrushCategoryFromTag(absl::string_view tag) {
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(tag));
  if (lower == "corner" || lower == "drop" || lower == "l-corner" ||
      lower == "r-corner") {
    return PatternBrushCategory::kCorner;
  }
  if (lower == "stair" || lower == "stairs" || lower == "ladder" ||
      lower == "steps") {
    return PatternBrushCategory::kStair;
  }
  if (lower == "bridge") {
    return PatternBrushCategory::kBridge;
  }
  if (lower == "cliff" || lower == "wall" || lower == "ledge" ||
      lower == "rim") {
    return PatternBrushCategory::kCliff;
  }
  return PatternBrushCategory::kCustom;
}

PatternBrushCategory InferPatternBrushCategory(const ShapePreset& preset) {
  auto scan = [&](bool strict_exact) -> std::optional<PatternBrushCategory> {
    for (const auto& tag : preset.tags) {
      const std::string lower =
          absl::AsciiStrToLower(absl::StripAsciiWhitespace(tag));
      if (strict_exact) {
        if (lower == "corner")
          return PatternBrushCategory::kCorner;
        if (lower == "stair")
          return PatternBrushCategory::kStair;
        if (lower == "bridge")
          return PatternBrushCategory::kBridge;
        if (lower == "cliff")
          return PatternBrushCategory::kCliff;
        if (lower == "custom")
          return PatternBrushCategory::kCustom;
      } else {
        const auto cat = PatternBrushCategoryFromTag(lower);
        if (cat != PatternBrushCategory::kCustom)
          return cat;
      }
    }
    return std::nullopt;
  };
  if (const auto exact = scan(true)) {
    return *exact;
  }
  if (const auto alias = scan(false)) {
    return *alias;
  }
  const std::string name_lower = absl::AsciiStrToLower(preset.name);
  if (absl::StrContains(name_lower, "corner") ||
      absl::StrContains(name_lower, "drop")) {
    return PatternBrushCategory::kCorner;
  }
  if (absl::StrContains(name_lower, "stair") ||
      absl::StrContains(name_lower, "ladder")) {
    return PatternBrushCategory::kStair;
  }
  if (absl::StrContains(name_lower, "bridge")) {
    return PatternBrushCategory::kBridge;
  }
  if (absl::StrContains(name_lower, "cliff") ||
      absl::StrContains(name_lower, "bank") ||
      absl::StrContains(name_lower, "rim")) {
    return PatternBrushCategory::kCliff;
  }
  return PatternBrushCategory::kCustom;
}

std::vector<std::string> MergeCategoryWithTags(
    PatternBrushCategory category, std::vector<std::string> extra_tags) {
  std::vector<std::string> merged;
  const std::string primary_tag = PatternBrushCategoryTag(category);
  if (!primary_tag.empty()) {
    merged.push_back(primary_tag);
  }
  for (auto& tag : extra_tags) {
    const std::string trimmed(absl::StripAsciiWhitespace(tag));
    if (trimmed.empty())
      continue;
    const std::string lower = absl::AsciiStrToLower(trimmed);
    if (lower == "cliff" || lower == "stair" || lower == "bridge" ||
        lower == "corner" || lower == "custom") {
      continue;
    }
    merged.push_back(trimmed);
  }
  return merged;
}

const std::vector<ShapePreset>& BuiltinCrenelAndKalyxoPatterns() {
  static const std::vector<ShapePreset>* kPatterns = []() {
    auto* list = new std::vector<ShapePreset>{
        // Crenel 5-Tier Cliff Columns (Slot 0 0xF2 + Slot 1 0xFC/0xE8)
        MakeCuratedPreset(
            "builtin-crenel-cliff-5tier-a", "Crenel 5-Tier Cliff A", 1, 5,
            {0x46E, 0x3C6, 0x3C2, 0x54B, 0x766}, PatternBrushCategory::kCliff,
            {"crenel", "5-tier"}, std::nullopt,
            "Crenel 5-tier column A: 46E->3C6->3C2->54B->766"),
        MakeCuratedPreset(
            "builtin-crenel-cliff-5tier-b", "Crenel 5-Tier Cliff B", 1, 5,
            {0x773, 0x3C6, 0x3C2, 0x78E, 0x784}, PatternBrushCategory::kCliff,
            {"crenel", "5-tier"}, std::nullopt,
            "Crenel 5-tier column B: 773->3C6->3C2->78E->784"),
        MakeCuratedPreset(
            "builtin-crenel-cliff-5tier-c", "Crenel 5-Tier Cliff C", 1, 5,
            {0x77D, 0xC68, 0x793, 0x77F, 0x785}, PatternBrushCategory::kCliff,
            {"crenel", "5-tier"}, std::nullopt,
            "Crenel 5-tier column C: 77D->C68->793->77F->785"),
        MakeCuratedPreset(
            "builtin-crenel-cliff-5tier-d", "Crenel 5-Tier Cliff D", 1, 5,
            {0xEBB, 0xEB9, 0xBDF, 0x8F9, 0x949}, PatternBrushCategory::kCliff,
            {"crenel", "5-tier"}, std::nullopt,
            "Crenel 5-tier column D: EBB->EB9->BDF->8F9->949"),
        MakeCuratedPreset(
            "builtin-crenel-cliff-span-4x5", "Crenel 5-Tier Cliff Span", 4, 5,
            {0x46E, 0x773, 0x77D, 0xEBB, 0x3C6, 0x3C6, 0xC68,
             0xEB9, 0x3C2, 0x3C2, 0x793, 0xBDF, 0x54B, 0x78E,
             0x77F, 0x8F9, 0x766, 0x784, 0x785, 0x949},
            PatternBrushCategory::kCliff, {"crenel", "5-tier"}, std::nullopt,
            "Crenel 4-column x 5-tier cliff wall segment"),
        MakeCuratedPreset("builtin-crenel-drop-left", "Crenel L-Drop Corner", 1,
                          5, {0xC16, 0x935, 0xB26, 0xB26, 0x90C},
                          PatternBrushCategory::kCorner,
                          {"crenel", "5-tier", "drop"}, std::nullopt,
                          "Crenel 5-row left-drop corner (rock on right)"),
        MakeCuratedPreset("builtin-crenel-drop-right", "Crenel R-Drop Corner",
                          1, 5, {0xC72, 0x9D7, 0xD05, 0xD05, 0x6FC},
                          PatternBrushCategory::kCorner,
                          {"crenel", "5-tier", "drop"}, std::nullopt,
                          "Crenel 5-row right-drop corner (rock on left)"),
        MakeCuratedPreset("builtin-crenel-bank-east", "Crenel East Vert Bank",
                          1, 2, {0x631, 0x2ED}, PatternBrushCategory::kCliff,
                          {"crenel", "bank"}, std::nullopt,
                          "Crenel east-facing vertical bank (rock left)"),
        MakeCuratedPreset("builtin-crenel-bank-west", "Crenel West Vert Bank",
                          2, 2, {0xEBA, 0xA8A, 0xEBC, 0x6A9},
                          PatternBrushCategory::kCliff, {"crenel", "bank"},
                          std::nullopt,
                          "Crenel west-facing vertical bank (ground left)"),
        MakeCuratedPreset(
            "builtin-crenel-stairs-2x5", "Crenel Stairs (2x5)", 2, 5,
            {0x70F, 0x802, 0x9D5, 0x933, 0xAA1, 0x70A, 0xBBE, 0x70A, 0x9C8,
             0xA8B},
            PatternBrushCategory::kStair, {"crenel", "2x5"}, std::nullopt,
            "Canonical 2x5 Crenel cliff stairs (70F/802..9C8/A8B)"),
        MakeCuratedPreset("builtin-crenel-ladder-1x5", "Crenel Ladder (1x5)", 1,
                          5, {0xEC7, 0xEC8, 0xEC8, 0xEC8, 0xECB},
                          PatternBrushCategory::kStair, {"crenel", "ladder"},
                          std::nullopt,
                          "Crenel 1x5 cliff ladder (EC7->EC8x3->ECB)"),
        MakeCuratedPreset("builtin-crenel-cave-2x2", "Crenel Cave Mouth", 2, 2,
                          {0x4F6, 0x4FF, 0x527, 0x549},
                          PatternBrushCategory::kCliff, {"crenel", "cave"},
                          std::nullopt,
                          "Crenel 2x2 cave opening for cliff tiers 3-4"),
        // Kalyxo (Slot 1 0x3B) & Shared Bridges
        MakeCuratedPreset(
            "builtin-kalyxo-cliff-col", "Kalyxo Brown Cliff", 1, 4,
            {0x7B7, 0x158, 0x0C9, 0x0E3}, PatternBrushCategory::kCliff,
            {"kalyxo"}, 0,
            "Kalyxo 0x3B alternating strata + 0x0E3 south footing"),
        MakeCuratedPreset("builtin-kalyxo-drop-west", "Kalyxo W-Drop Corner", 1,
                          2, {0x0D3, 0x0CE}, PatternBrushCategory::kCorner,
                          {"kalyxo", "drop"}, 0,
                          "Kalyxo west plateau drop (0x0D3 above 0x0CE)"),
        MakeCuratedPreset("builtin-kalyxo-drop-east", "Kalyxo E-Drop Corner", 2,
                          2, {0x15B, 0x0D5, 0x15B, 0x0CC},
                          PatternBrushCategory::kCorner, {"kalyxo", "drop"}, 0,
                          "Kalyxo east plateau drop with 0x15B buffer lip"),
        MakeCuratedPreset("builtin-kalyxo-chasm-crest", "Kalyxo Chasm Crest", 3,
                          1, {0x7B8, 0x31A, 0x7B9},
                          PatternBrushCategory::kCorner, {"kalyxo", "cliff"}, 0,
                          "Kalyxo 7B8->31A->7B9 chasm/sky crest pair"),
        MakeCuratedPreset("builtin-wood-bridge-1x3", "Wood Bridge Column", 1, 3,
                          {0xA4B, 0xA4A, 0xA43}, PatternBrushCategory::kBridge,
                          {"kalyxo", "crenel"}, std::nullopt,
                          "Horizontal wooden bridge slice (drag X to span)"),
        MakeCuratedPreset(
            "builtin-wood-bridge-1x4", "Wood Bridge Wide", 1, 4,
            {0xA4B, 0xA4A, 0xA4A, 0xA43}, PatternBrushCategory::kBridge,
            {"kalyxo", "crenel"}, std::nullopt,
            "Wide 2-tile deck wooden bridge slice (drag X to span)"),
    };
    return list;
  }();
  return *kPatterns;
}

const ShapePreset* FindBuiltinPatternPreset(absl::string_view id) {
  for (const auto& preset : BuiltinCrenelAndKalyxoPatterns()) {
    if (preset.id == id) {
      return &preset;
    }
  }
  return nullptr;
}

std::vector<PatternBrushBrowserItem> FilterPatternBrushItems(
    const ShapePresetLibrary& library,
    std::optional<ShapePresetScope> scope_filter, bool include_library,
    bool include_builtin, PatternBrushCategory category_filter,
    absl::string_view tag_filter, absl::string_view query) {
  std::vector<PatternBrushBrowserItem> items;
  if (include_library) {
    const auto saved = library.Filtered(scope_filter, tag_filter, query);
    items.reserve(saved.size());
    for (const auto& entry : saved) {
      if (!entry.preset)
        continue;
      const auto category = InferPatternBrushCategory(*entry.preset);
      if (category_filter != PatternBrushCategory::kAll &&
          category != category_filter) {
        continue;
      }
      items.push_back(PatternBrushBrowserItem{
          .scope = entry.scope,
          .is_builtin = false,
          .category = category,
          .preset = entry.preset,
      });
    }
  }
  if (include_builtin) {
    for (const auto& preset : BuiltinCrenelAndKalyxoPatterns()) {
      if (!PresetMatchesFilter(preset, category_filter, tag_filter, query)) {
        continue;
      }
      items.push_back(PatternBrushBrowserItem{
          .scope = ShapePresetScope::kProject,
          .is_builtin = true,
          .category = InferPatternBrushCategory(preset),
          .preset = &preset,
      });
    }
  }
  return items;
}

absl::StatusOr<ShapePreset> SaveSelectionAsBrush(
    ShapePresetLibrary& library, const TileBrush& selection,
    const SaveSelectionBrushOptions& options) {
  if (!selection.valid() || selection.width > ShapePreset::kMaxDimension ||
      selection.height > ShapePreset::kMaxDimension) {
    return absl::InvalidArgumentError(
        "Capture a valid selection up to 32 by 32 tiles");
  }
  std::string resolved_name(absl::StripAsciiWhitespace(options.name));
  if (resolved_name.empty()) {
    resolved_name =
        absl::StrFormat("%s %dx%d", PatternBrushCategoryLabel(options.category),
                        selection.width, selection.height);
  }
  ShapePresetCompatibility compat;
  compat.world = options.world;
  compat.area_gfx = options.area_gfx;
  compat.note = options.note;

  std::vector<std::string> tags =
      MergeCategoryWithTags(options.category, options.extra_tags);
  ASSIGN_OR_RETURN(ShapePreset preset,
                   ShapePresetLibrary::MakeFromBrush(
                       selection, resolved_name, std::move(tags),
                       std::move(compat), options.mask_tile_id));
  ASSIGN_OR_RETURN(const std::string assigned_id,
                   library.Upsert(options.scope, preset));
  if (library.has_path(options.scope)) {
    RETURN_IF_ERROR(library.SaveScope(options.scope));
  }
  const ShapePreset* stored = library.Find(options.scope, assigned_id);
  return stored ? *stored : preset;
}

absl::StatusOr<ShapePreset> SaveManagerSelectionAsBrush(
    ShapePresetLibrary& library, const TilePaintingManager& tile_painting,
    const SaveSelectionBrushOptions& options) {
  ASSIGN_OR_RETURN(const TileBrush selection,
                   tile_painting.CreateBrushFromSelection());
  SaveSelectionBrushOptions resolved = options;
  if (!resolved.world.has_value()) {
    resolved.world = tile_painting.ActiveSelectionWorld();
  }
  return SaveSelectionAsBrush(library, selection, resolved);
}

void OverworldEditor::RetireShapePresetThumbnails() {
  for (auto& [key, entry] : shape_preset_thumbnails_) {
    if (entry.bitmap) {
      gfx::Arena::Get().RetireBitmap(*entry.bitmap);
    }
  }
  shape_preset_thumbnails_.clear();
  if (shape_preset_draft_bitmap_) {
    gfx::Arena::Get().RetireBitmap(*shape_preset_draft_bitmap_);
    shape_preset_draft_bitmap_.reset();
  }
  shape_preset_draft_revision_ = 0;
}

absl::Status OverworldEditor::RebuildShapePresetBitmap(
    const ShapePreset& preset, gfx::Bitmap& bitmap, uint64_t& revision) {
  if (preset.width <= 0 || preset.height <= 0 ||
      preset.tiles.size() !=
          static_cast<size_t>(preset.width) * preset.height) {
    return absl::InvalidArgumentError("Shape preset dimensions are invalid");
  }
  const uint64_t target_rev = ComputePresetBitmapRevision(
      preset, tile16_blockset_, map_blockset_loaded_);
  if (bitmap.is_active() && revision == target_rev) {
    return absl::OkStatus();
  }

  const int width_px = preset.width * 16;
  const int height_px = preset.height * 16;
  std::vector<uint8_t> pixels(static_cast<size_t>(width_px) * height_px, 0);
  if (map_blockset_loaded_) {
    for (int ty = 0; ty < preset.height; ++ty) {
      for (int tx = 0; tx < preset.width; ++tx) {
        const int tile_id = preset.at(tx, ty);
        if (TileBrush::IsTransparent(tile_id))
          continue;
        const auto tile = gfx::GetTilemapData(tile16_blockset_, tile_id);
        if (tile.size() != 16 * 16)
          continue;
        for (int py = 0; py < 16; ++py) {
          for (int px = 0; px < 16; ++px) {
            pixels[(ty * 16 + py) * width_px + tx * 16 + px] =
                tile[py * 16 + px];
          }
        }
      }
    }
  }

  const bool size_changed = !bitmap.is_active() || bitmap.width() != width_px ||
                            bitmap.height() != height_px || bitmap.depth() != 8;
  if (size_changed && bitmap.is_active()) {
    gfx::Arena::Get().RetireBitmap(bitmap);
  }
  bitmap.Create(width_px, height_px, 8, pixels);
  bitmap.SetPalette(tile16_blockset_.atlas.palette());
  if (all_gfx_loaded_) {
    gfx::Arena::Get().QueueTextureCommand(
        bitmap.texture() ? gfx::Arena::TextureCommandType::UPDATE
                         : gfx::Arena::TextureCommandType::CREATE,
        &bitmap);
  }
  revision = target_rev;
  return absl::OkStatus();
}

gfx::Bitmap* OverworldEditor::EnsureShapePresetThumbnail(
    const ShapePreset& preset, const std::string& cache_key) {
  auto& entry = shape_preset_thumbnails_[cache_key];
  if (!entry.bitmap) {
    entry.bitmap = std::make_unique<gfx::Bitmap>();
  }
  if (!RebuildShapePresetBitmap(preset, *entry.bitmap, entry.revision).ok()) {
    return nullptr;
  }
  return entry.bitmap.get();
}

absl::Status OverworldEditor::LoadShapePresets() {
  std::filesystem::path project_path;
  if (auto* project = TerrainProject()) {
    const std::string resolved = project->OverworldShapePresetsPath();
    if (!resolved.empty()) {
      project_path = std::filesystem::path(resolved);
    }
  }
  shape_presets_project_path_ = project_path;

  absl::Status combined = absl::OkStatus();
  if (!project_path.empty()) {
    const auto status =
        shape_presets_.LoadScope(ShapePresetScope::kProject, project_path);
    if (!status.ok()) {
      combined = status;
    }
  } else {
    shape_presets_.ClearScope(ShapePresetScope::kProject);
  }

  const auto global_path = GetGlobalShapePresetsPath();
  if (global_path.ok()) {
    const auto status =
        shape_presets_.LoadScope(ShapePresetScope::kGlobal, *global_path);
    if (!status.ok() && combined.ok()) {
      combined = status;
    }
  } else if (combined.ok()) {
    combined = global_path.status();
  }

  RetireShapePresetThumbnails();
  shape_presets_initialized_ = true;
  return combined;
}

absl::Status OverworldEditor::FlushShapePresetsIfDirty() {
  return shape_presets_.FlushDirty();
}

absl::Status OverworldEditor::SaveShapePresetAssets() {
  return FlushShapePresetsIfDirty();
}

absl::Status OverworldEditor::RestoreShapePresetState(
    const ShapePresetLibraryState& state) {
  shape_presets_.Restore(state);
  RetireShapePresetThumbnails();
  (void)FlushShapePresetsIfDirty();
  return absl::OkStatus();
}

absl::Status OverworldEditor::ApplyShapePresetMutation(
    const std::string& description, const std::function<absl::Status()>& fn) {
  const ShapePresetLibraryState before = shape_presets_.state();
  const absl::Status status = fn();
  if (!status.ok()) {
    return status;
  }
  const ShapePresetLibraryState after = shape_presets_.state();
  if (!(before == after)) {
    undo_manager_.Push(std::make_unique<ShapePresetUndoAction>(
        before, after,
        [this](const ShapePresetLibraryState& state) {
          return RestoreShapePresetState(state);
        },
        description));
    RetireShapePresetThumbnails();
    RETURN_IF_ERROR(FlushShapePresetsIfDirty());
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::ActivateShapePreset(ShapePresetScope scope,
                                                  absl::string_view id) {
  const ShapePreset* preset = shape_presets_.Find(scope, id);
  if (!preset) {
    return absl::NotFoundError("Shape preset not found");
  }
  const TileBrush brush = preset->AsBrush();
  if (!brush.valid()) {
    return absl::InvalidArgumentError("Shape preset has no opaque tiles");
  }
  if (overworld_.is_loaded() && !overworld_.tiles16().empty() &&
      std::any_of(brush.tile_ids.begin(), brush.tile_ids.end(), [this](int t) {
        return !TileBrush::IsTransparent(t) &&
               t >= static_cast<int>(overworld_.tiles16().size());
      })) {
    return absl::FailedPreconditionError(
        "Shape preset references Tile16 IDs absent from this ROM");
  }
  scratch_select_active_ = false;
  SetSelectionBrush(brush);
  active_shape_preset_ = std::make_pair(scope, preset->id);
  BrushUiStateFor(this).active_builtin_id.clear();
  if (current_mode == EditingMode::MOUSE) {
    current_mode = EditingMode::DRAW_TILE;
    ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
  }
  return absl::OkStatus();
}

void OverworldEditor::OpenShapePresetsWindow() {
  if (!dependencies_.window_manager)
    return;
  const size_t session_id = dependencies_.window_manager->GetActiveSessionId();
  dependencies_.window_manager->OpenWindow(session_id,
                                           OverworldPanelIds::kShapePresets);
  dependencies_.window_manager->MarkWindowRecentlyUsed(
      OverworldPanelIds::kShapePresets);
}

void OverworldEditor::BeginSavePresetDraft(const TileBrush& brush,
                                           std::string suggested_name,
                                           std::vector<std::string> tags,
                                           ShapePresetCompatibility compat,
                                           bool editing_existing,
                                           ShapePresetScope existing_scope,
                                           std::string existing_id) {
  ShapePresetDraft draft;
  draft.open_requested = true;
  draft.open = true;
  draft.editing_existing = editing_existing;
  draft.original_id = std::move(existing_id);
  draft.original_scope = existing_scope;
  const bool has_project = shape_presets_.has_path(ShapePresetScope::kProject);
  draft.target_scope = editing_existing
                           ? existing_scope
                           : (has_project ? ShapePresetScope::kProject
                                          : ShapePresetScope::kGlobal);
  draft.width = brush.width;
  draft.height = brush.height;
  draft.original_tiles = brush.tile_ids;
  draft.tiles = brush.tile_ids;

  CopyCString(suggested_name, draft.name_buf.data(), draft.name_buf.size());

  const std::string joined_tags = ShapePresetLibrary::JoinTagsCsv(tags);
  CopyCString(joined_tags, draft.tags_buf.data(), draft.tags_buf.size());

  draft.restrict_world = compat.world.has_value();
  draft.compat_world = compat.world.value_or(std::clamp(current_world_, 0, 2));
  draft.restrict_area_gfx = compat.area_gfx.has_value();
  draft.compat_area_gfx = compat.area_gfx.value_or(0);
  CopyCString(compat.note, draft.note_buf.data(), draft.note_buf.size());

  auto& ui = BrushUiStateFor(this);
  ShapePreset temp;
  temp.name = suggested_name;
  temp.tags = std::move(tags);
  ui.modal_category_idx =
      editing_existing ? CategoryToComboIdx(InferPatternBrushCategory(temp))
                       : ui.quick_category_idx;
  ui.modal_sync_pending = true;

  shape_preset_draft_ = std::move(draft);
  shape_preset_draft_revision_ = 0;
}

void OverworldEditor::RequestSavePresetFromSelection() {
  std::optional<TileBrush> captured;
  int active_world = std::clamp(current_world_, 0, 2);
  if (tile_painting_) {
    auto brush_or = tile_painting_->CreateBrushFromSelection();
    if (brush_or.ok()) {
      captured = std::move(*brush_or);
      active_world = std::clamp(tile_painting_->ActiveSelectionWorld(), 0, 2);
    }
  }
  if (!captured && selection_brush() && selection_brush()->valid()) {
    captured = *selection_brush();
  }
  if (!captured || !captured->valid()) {
    shape_preset_action_status_ = absl::FailedPreconditionError(
        "Select an overworld region first (right-drag)");
    return;
  }
  if (captured->width > ShapePreset::kMaxDimension ||
      captured->height > ShapePreset::kMaxDimension) {
    shape_preset_action_status_ = absl::InvalidArgumentError(
        "Presets support selections up to 32 by 32 tiles");
    return;
  }
  if (!shape_presets_initialized_) {
    (void)LoadShapePresets();
  }

  ShapePresetCompatibility compat;
  compat.world = active_world;
  if (const auto* map = overworld_.overworld_map(current_map_)) {
    compat.area_gfx = map->area_graphics();
    const auto meta = BuildOverworldMapMetadata(
        overworld_, rom_, TerrainProject(), current_map_, game_state_);
    compat.note = absl::StrFormat("%s / %s (gfx 0x%02X)", meta.world_label,
                                  meta.map_id_label, map->area_graphics());
  }
  const auto& ui = BrushUiStateFor(this);
  std::string suggested_name(
      absl::StripAsciiWhitespace(ui.quick_name_buf.data()));
  if (suggested_name.empty()) {
    suggested_name = absl::StrFormat("Map %02X %dx%d", current_map_,
                                     captured->width, captured->height);
  }
  BeginSavePresetDraft(*captured, std::move(suggested_name), {},
                       std::move(compat));
}

void OverworldEditor::RequestSavePresetFromScratch() {
  if (!shape_presets_initialized_) {
    (void)LoadShapePresets();
  }
  const auto& page = scratch_workspace_.current();
  TileBrush brush;
  std::string suggested_name;
  if (scratch_select_active_) {
    const int min_x =
        std::clamp(static_cast<int>(scratch_select_min_.x), 0, page.width - 1);
    const int max_x =
        std::clamp(static_cast<int>(scratch_select_max_.x), 0, page.width - 1);
    const int min_y =
        std::clamp(static_cast<int>(scratch_select_min_.y), 0, page.height - 1);
    const int max_y =
        std::clamp(static_cast<int>(scratch_select_max_.y), 0, page.height - 1);
    if (min_x <= max_x && min_y <= max_y) {
      brush.width = max_x - min_x + 1;
      brush.height = max_y - min_y + 1;
      brush.tile_ids.reserve(static_cast<size_t>(brush.width) * brush.height);
      for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
          brush.tile_ids.push_back(page.tile_data[x][y]);
        }
      }
      suggested_name =
          absl::StrFormat("%s (%dx%d)", page.name, brush.width, brush.height);
    }
  } else if (page.in_use) {
    brush = page.AsBrush();
    suggested_name = page.name;
  }
  if (!brush.valid()) {
    shape_preset_action_status_ = absl::FailedPreconditionError(
        "Draw or select a non-empty scratch region first");
    return;
  }

  ShapePresetCompatibility compat;
  const int ref_map = page.source_map >= 0 ? page.source_map : current_map_;
  if (ref_map >= 0) {
    compat.world = OverworldCanvasLayout::ClampedWorldForMap(ref_map);
    if (const auto* map = overworld_.overworld_map(ref_map)) {
      compat.area_gfx = map->area_graphics();
      compat.note = absl::StrFormat("Map 0x%02X (gfx 0x%02X)", ref_map,
                                    map->area_graphics());
    }
  }
  BeginSavePresetDraft(brush, std::move(suggested_name), {}, std::move(compat));
}

void OverworldEditor::RequestEditShapePreset(ShapePresetScope scope,
                                             absl::string_view id) {
  const ShapePreset* preset = shape_presets_.Find(scope, id);
  if (!preset)
    return;
  BeginSavePresetDraft(preset->AsBrush(), preset->name, preset->tags,
                       preset->compatibility, /*editing_existing=*/true, scope,
                       preset->id);
}

void OverworldEditor::DrawSaveShapePresetModal() {
  if (shape_preset_draft_.open_requested) {
    ImGui::OpenPopup(kSavePresetPopupId);
    shape_preset_draft_.open_requested = false;
  }
  if (!ImGui::BeginPopupModal(kSavePresetPopupId, &shape_preset_draft_.open,
                              ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }

  auto& draft = shape_preset_draft_;
  auto& ui = BrushUiStateFor(this);
  ImGui::Text(ICON_MD_WIDGETS " %s (%dx%d)",
              draft.editing_existing ? tr("Edit Pattern Brush")
                                     : tr("Save Pattern Brush"),
              draft.width, draft.height);
  ImGui::Separator();

  const ImGuiStyle& style = ImGui::GetStyle();
  const float modal_field_w =
      std::min(gui::ScaledPx(260.0f),
               std::max(gui::ScaledPx(140.0f),
                        ImGui::GetContentRegionAvail().x * 0.60f));
  ImGui::SetNextItemWidth(modal_field_w);
  ImGui::InputText(tr("Name##PresetName"), draft.name_buf.data(),
                   draft.name_buf.size());

  ImGui::SetNextItemWidth(modal_field_w);
  ImGui::Combo(tr("Category##PresetCategory"), &ui.modal_category_idx,
               kCategoryNames, IM_ARRAYSIZE(kCategoryNames));

  ImGui::SetNextItemWidth(modal_field_w);
  ImGui::InputText(tr("Tags##PresetTags"), draft.tags_buf.data(),
                   draft.tags_buf.size());
  ImGui::SameLine();
  ImGui::TextDisabled("(comma-separated)");

  const float tag_gap = gui::ScaledPx(4.0f);
  for (size_t i = 0; i < std::size(kQuickPresetTags); ++i) {
    if (i > 0) {
      const float btn_w = ImGui::CalcTextSize(kQuickPresetTags[i]).x +
                          style.FramePadding.x * 2.0f;
      ImGui::SameLine(0.0f, tag_gap);
      if (ImGui::GetContentRegionAvail().x < btn_w) {
        ImGui::NewLine();
      }
    }
    if (ImGui::SmallButton(kQuickPresetTags[i])) {
      auto tags = ShapePresetLibrary::ParseTagsCsv(draft.tags_buf.data());
      tags.emplace_back(kQuickPresetTags[i]);
      const std::string updated =
          ShapePresetLibrary::JoinTagsCsv(ShapePresetLibrary::ParseTagsCsv(
              ShapePresetLibrary::JoinTagsCsv(tags)));
      CopyCString(updated, draft.tags_buf.data(), draft.tags_buf.size());
    }
  }

  const bool has_project = shape_presets_.has_path(ShapePresetScope::kProject);
  ImGui::Separator();
  ImGui::TextUnformatted(tr("Storage Scope:"));
  ImGui::SameLine();
  int scope_int = static_cast<int>(draft.target_scope);
  {
    gui::DisabledScope disabled(!has_project);
    ImGui::RadioButton(tr("Project"), &scope_int,
                       static_cast<int>(ShapePresetScope::kProject));
  }
  if (!has_project &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "%s", tr("Open a .yaze project to save project-scoped brushes"));
  }
  ImGui::SameLine();
  ImGui::RadioButton(tr("User Global"), &scope_int,
                     static_cast<int>(ShapePresetScope::kGlobal));
  draft.target_scope = static_cast<ShapePresetScope>(scope_int);

  // Compatibility hints (advisory only)
  ImGui::Checkbox(tr("Pin World"), &draft.restrict_world);
  if (draft.restrict_world) {
    ImGui::SameLine();
    static constexpr const char* kWorlds[] = {"Light World", "Dark World",
                                              "Special World"};
    float world_combo_w = gui::ScaledPx(130.0f);
    for (const char* w : kWorlds) {
      world_combo_w = std::max(world_combo_w, ImGui::CalcTextSize(w).x +
                                                  style.FramePadding.x * 2.0f +
                                                  ImGui::GetFrameHeight());
    }
    ImGui::SetNextItemWidth(world_combo_w);
    ImGui::Combo("##PresetCompatWorld", &draft.compat_world, kWorlds, 3);
  }
  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x < gui::ScaledPx(120.0f)) {
    ImGui::NewLine();
  }
  ImGui::Checkbox(tr("Pin Area GFX"), &draft.restrict_area_gfx);
  if (draft.restrict_area_gfx) {
    ImGui::SameLine();
    const float gfx_w =
        std::max(gui::ScaledPx(72.0f), ImGui::CalcTextSize("FF").x +
                                           style.FramePadding.x * 2.0f +
                                           gui::ScaledPx(16.0f));
    ImGui::SetNextItemWidth(gfx_w);
    ImGui::InputInt("##PresetCompatGfx", &draft.compat_area_gfx, 0, 0,
                    ImGuiInputTextFlags_CharsHexadecimal);
    draft.compat_area_gfx = std::clamp(draft.compat_area_gfx, 0, 0xFF);
  }
  ImGui::SetNextItemWidth(modal_field_w);
  ImGui::InputText(tr("Note##PresetNote"), draft.note_buf.data(),
                   draft.note_buf.size());

  // Mask helper + interactive transparent cell toggle preview
  ImGui::Separator();
  ShapePreset preview_preset;
  preview_preset.id = "draft";
  preview_preset.name = "draft";
  preview_preset.width = draft.width;
  preview_preset.height = draft.height;
  preview_preset.tiles = draft.tiles;

  std::vector<int> mask_candidates;
  {
    std::set<int> uniq;
    for (int id : draft.tiles) {
      if (!TileBrush::IsTransparent(id))
        uniq.insert(id);
    }
    mask_candidates.assign(uniq.begin(), uniq.end());
  }
  if (!mask_candidates.empty()) {
    draft.mask_tile_idx = std::clamp(
        draft.mask_tile_idx, 0, static_cast<int>(mask_candidates.size()) - 1);
    const std::string preview_lbl =
        absl::StrFormat("0x%03X", mask_candidates[draft.mask_tile_idx]);
    const float mask_combo_w =
        std::max(gui::ScaledPx(100.0f), ImGui::CalcTextSize("0x3FF").x +
                                            style.FramePadding.x * 2.0f +
                                            ImGui::GetFrameHeight());
    ImGui::SetNextItemWidth(mask_combo_w);
    if (ImGui::BeginCombo("##MaskTileCombo", preview_lbl.c_str())) {
      for (size_t i = 0; i < mask_candidates.size(); ++i) {
        const std::string lbl = absl::StrFormat("0x%03X", mask_candidates[i]);
        if (ImGui::Selectable(lbl.c_str(),
                              static_cast<int>(i) == draft.mask_tile_idx)) {
          draft.mask_tile_idx = static_cast<int>(i);
        }
      }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Mask as Transparent"))) {
      const int target_tile = mask_candidates[draft.mask_tile_idx];
      std::vector<int> next_tiles = draft.tiles;
      for (int& cell : next_tiles) {
        if (cell == target_tile)
          cell = TileBrush::kTransparentTile;
      }
      if (std::any_of(next_tiles.begin(), next_tiles.end(),
                      [](int id) { return !TileBrush::IsTransparent(id); })) {
        draft.tiles = std::move(next_tiles);
        draft.error_message.clear();
      } else {
        draft.error_message =
            "At least one non-transparent tile must remain in the preset";
      }
    }
    ImGui::SameLine();
  }
  if (ImGui::Button(tr("Reset Cells"))) {
    draft.tiles = draft.original_tiles;
    draft.error_message.clear();
  }
  ImGui::TextDisabled(
      "%s",
      tr("Click any cell below to toggle Transparent (leaves map untouched)."));

  // Preview grid
  if (!shape_preset_draft_bitmap_) {
    shape_preset_draft_bitmap_ = std::make_unique<gfx::Bitmap>();
  }
  preview_preset.tiles = draft.tiles;
  if (preview_preset.AsBrush().HasOpaqueTile()) {
    (void)RebuildShapePresetBitmap(preview_preset, *shape_preset_draft_bitmap_,
                                   shape_preset_draft_revision_);
  }

  const float max_preview_dim = std::min(
      gui::ScaledPx(224.0f),
      std::max(gui::ScaledPx(96.0f), ImGui::GetContentRegionAvail().x));
  const float cell_px =
      std::clamp(std::min(max_preview_dim / std::max(1, draft.width),
                          max_preview_dim / std::max(1, draft.height)),
                 gui::ScaledPx(16.0f), gui::ScaledPx(36.0f));
  const ImVec2 canvas_sz(draft.width * cell_px, draft.height * cell_px);
  const ImVec2 top_left = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##PresetCellToggleGrid", canvas_sz);
  DrawPresetThumbnailWithTransparency(
      ImGui::GetWindowDrawList(), preview_preset,
      shape_preset_draft_bitmap_.get(), top_left, canvas_sz);

  // Grid lines and click-to-toggle cell transparency
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 grid_col = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.editor_grid.WithAlpha(50.0f / 255.0f)));
  auto* dl = ImGui::GetWindowDrawList();
  for (int x = 1; x < draft.width; ++x) {
    const float px = top_left.x + x * cell_px;
    dl->AddLineV(px, top_left.y, top_left.y + canvas_sz.y, grid_col);
  }
  for (int y = 1; y < draft.height; ++y) {
    const float py = top_left.y + y * cell_px;
    dl->AddLineH(top_left.x, top_left.x + canvas_sz.x, py, grid_col);
  }
  if (ImGui::IsItemHovered()) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const int cx = std::clamp(
        static_cast<int>((mouse.x - top_left.x) / cell_px), 0, draft.width - 1);
    const int cy =
        std::clamp(static_cast<int>((mouse.y - top_left.y) / cell_px), 0,
                   draft.height - 1);
    const int idx = cy * draft.width + cx;
    const ImVec2 h0(top_left.x + cx * cell_px, top_left.y + cy * cell_px);
    dl->AddRect(h0, ImVec2(h0.x + cell_px, h0.y + cell_px),
                ImGui::GetColorU32(gui::GetPrimaryVec4()), 0.0f,
                std::max(1.0f, gui::ScaledPx(2.0f)));
    if (TileBrush::IsTransparent(draft.tiles[idx])) {
      ImGui::SetTooltip("(%d, %d): Transparent (click to restore 0x%03X)", cx,
                        cy, draft.original_tiles[idx]);
    } else {
      ImGui::SetTooltip("(%d, %d): Tile16 0x%03X (click to make Transparent)",
                        cx, cy, draft.tiles[idx]);
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
      if (TileBrush::IsTransparent(draft.tiles[idx])) {
        if (!TileBrush::IsTransparent(draft.original_tiles[idx])) {
          draft.tiles[idx] = draft.original_tiles[idx];
          draft.error_message.clear();
        }
      } else {
        const int prev = draft.tiles[idx];
        draft.tiles[idx] = TileBrush::kTransparentTile;
        const bool has_opaque =
            std::any_of(draft.tiles.begin(), draft.tiles.end(),
                        [](int id) { return !TileBrush::IsTransparent(id); });
        if (!has_opaque) {
          draft.tiles[idx] = prev;
          draft.error_message =
              "Preset must retain at least one non-transparent tile";
        } else {
          draft.error_message.clear();
        }
      }
    }
  }

  if (!draft.error_message.empty()) {
    ImGui::TextColored(gui::GetErrorVec4(), "%s", draft.error_message.c_str());
  }

  ImGui::Separator();
  const char* save_label = ICON_MD_CHECK " Save Brush";
  const float save_btn_w =
      std::max(gui::ScaledPx(120.0f),
               ImGui::CalcTextSize(save_label).x + style.FramePadding.x * 2.0f);
  if (ImGui::Button(save_label, ImVec2(save_btn_w, 0.0f))) {
    TileBrush edited_brush{draft.width, draft.height, draft.tiles};
    ShapePresetCompatibility compat;
    if (draft.restrict_world)
      compat.world = draft.compat_world;
    if (draft.restrict_area_gfx)
      compat.area_gfx = draft.compat_area_gfx;
    compat.note = draft.note_buf.data();

    auto merged_tags = MergeCategoryWithTags(
        ComboIdxToCategory(ui.modal_category_idx),
        ShapePresetLibrary::ParseTagsCsv(draft.tags_buf.data()));

    auto preset_or = ShapePresetLibrary::MakeFromBrush(
        edited_brush, draft.name_buf.data(), std::move(merged_tags),
        std::move(compat), std::nullopt,
        draft.editing_existing ? draft.original_id : "");
    if (!preset_or.ok()) {
      draft.error_message = std::string(preset_or.status().message());
    } else {
      const ShapePresetScope dest_scope = draft.target_scope;
      const bool move_scope =
          draft.editing_existing && dest_scope != draft.original_scope;
      const std::string action_label = draft.editing_existing
                                           ? "Update pattern brush"
                                           : "Create pattern brush";
      const auto status = ApplyShapePresetMutation(action_label, [&]() {
        if (move_scope) {
          RETURN_IF_ERROR(
              shape_presets_.Remove(draft.original_scope, draft.original_id));
        }
        auto upserted = shape_presets_.Upsert(dest_scope, *preset_or);
        if (!upserted.ok())
          return upserted.status();
        active_shape_preset_ = std::make_pair(dest_scope, *upserted);
        ui.active_builtin_id.clear();
        return absl::OkStatus();
      });
      if (!status.ok()) {
        draft.error_message = std::string(status.message());
      } else {
        shape_preset_action_status_ = absl::OkStatus();
        draft.open = false;
        ImGui::CloseCurrentPopup();
      }
    }
  }
  ImGui::SameLine();
  const char* cancel_label = ICON_MD_CLOSE " Cancel";
  const float cancel_btn_w =
      std::max(gui::ScaledPx(104.0f), ImGui::CalcTextSize(cancel_label).x +
                                          style.FramePadding.x * 2.0f);
  if (ImGui::Button(cancel_label, ImVec2(cancel_btn_w, 0.0f))) {
    draft.open = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

absl::Status OverworldEditor::DrawShapePresetsPanel() {
  using namespace ImGui;
  if (is_lyra_preview()) {
    TextDisabled("Read-only preview: pattern brushes unavailable");
    return absl::OkStatus();
  }

  std::filesystem::path current_project_path;
  if (auto* project = TerrainProject()) {
    const std::string resolved = project->OverworldShapePresetsPath();
    if (!resolved.empty())
      current_project_path = std::filesystem::path(resolved);
  }
  if (!shape_presets_initialized_ ||
      current_project_path != shape_presets_project_path_) {
    (void)LoadShapePresets();
  }

  auto& ui = BrushUiStateFor(this);
  const TileBrush* active_brush = selection_brush();
  if (!active_brush || !active_brush->valid()) {
    active_shape_preset_.reset();
    ui.active_builtin_id.clear();
  }

  std::optional<TileBrush> captured_selection;
  int captured_world = std::clamp(current_world_, 0, 2);
  if (tile_painting_) {
    auto sel_or = tile_painting_->CreateBrushFromSelection();
    if (sel_or.ok()) {
      captured_selection = std::move(*sel_or);
      captured_world = std::clamp(tile_painting_->ActiveSelectionWorld(), 0, 2);
    }
  }
  if (!captured_selection && active_brush && active_brush->valid()) {
    captured_selection = *active_brush;
  }
  const bool can_save_selection =
      captured_selection.has_value() && captured_selection->valid() &&
      captured_selection->width <= ShapePreset::kMaxDimension &&
      captured_selection->height <= ShapePreset::kMaxDimension;
  const auto& scratch_page = scratch_workspace_.current();
  const bool can_save_scratch = scratch_select_active_ || scratch_page.in_use;

  const ImGuiStyle& style = GetStyle();
  const float avail_full =
      std::max(gui::ScaledPx(120.0f), GetContentRegionAvail().x);

  // Header status strip: active brush indicator + Scratch/Reload helpers
  {
    const ImVec4 primary = gui::GetPrimaryVec4();
    if (active_brush && active_brush->valid()) {
      TextColored(primary, ICON_MD_BRUSH " Brush %dx%d", active_brush->width,
                  active_brush->height);
    } else {
      TextDisabled(ICON_MD_WIDGETS " Select or save a pattern");
    }
    const char* scratch_lbl = ICON_MD_ADD " Scratch";
    const char* reload_lbl = ICON_MD_REFRESH "##ReloadPresets";
    const float scratch_w =
        CalcTextSize(scratch_lbl).x + style.FramePadding.x * 2.0f;
    const float reload_w =
        CalcTextSize(ICON_MD_REFRESH).x + style.FramePadding.x * 2.0f;
    const float pair_w = scratch_w + style.ItemSpacing.x + reload_w;
    if (GetContentRegionAvail().x >= pair_w + gui::ScaledPx(8.0f)) {
      SameLine();
      const float right_x =
          GetCursorPosX() + GetContentRegionAvail().x - pair_w;
      if (right_x > GetCursorPosX()) {
        SetCursorPosX(right_x);
      }
    }
    {
      gui::DisabledScope disabled(!can_save_scratch);
      if (SmallButton(scratch_lbl)) {
        RequestSavePresetFromScratch();
      }
    }
    if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      SetTooltip("%s", can_save_scratch
                           ? tr("Save current scratch region/page as a brush")
                           : tr("Draw or select tiles in Scratch Space first"));
    }
    SameLine();
    if (SmallButton(reload_lbl)) {
      shape_preset_action_status_ = LoadShapePresets();
    }
    if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      SetTooltip("%s", tr("Reload brushes from overworld_shape_presets JSON"));
    }
  }

  // 1-Click "Save Selection as Brush" Bar
  {
    const float gap = style.ItemSpacing.x;
    const float cat_w = std::clamp(avail_full * 0.36f, gui::ScaledPx(72.0f),
                                   gui::ScaledPx(112.0f));
    const float name_w =
        std::max(gui::ScaledPx(80.0f), avail_full - cat_w - gap);
    SetNextItemWidth(name_w);
    InputTextWithHint("##QuickBrushName", "Brush name...",
                      ui.quick_name_buf.data(), ui.quick_name_buf.size());
    if (GetContentRegionAvail().x >= cat_w + gap) {
      SameLine(0.0f, gap);
    }
    SetNextItemWidth(std::min(cat_w, GetContentRegionAvail().x));
    Combo("##QuickBrushCat", &ui.quick_category_idx, kCategoryNames,
          IM_ARRAYSIZE(kCategoryNames));

    const char* save_sel_lbl = ICON_MD_BOOKMARK_ADD " Save Selection as Brush";
    const char* mask_btn_lbl = ICON_MD_TUNE "##MaskSelectionModal";
    const float mask_btn_w =
        CalcTextSize(ICON_MD_TUNE).x + style.FramePadding.x * 2.0f;
    const float save_btn_w = std::max(
        gui::ScaledPx(110.0f), avail_full - mask_btn_w - style.ItemSpacing.x);
    {
      gui::DisabledScope disabled(!can_save_selection);
      std::optional<gui::StyleColorGuard> accent_guard;
      if (can_save_selection) {
        accent_guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
      }
      if (Button(save_sel_lbl, ImVec2(save_btn_w, 0.0f))) {
        const ShapePresetScope dest_scope =
            shape_presets_.has_path(ShapePresetScope::kProject)
                ? ShapePresetScope::kProject
                : ShapePresetScope::kGlobal;
        SaveSelectionBrushOptions req;
        req.name = ui.quick_name_buf.data();
        req.category = ComboIdxToCategory(ui.quick_category_idx);
        req.world = captured_world;
        req.scope = dest_scope;
        if (const auto* map = overworld_.overworld_map(current_map_)) {
          req.area_gfx = map->area_graphics();
          req.note = absl::StrFormat("Map 0x%02X (gfx 0x%02X)", current_map_,
                                     map->area_graphics());
        }
        std::optional<std::pair<ShapePresetScope, std::string>> saved_ref;
        absl::Status save_status = ApplyShapePresetMutation(
            "Save selection as brush", [&]() -> absl::Status {
              ASSIGN_OR_RETURN(const ShapePreset saved,
                               SaveSelectionAsBrush(shape_presets_,
                                                    *captured_selection, req));
              saved_ref = std::make_pair(dest_scope, saved.id);
              return absl::OkStatus();
            });
        if (save_status.ok() && saved_ref.has_value()) {
          (void)ActivateShapePreset(saved_ref->first, saved_ref->second);
          ui.quick_name_buf.fill('\0');
          ui.quick_status_note = absl::StrFormat(
              "Saved %s brush (%dx%d)", PatternBrushCategoryLabel(req.category),
              captured_selection->width, captured_selection->height);
          ui.quick_status_is_error = false;
          shape_preset_action_status_ = absl::OkStatus();
        } else {
          ui.quick_status_note = std::string(save_status.message());
          ui.quick_status_is_error = true;
          shape_preset_action_status_ = save_status;
        }
      }
    }
    if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (can_save_selection) {
        SetTooltip("Save %dx%d selection (World %d) as a %s brush to %s JSON",
                   captured_selection->width, captured_selection->height,
                   captured_world,
                   PatternBrushCategoryLabel(
                       ComboIdxToCategory(ui.quick_category_idx)),
                   shape_presets_.has_path(ShapePresetScope::kProject)
                       ? "project"
                       : "global");
      } else {
        SetTooltip(
            "%s",
            tr("Right-drag on the map to select a region first (<=32x32)"));
      }
    }
    SameLine();
    {
      gui::DisabledScope disabled(!can_save_selection);
      if (Button(mask_btn_lbl, ImVec2(mask_btn_w, 0.0f))) {
        RequestSavePresetFromSelection();
      }
    }
    if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      SetTooltip("%s",
                 tr("Edit transparency mask, tags, and compatibility..."));
    }

    if (!ui.quick_status_note.empty()) {
      TextColored(ui.quick_status_is_error ? gui::GetErrorVec4()
                                           : gui::GetPrimaryVec4(),
                  "%s", ui.quick_status_note.c_str());
    }
  }

  Separator();

  // Search + Source Scope Filter
  static constexpr const char* kSourceItems[] = {"All Sources", "Project",
                                                 "Global", "Built-in"};
  float scope_w = gui::ScaledPx(92.0f);
  for (const char* item : kSourceItems) {
    scope_w =
        std::max(scope_w, CalcTextSize(item).x + style.FramePadding.x * 2.0f +
                              GetFrameHeight());
  }
  scope_w = std::min(scope_w, avail_full * 0.48f);
  SetNextItemWidth(scope_w);
  Combo("##PresetScopeFilter", &ui.source_filter, kSourceItems, 4);
  const float rem_x = GetContentRegionAvail().x;
  if (rem_x >= gui::ScaledPx(96.0f)) {
    SameLine();
  }
  SetNextItemWidth(std::max(gui::ScaledPx(80.0f), GetContentRegionAvail().x));
  InputTextWithHint("##PresetSearch", "Search brushes, #crenel...",
                    shape_preset_search_buf_.data(),
                    shape_preset_search_buf_.size());

  // Category filter chips (`All`, `Cliff`, `Stair`, `Bridge`, `Corner`, `Custom`)
  {
    static constexpr std::array<PatternBrushCategory, 6> kFilterCats = {
        PatternBrushCategory::kAll,    PatternBrushCategory::kCliff,
        PatternBrushCategory::kStair,  PatternBrushCategory::kBridge,
        PatternBrushCategory::kCorner, PatternBrushCategory::kCustom,
    };
    const float chip_gap = gui::ScaledPx(4.0f);
    for (size_t i = 0; i < kFilterCats.size(); ++i) {
      const auto cat = kFilterCats[i];
      const char* label = PatternBrushCategoryLabel(cat);
      const float chip_w = CalcTextSize(label).x + style.FramePadding.x * 2.0f;
      if (i > 0) {
        if (GetContentRegionAvail().x >= chip_w + chip_gap) {
          SameLine(0.0f, chip_gap);
        }
      }
      const bool selected = (ui.category_filter == cat);
      std::optional<gui::StyleColorGuard> sel_guard;
      if (selected) {
        sel_guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
      }
      if (SmallButton(label)) {
        ui.category_filter = cat;
      }
    }
  }

  std::optional<ShapePresetScope> scope_filter;
  bool include_library = true;
  bool include_builtin = true;
  if (ui.source_filter == 1) {
    scope_filter = ShapePresetScope::kProject;
    include_builtin = false;
  } else if (ui.source_filter == 2) {
    scope_filter = ShapePresetScope::kGlobal;
    include_builtin = false;
  } else if (ui.source_filter == 3) {
    include_library = false;
  }

  // Optional tag filter chips (progressive disclosure)
  std::set<std::string> unique_tags;
  if (include_library) {
    for (const auto& t : shape_presets_.CollectTags(scope_filter)) {
      unique_tags.insert(t);
    }
  }
  if (include_builtin) {
    for (const auto& p : BuiltinCrenelAndKalyxoPatterns()) {
      for (const auto& t : p.tags) {
        unique_tags.insert(absl::AsciiStrToLower(t));
      }
    }
  }
  if (!unique_tags.empty()) {
    const std::string tag_hdr =
        shape_preset_tag_filter_.empty()
            ? "Tag Filters"
            : absl::StrCat("Tag: #", shape_preset_tag_filter_);
    if (TreeNodeEx(tag_hdr.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth)) {
      const float chip_gap = gui::ScaledPx(4.0f);
      auto chip = [&](const char* label, const std::string& tag_value) {
        const bool selected = (shape_preset_tag_filter_ == tag_value);
        std::optional<gui::StyleColorGuard> selected_guard;
        if (selected) {
          selected_guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
        }
        if (SmallButton(label)) {
          shape_preset_tag_filter_ = selected ? std::string() : tag_value;
        }
      };
      chip("All Tags", "");
      for (const auto& tag : unique_tags) {
        const float chip_w =
            CalcTextSize(tag.c_str()).x + style.FramePadding.x * 2.0f;
        if (GetContentRegionAvail().x >= chip_w + chip_gap) {
          SameLine(0.0f, chip_gap);
        }
        chip(tag.c_str(), tag);
      }
      TreePop();
    }
  }

  // Surface any disk load/save errors without silently dropping files.
  for (ShapePresetScope scope :
       {ShapePresetScope::kProject, ShapePresetScope::kGlobal}) {
    if (!shape_presets_.load_status(scope).ok()) {
      TextColored(
          gui::GetErrorVec4(), "%s load error: %s", ScopeBadge(scope).c_str(),
          std::string(shape_presets_.load_status(scope).message()).c_str());
    }
    if (!shape_presets_.save_status(scope).ok()) {
      TextColored(
          gui::GetWarningVec4(), "%s save error: %s", ScopeBadge(scope).c_str(),
          std::string(shape_presets_.save_status(scope).message()).c_str());
      SameLine();
      if (SmallButton(scope == ShapePresetScope::kProject
                          ? "Retry##SaveProjPresets"
                          : "Retry##SaveGlobPresets")) {
        shape_preset_action_status_ = shape_presets_.SaveScope(scope);
      }
    }
  }
  if (!shape_preset_action_status_.ok()) {
    TextWrapped("Presets: %s",
                std::string(shape_preset_action_status_.message()).c_str());
  }

  Separator();

  const auto filtered = FilterPatternBrushItems(
      shape_presets_, scope_filter, include_library, include_builtin,
      ui.category_filter, shape_preset_tag_filter_,
      shape_preset_search_buf_.data());
  if (filtered.empty()) {
    gui::StyleColorGuard disabled_text_guard(
        ImGuiCol_Text, GetStyleColorVec4(ImGuiCol_TextDisabled));
    TextWrapped(
        "No matching pattern brushes.\nClear filters or right-drag on the "
        "map and click 'Save Selection as Brush'.");
    return absl::OkStatus();
  }

  const int current_area_gfx =
      overworld_.is_loaded() && overworld_.overworld_map(current_map_)
          ? overworld_.overworld_map(current_map_)->area_graphics()
          : -1;

  BeginChild("##ShapePresetsList", ImVec2(0, 0), ImGuiChildFlags_None);
  std::optional<std::function<void()>> deferred_action;
  for (size_t i = 0; i < filtered.size(); ++i) {
    const auto& item = filtered[i];
    const ShapePreset& preset = *item.preset;
    const ShapePresetScope scope = item.scope;
    const std::string cache_key = absl::StrCat(
        item.is_builtin ? "b:"
                        : (scope == ShapePresetScope::kProject ? "p:" : "g:"),
        preset.id);
    gui::IdScope preset_scope(cache_key.c_str());

    const bool is_active = item.is_builtin
                               ? (ui.active_builtin_id == preset.id &&
                                  BrushMatchesPreset(active_brush, preset))
                               : (active_shape_preset_.has_value() &&
                                  active_shape_preset_->first == scope &&
                                  active_shape_preset_->second == preset.id &&
                                  BrushMatchesPreset(active_brush, preset));
    const bool compat_matches =
        current_area_gfx < 0 ||
        preset.compatibility.Matches(current_world_, current_area_gfx);

    const float thumb_slot = gui::ScaledPx(52.0f);
    const float src_w = static_cast<float>(preset.width * 16);
    const float src_h = static_cast<float>(preset.height * 16);
    const float scale = std::min(thumb_slot / src_w, thumb_slot / src_h);
    const ImVec2 thumb_sz(
        std::max(gui::ScaledPx(4.0f), std::round(src_w * scale)),
        std::max(gui::ScaledPx(4.0f), std::round(src_h * scale)));

    const float pad_y = gui::ScaledPx(4.0f);
    const float line_h = GetTextLineHeight();
    const float line_gap =
        std::max(gui::ScaledPx(2.0f), style.ItemSpacing.y * 0.5f);
    const float min_text_row_h = pad_y * 2.0f + line_h * 2.0f + line_gap;
    const float row_h = std::max(
        {thumb_slot + pad_y * 2.0f, gui::ScaledPx(48.0f), min_text_row_h});
    const ImVec2 row_pos = GetCursorScreenPos();
    const float row_avail_w =
        std::max(gui::ScaledPx(100.0f), GetContentRegionAvail().x);

    auto activate_this = [this, item, preset]() {
      if (item.is_builtin) {
        const TileBrush brush = preset.AsBrush();
        if (overworld_.is_loaded() && !overworld_.tiles16().empty() &&
            std::any_of(
                brush.tile_ids.begin(), brush.tile_ids.end(), [this](int t) {
                  return !TileBrush::IsTransparent(t) &&
                         t >= static_cast<int>(overworld_.tiles16().size());
                })) {
          shape_preset_action_status_ = absl::FailedPreconditionError(
              "Curated brush references Tile16 IDs absent from this ROM");
          return;
        }
        scratch_select_active_ = false;
        SetSelectionBrush(brush);
        BrushUiStateFor(this).active_builtin_id = preset.id;
        if (current_mode == EditingMode::MOUSE) {
          current_mode = EditingMode::DRAW_TILE;
          ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
        }
        shape_preset_action_status_ = absl::OkStatus();
      } else {
        shape_preset_action_status_ =
            ActivateShapePreset(item.scope, preset.id);
      }
    };

    if (Selectable("##PresetCard", is_active, ImGuiSelectableFlags_AllowOverlap,
                   ImVec2(row_avail_w, row_h))) {
      deferred_action = activate_this;
    }

    if (BeginPopupContextItem("##PresetCardMenu")) {
      if (MenuItem("Use as Multi-Tile Brush")) {
        deferred_action = activate_this;
      }
      if (MenuItem("Stamp to Scratch Workspace")) {
        deferred_action = [this, brush = preset.AsBrush()]() {
          BeginScratchEdit();
          const auto st = scratch_workspace_.Stamp(brush, 0, 0);
          FinishScratchEdit("Stamp preset to scratch");
          shape_preset_action_status_ =
              st.ok() ? RebuildScratchBitmapFromTileData() : st;
        };
      }
      if (item.is_builtin) {
        const ShapePresetScope dest_scope =
            shape_presets_.has_path(ShapePresetScope::kProject)
                ? ShapePresetScope::kProject
                : ShapePresetScope::kGlobal;
        const char* copy_lbl = dest_scope == ShapePresetScope::kProject
                                   ? "Save Copy to Project"
                                   : "Save Copy to Global";
        if (MenuItem(copy_lbl)) {
          deferred_action = [this, preset, dest_scope]() {
            ShapePreset copy = preset;
            copy.id.clear();
            shape_preset_action_status_ = ApplyShapePresetMutation(
                "Copy curated brush to library", [&]() {
                  return shape_presets_.Upsert(dest_scope, std::move(copy))
                      .status();
                });
          };
        }
      } else {
        if (MenuItem("Edit / Toggle Transparency...")) {
          deferred_action = [this, scope, id = preset.id]() {
            RequestEditShapePreset(scope, id);
          };
        }
        if (MenuItem("Duplicate")) {
          deferred_action = [this, scope, id = preset.id]() {
            shape_preset_action_status_ = ApplyShapePresetMutation(
                "Duplicate shape preset",
                [&]() { return shape_presets_.Duplicate(scope, id).status(); });
          };
        }
        const ShapePresetScope other_scope = scope == ShapePresetScope::kProject
                                                 ? ShapePresetScope::kGlobal
                                                 : ShapePresetScope::kProject;
        const bool can_other = shape_presets_.has_path(other_scope);
        const char* move_label = scope == ShapePresetScope::kProject
                                     ? "Move to Global"
                                     : "Move to Project";
        const char* copy_label = scope == ShapePresetScope::kProject
                                     ? "Copy to Global"
                                     : "Copy to Project";
        if (MenuItem(copy_label, nullptr, false, can_other)) {
          deferred_action = [this, scope, other_scope, id = preset.id]() {
            shape_preset_action_status_ =
                ApplyShapePresetMutation("Copy shape preset scope", [&]() {
                  return shape_presets_
                      .TransferScope(scope, id, other_scope, false)
                      .status();
                });
          };
        }
        if (MenuItem(move_label, nullptr, false, can_other)) {
          deferred_action = [this, scope, other_scope, id = preset.id]() {
            shape_preset_action_status_ =
                ApplyShapePresetMutation("Move shape preset scope", [&]() {
                  return shape_presets_
                      .TransferScope(scope, id, other_scope, true)
                      .status();
                });
          };
        }
        Separator();
        if (MenuItem("Delete")) {
          deferred_action = [this, scope, id = preset.id]() {
            shape_preset_action_status_ =
                ApplyShapePresetMutation("Delete shape preset", [&]() {
                  if (active_shape_preset_ &&
                      active_shape_preset_->first == scope &&
                      active_shape_preset_->second == id) {
                    active_shape_preset_.reset();
                  }
                  return shape_presets_.Remove(scope, id);
                });
          };
        }
      }
      EndPopup();
    }

    if (IsItemHovered()) {
      BeginTooltip();
      Text("%s (%dx%d)", preset.name.c_str(), preset.width, preset.height);
      TextDisabled(
          "Category: %s  |  Source: %s",
          PatternBrushCategoryLabel(item.category),
          item.is_builtin ? "Built-in Curated" : ScopeBadge(scope).c_str());
      if (!preset.tags.empty()) {
        Text("Tags: %s", ShapePresetLibrary::JoinTagsCsv(preset.tags).c_str());
      }
      const int trans = preset.TransparentCount();
      if (trans > 0) {
        TextDisabled("%d transparent cell(s) keep map tiles intact", trans);
      }
      if (!preset.compatibility.empty()) {
        const std::string summary = preset.compatibility.Summary();
        if (compat_matches) {
          TextDisabled("Compat: %s", summary.c_str());
        } else {
          TextColored(gui::GetWarningVec4(),
                      ICON_MD_WARNING_AMBER " Expected: %s", summary.c_str());
        }
      }
      TextDisabled("%s",
                   tr("Click to arm brush; hold-drag to repeat along X/Y"));
      EndTooltip();
    }

    // Draw aspect-preserved nearest-neighbor thumbnail centered in slot + card text
    const float pad_x = gui::ScaledPx(4.0f);
    ImDrawList* dl = GetWindowDrawList();
    if (is_active) {
      dl->AddRect(row_pos, ImVec2(row_pos.x + row_avail_w, row_pos.y + row_h),
                  GetColorU32(gui::GetPrimaryVec4()), 2.0f, 1.5f);
    }
    const ImVec2 slot_origin(row_pos.x + pad_x,
                             row_pos.y + (row_h - thumb_slot) * 0.5f);
    const ImVec2 thumb_pos(slot_origin.x + (thumb_slot - thumb_sz.x) * 0.5f,
                           slot_origin.y + (thumb_slot - thumb_sz.y) * 0.5f);
    gfx::Bitmap* thumb_bmp = EnsureShapePresetThumbnail(preset, cache_key);
    DrawPresetThumbnailWithTransparency(dl, preset, thumb_bmp, thumb_pos,
                                        thumb_sz);

    const float text_x = row_pos.x + thumb_slot + gui::ScaledPx(12.0f);
    const float warn_w =
        compat_matches
            ? pad_x
            : CalcTextSize(ICON_MD_WARNING_AMBER).x + gui::ScaledPx(8.0f);
    const float line1_y = row_pos.y + pad_y;
    const float line2_y = line1_y + line_h + line_gap;
    dl->PushClipRect(
        ImVec2(text_x, row_pos.y),
        ImVec2(std::max(text_x + 1.0f, row_pos.x + row_avail_w - warn_w),
               row_pos.y + row_h),
        true);
    dl->AddText(ImVec2(text_x, line1_y), GetColorU32(ImGuiCol_Text),
                preset.name.c_str());

    const char* source_short =
        item.is_builtin
            ? "Curated"
            : (scope == ShapePresetScope::kProject ? "Proj" : "Glob");
    std::string meta =
        absl::StrFormat("%dx%d  %s  %s", preset.width, preset.height,
                        PatternBrushCategoryLabel(item.category), source_short);
    if (!preset.tags.empty()) {
      absl::StrAppend(&meta, "  #",
                      ShapePresetLibrary::JoinTagsCsv(preset.tags));
    }
    dl->AddText(ImVec2(text_x, line2_y), GetColorU32(ImGuiCol_TextDisabled),
                meta.c_str());
    dl->PopClipRect();
    if (!compat_matches) {
      dl->AddText(ImVec2(row_pos.x + row_avail_w - warn_w + pad_x,
                         row_pos.y + gui::ScaledPx(5.0f)),
                  GetColorU32(gui::GetWarningVec4()), ICON_MD_WARNING_AMBER);
    }
  }
  if (deferred_action) {
    (*deferred_action)();
  }
  EndChild();

  return absl::OkStatus();
}

void ClearBrushBrowserUiState(const OverworldEditor* editor) {
  BrushUiStateMap().erase(editor);
}

}  // namespace yaze::editor
