#include "app/editor/overworld/ui/tiles/scratch_space.h"
#include "app/editor/overworld/scratch_variant.h"
#include "app/editor/overworld/stamp_arming.h"
#include "app/editor/overworld/ui/shared/overworld_live_layout.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/formation_destination_check.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/painting/tile_brush_preview.h"
#include "app/editor/registry/undo_action.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/color.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/panel_splitter.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"
#include "util/i18n/tr.h"
#include "util/macro.h"
#include "util/platform_paths.h"

namespace yaze::editor {
namespace {

constexpr const char* kPatternRoles[] = {"transition", "corner",   "edge",
                                         "island",     "landmark", "custom"};
constexpr const char* kTileLabelCategories[] = {"transition", "sand",  "grass",
                                                "water",      "cliff", "path",
                                                "structure",  "custom"};
constexpr const char* kRenamePagePopupId = "Rename Scratch Page##Popup";

void CopyTextBuf(const std::string& src, char* dst, size_t dst_size) {
  if (dst_size == 0) {
    return;
  }
  const size_t n = std::min(src.size(), dst_size - 1);
  if (n > 0) {
    std::memcpy(dst, src.data(), n);
  }
  dst[n] = '\0';
}

int FindComboIndex(const char* const* items, int count,
                   const std::string& value) {
  for (int i = 0; i < count; ++i) {
    if (value == items[i]) {
      return i;
    }
  }
  return count - 1;
}

float ButtonWidth(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x +
         ImGui::GetStyle().FramePadding.x * 2.0f;
}

float SmallButtonWidth(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x +
         ImGui::GetStyle().FramePadding.x * 2.0f;
}

bool CanFitSameLine(float next_width, float spacing = -1.0f) {
  const float sp = spacing >= 0.0f ? spacing : ImGui::GetStyle().ItemSpacing.x;
  const float line_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  return ImGui::GetItemRectMax().x + sp + next_width <= line_right;
}

void SameLineIfFits(float next_width, float spacing = -1.0f) {
  if (!CanFitSameLine(next_width, spacing)) {
    return;
  }
  if (spacing >= 0.0f) {
    ImGui::SameLine(0.0f, spacing);
  } else {
    ImGui::SameLine();
  }
}

// Stamp chip text: "<name> WxH", unless the name already ends in the exact
// " WxH" token (so "Quay corner 5x4" is not shown as "... 5x4 5x4").
std::string StampChipLabel(const std::string& name, int w, int h) {
  const std::string dims = absl::StrFormat("%dx%d", w, h);
  const std::string suffix = " " + dims;
  if (name == dims ||
      (name.size() >= suffix.size() &&
       name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)) {
    return name;
  }
  return absl::StrCat(name, " ", dims);
}

bool DrawCompactActiveButton(const char* label, bool active,
                             const char* tooltip = nullptr) {
  std::optional<gui::StyleColorGuard> btn_guard;
  std::optional<gui::StyleColorGuard> txt_guard;
  if (active) {
    const ImVec4 fill = gui::GetPrimaryVec4();
    btn_guard.emplace(ImGuiCol_Button, fill);
    txt_guard.emplace(ImGuiCol_Text,
                      gui::TextColorForFill(fill, gui::GetTextPrimaryVec4(),
                                            gui::GetOnPrimaryVec4()));
  }
  const bool pressed = ImGui::SmallButton(label);
  if (tooltip && *tooltip &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    ImGui::SetTooltip("%s", tooltip);
  }
  return pressed;
}

void DrawClippedEllipsisText(ImDrawList* draw, const ImVec2& pos, float max_w,
                             ImU32 color, const std::string& text) {
  if (!draw || max_w <= 2.0f || text.empty()) {
    return;
  }
  const float line_h = ImGui::GetTextLineHeight();
  const bool clipped = ImGui::CalcTextSize(text.c_str()).x > max_w;
  const float ellipsis_w = clipped ? ImGui::CalcTextSize("...").x : 0.0f;
  const float text_right = pos.x + std::max(0.0f, max_w - ellipsis_w);
  draw->PushClipRect(pos, ImVec2(text_right, pos.y + line_h + 2.0f), true);
  draw->AddText(pos, color, text.c_str());
  draw->PopClipRect();
  if (clipped && max_w >= ellipsis_w) {
    draw->AddText(ImVec2(text_right, pos.y), color, "...");
  }
}

void DrawThemeCheckerboard(ImDrawList* draw, ImVec2 min_pt, ImVec2 max_pt,
                           float cell) {
  if (!draw || max_pt.x <= min_pt.x || max_pt.y <= min_pt.y) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float step = std::max(4.0f, cell);
  const ImU32 dark = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.background.WithAlpha(235.0f / 255.0f)));
  const ImU32 light = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.surface.WithAlpha(215.0f / 255.0f)));
  draw->AddRectFilled(min_pt, max_pt, dark);
  draw->PushClipRect(min_pt, max_pt, true);
  int row = 0;
  for (float y = min_pt.y; y < max_pt.y; y += step, ++row) {
    const int col = row & 1;
    for (float x = min_pt.x + (col ? step : 0.0f); x < max_pt.x;
         x += step * 2.0f) {
      draw->AddRectFilled(
          ImVec2(x, y),
          ImVec2(std::min(x + step, max_pt.x), std::min(y + step, max_pt.y)),
          light);
    }
  }
  draw->PopClipRect();
}

ImU32 ColorForPatternRole(const std::string& role, bool selected) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float alpha = selected ? 0.98f : 0.82f;
  if (role == "corner") {
    return ImGui::GetColorU32(
        static_cast<ImVec4>(theme.accent.WithAlpha(alpha)));
  }
  if (role == "edge") {
    return ImGui::GetColorU32(
        static_cast<ImVec4>(theme.success.WithAlpha(alpha)));
  }
  if (role == "transition") {
    return ImGui::GetColorU32(
        static_cast<ImVec4>(theme.warning.WithAlpha(alpha)));
  }
  if (role == "island" || role == "landmark") {
    return ImGui::GetColorU32(
        static_cast<ImVec4>(theme.selection_primary.WithAlpha(alpha)));
  }
  ImVec4 primary = gui::GetPrimaryVec4();
  primary.w = alpha;
  return ImGui::GetColorU32(primary);
}

// Per-editor transient widget state and persisted UI prefs so OverworldEditor's
// header stays untouched.
struct OverworldScratchUiState {
  bool edit_layout = false;
  bool show_preview_options = false;
  bool show_page_tools = false;
  bool show_view_options = false;
  OverworldScratchPrefs prefs;
  bool prefs_loaded = false;
  std::filesystem::path bound_scratch_path;
  bool was_initialized = false;

  uint64_t renaming_page_id = 0;
  bool focus_rename_input = false;
  bool open_rename_popup = false;
  std::array<char, 129> rename_buf{};

  bool raw_dump_selection_only = false;
  std::string status_notice;
  bool status_notice_is_error = false;
  std::chrono::steady_clock::time_point status_notice_time{};

  // Pattern & Tile16 label editor state
  bool show_labels = true;
  bool force_open_drawer = false;

  uint64_t synced_page_id = 0;
  uint64_t selected_pattern_id = 0;
  std::array<char, 128> pattern_name{};
  std::array<char, 129> region_name{};
  uint64_t pick_page = 0;
  uint64_t pick_revision = 0;
  int pick_map = -1;
  ImVec2 pick_origin{};
  float pick_scale = 0.0f;
  decltype(ScratchPage::tile_data) pick_tiles{};
  int pick_width = 0, pick_height = 0, pick_frame = -1;
  uint64_t region_page = 0;
  int region_x = 0, region_y = 0, region_width = 0, region_height = 0;
  std::vector<int> region_tiles;
  int pattern_role_idx = 0;
  std::array<char, 256> pattern_tags{};
  std::array<char, 512> pattern_notes{};

  int synced_tile_id = -1;
  std::array<char, 128> tile_name{};
  int tile_cat_idx = 0;
  std::array<char, 256> tile_tags{};
  std::array<char, 512> tile_notes{};
  std::array<char, 128> tile_filter{};

  std::array<char, 256> page_tags{};
  std::array<char, 512> page_notes{};

  std::string bound_project_dir;
  std::array<char, 512> export_path{};
  std::string export_status;
  bool export_status_is_error = false;

  // Scratch v2 search, category filter, and preview context controls
  std::array<char, 128> search_filter{};
  std::string selected_category;  // empty = All
  uint64_t synced_ctx_page_id = 0;
  std::array<char, 16> preview_map_buf{};
  std::array<char, 16> palette_override_buf{};
  std::array<char, 64> page_category_buf{};
  std::array<char, 64> page_biome_buf{};

  // Formation destination mode (Pattern Book): explicit single destination,
  // donor preview stays locked to the donor screen.
  bool formation_dest_mode = false;
  int formation_dest_choice = 0;  // 0 = current map, 1.. = Sea Zora screens
  int formation_generation = 0;
  int formation_cached_generation = -1;
  uint64_t formation_cached_pattern = 0;
  int formation_cached_source = -2;
  int formation_cached_dest = -2;
  std::vector<int> formation_cached_tiles;
  std::optional<formation::Check> formation_check;
  // Last always-visible fit verdict (also sizes the footer next frame).
  std::string formation_fit_line;
  bool formation_fit_ok = false;
  // Which page/pattern the active quick-stamp brush came from (stale guard).
  bool use_destination = true;
  StampArmOwner stamp_owner;
  zelda3::TileBrush stamp_brush;
  uint64_t stamp_selection_id = 0;
  void RememberStamp(const OverworldEditor& editor, uint64_t page,
                     uint64_t pattern, const zelda3::TileBrush& brush,
                     int checked_source = -1) {
    const auto* paint = editor.tile_painting();
    stamp_selection_id = paint ? paint->selection_id() : 0;
    if (stamp_selection_id == 0) {
      stamp_owner.Clear();
      stamp_brush = {};
      return;
    }
    stamp_owner.Arm(page, pattern, checked_source);
    stamp_brush = brush;
  }
  bool OwnsSelection(const OverworldEditor& editor) const {
    const auto* paint = editor.tile_painting();
    return stamp_owner.armed() && paint && stamp_selection_id != 0 &&
           stamp_selection_id == paint->selection_id();
  }
  void ReviewStamp(OverworldEditor& editor, const zelda3::ScratchPage* page,
                   bool& selecting, bool painting) {
    if (!stamp_owner.armed())
      return;
    using Action = StampArmOwner::Action;
    const auto decision = stamp_owner.Review(
        page, stamp_brush,
        OwnsSelection(editor) ? editor.selection_brush() : nullptr,
        editor.verified_formation_active());
    if (decision == Action::kKeep)
      return;
    if (decision == Action::kDisarm) {
      editor.ClearSelectionBrush();
      if (painting)
        editor.SetEditingMode(EditingMode::MOUSE);
      selecting = false;
    }
    stamp_owner.Clear();
    stamp_brush = {};
    formation_check.reset();
    formation_fit_line.clear();
    formation_fit_ok = false;
  }
  bool MatchesStamp(const zelda3::TileBrush* brush) const {
    return brush != nullptr && brush->width == stamp_brush.width &&
           brush->height == stamp_brush.height &&
           brush->tile_ids == stamp_brush.tile_ids;
  }

  // Cached non-destructive OverworldMap copy for pages with palette/GFX
  // overrides so 60 FPS ImGui frames never rebuild 4,096 Tile16s every frame.
  struct CachedOverridePreview {
    int render_map_id = -1;
    uint64_t base_bitmap_serial = 0;
    std::optional<int> palette_override;
    std::map<int, int> gfx_slot_overrides;
    bool all_gfx_loaded = false;
    size_t tiles16_size = 0;
    uint64_t source_data_hash = 0;
    std::optional<zelda3::OverworldMap> map;
  } override_cache;
};

std::unordered_map<const OverworldEditor*, OverworldScratchUiState>&
ScratchUiStateMap() {
  static std::unordered_map<const OverworldEditor*, OverworldScratchUiState>
      states;
  return states;
}

OverworldScratchUiState& ScratchUiStateFor(const OverworldEditor* editor) {
  return ScratchUiStateMap()[editor];
}

void LoadPrefsIntoState(OverworldScratchUiState& ui,
                        const std::filesystem::path& scratch_path) {
  ui.bound_scratch_path = scratch_path;
  ui.prefs_loaded = true;
  const auto prefs_path =
      OverworldScratchPrefs::PrefsPathForScratchFile(scratch_path);
  if (prefs_path.empty()) {
    return;
  }
  auto loaded = OverworldScratchPrefs::Load(prefs_path);
  if (loaded.ok()) {
    ui.prefs = *loaded;
  }
}

void PersistPrefsIfBound(const OverworldScratchUiState& ui,
                         const std::filesystem::path& scratch_path) {
  const auto prefs_path =
      OverworldScratchPrefs::PrefsPathForScratchFile(scratch_path);
  if (!prefs_path.empty()) {
    (void)ui.prefs.Save(prefs_path);
  }
}

absl::StatusOr<std::filesystem::path> GetScratchPadPath() {
  ASSIGN_OR_RETURN(auto config_dir, util::PlatformPaths::GetConfigDirectory());
  return config_dir / "ScratchPad.dat";
}

// DrawBitmap offsets are screen pixels; scrolling is already in screen space.
ImVec2 ScratchMousePosition(const gui::Canvas& canvas) {
  const float scale = std::max(0.01f, canvas.GetGlobalScale());
  const auto mouse = ImGui::GetIO().MousePos;
  const auto origin = canvas.zero_point();
  const auto scroll = canvas.scrolling();
  return ImVec2((mouse.x - origin.x - scroll.x - 2.0f) / scale,
                (mouse.y - origin.y - scroll.y - 2.0f) / scale);
}

bool PalettesExactlyMatch(const gfx::SnesPalette& a,
                          const gfx::SnesPalette& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].snes() != b[i].snes() ||
        a[i].is_transparent() != b[i].is_transparent()) {
      return false;
    }
  }
  return true;
}

const gfx::SnesPalette& ResolveActiveScratchPalette(
    const zelda3::OverworldMap* active_map, const gfx::Tilemap& atlas) {
  if (active_map != nullptr && active_map->is_built() &&
      !active_map->current_palette().empty()) {
    return active_map->current_palette();
  }
  return atlas.atlas.palette();
}

std::vector<uint8_t> ExtractActiveMapTile16Pixels(
    const zelda3::OverworldMap* active_map, gfx::Tilemap& atlas, int tile_id) {
  if (active_map != nullptr && active_map->is_built() &&
      !active_map->current_tile16_blockset().empty()) {
    auto pixels = Tile16PixelsFromBlockset(
        active_map->current_tile16_blockset(), tile_id);
    if (pixels.size() == 16 * 16) {
      return pixels;
    }
  }
  return gfx::GetTilemapData(atlas, tile_id);
}

bool ScratchContainsCaseInsensitive(absl::string_view haystack,
                                    absl::string_view needle) {
  if (needle.empty()) {
    return true;
  }
  const std::string h = absl::AsciiStrToLower(haystack);
  const std::string n = absl::AsciiStrToLower(needle);
  return h.find(n) != std::string::npos;
}

std::optional<int> ParseHexByteInput(const char* raw, int min_val,
                                     int max_val) {
  std::string s = std::string(absl::StripAsciiWhitespace(raw ? raw : ""));
  if (s.empty() || s == "-") {
    return std::nullopt;
  }
  if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    s = s.substr(2);
  } else if (s[0] == '$') {
    s = s.substr(1);
  }
  if (s.empty()) {
    return std::nullopt;
  }
  try {
    size_t used = 0;
    const long long val = std::stoll(s, &used, 16);
    if (used != s.size() || val < min_val || val > max_val) {
      return std::nullopt;
    }
    return static_cast<int>(val);
  } catch (...) {
    return std::nullopt;
  }
}

const zelda3::OverworldMap* ResolveScratchPreviewMap(
    const ScratchPage& page, zelda3::Overworld& overworld, int current_map,
    bool is_project_terrain_map, bool all_gfx_loaded,
    OverworldScratchUiState::CachedOverridePreview* cache,
    int* out_render_map_id) {
  const int render_map_id = page.EffectivePreviewMap(current_map);
  if (out_render_map_id != nullptr) {
    *out_render_map_id = render_map_id;
  }
  if (!overworld.is_loaded() || render_map_id < 0 ||
      render_map_id >= overworld.materialized_map_count() ||
      (render_map_id == current_map && is_project_terrain_map)) {
    return nullptr;
  }
  const zelda3::OverworldMap* base_map = overworld.overworld_map(render_map_id);
  if (base_map != nullptr && !base_map->is_built() && all_gfx_loaded) {
    (void)overworld.EnsureMapBuilt(render_map_id);
    base_map = overworld.overworld_map(render_map_id);
  }
  if (base_map == nullptr || !page.HasPreviewOverrides() || cache == nullptr) {
    return base_map;
  }

  const auto map_defs = overworld.Tiles16ForMap(render_map_id);
  const size_t tiles16_size = map_defs.size();
  // Hash sheet revisions for all 8 slots + page-referenced Tile16 definitions
  // so live GFX/Tile16 edits immediately invalidate the override cache.
  uint64_t source_hash = 1469598103934665603ULL;
  const auto mix = [&source_hash](uint64_t v) {
    source_hash = (source_hash ^ v) * 1099511628211ULL;
  };
  if (const auto* gd = base_map->game_data(); gd != nullptr) {
    for (int s = 0; s < 8; ++s) {
      auto it = page.gfx_slot_overrides.find(s);
      const uint16_t sheet =
          it != page.gfx_slot_overrides.end()
              ? static_cast<uint16_t>(it->second)
              : static_cast<uint16_t>(base_map->static_graphics(s));
      mix(sheet);
      mix(gd->GraphicsSheetRevision(sheet));
    }
  }
  if (page.in_use && !map_defs.empty()) {
    std::set<int> used_ids;
    for (int y = 0; y < page.height; ++y) {
      for (int x = 0; x < page.width; ++x) {
        const int tid = page.tile_data[x][y];
        if (!TileBrush::IsTransparent(tid) && tid >= 0 &&
            static_cast<size_t>(tid) < map_defs.size()) {
          used_ids.insert(tid);
        }
      }
    }
    for (int tid : used_ids) {
      mix(static_cast<uint64_t>(tid));
      for (const auto& q : map_defs[tid].tiles_info) {
        mix(static_cast<uint64_t>(q.id_) |
            (static_cast<uint64_t>(q.palette_) << 12) |
            (q.horizontal_mirror_ ? (1ULL << 16) : 0ULL) |
            (q.vertical_mirror_ ? (1ULL << 17) : 0ULL) |
            (q.over_ ? (1ULL << 18) : 0ULL));
      }
    }
  }

  const bool cache_hit =
      cache->map.has_value() && cache->render_map_id == render_map_id &&
      cache->base_bitmap_serial == base_map->bitmap_serial() &&
      cache->palette_override == page.palette_override &&
      cache->gfx_slot_overrides == page.gfx_slot_overrides &&
      cache->all_gfx_loaded == all_gfx_loaded &&
      cache->tiles16_size == tiles16_size &&
      cache->source_data_hash == source_hash;
  if (cache_hit) {
    return &(*cache->map);
  }

  // Materialize effective area render properties before clearing parent
  // inheritance so child screens ($0C/$13/$14/$85/$87) keep parent palette/GFX.
  auto& override_map = cache->map.emplace(*base_map);
  const auto props = override_map.area_render_properties();
  override_map.set_main_palette(props.main_palette);
  override_map.set_animated_gfx(props.animated_gfx);
  override_map.set_subscreen_overlay(props.subscreen_overlay);
  override_map.set_area_specific_bg_color(props.area_specific_bg_color);
  override_map.set_native_appearance_flags(props.appearance_flags);
  override_map.set_native_appearance_bg_palette(props.appearance_bg_palette);
  for (int s = 0; s < 8; ++s) {
    override_map.set_custom_tileset(s, props.custom_gfx_ids[s]);
  }
  override_map.ClearInheritedAreaProperties();
  if (page.palette_override.has_value()) {
    override_map.set_area_palette(static_cast<uint8_t>(*page.palette_override));
  }
  for (const auto& [slot, sheet] : page.gfx_slot_overrides) {
    if (slot >= 0 && slot < 8) {
      override_map.set_custom_tileset(slot, static_cast<uint8_t>(sheet));
    }
  }
  override_map.LoadAreaGraphics();
  for (const auto& [slot, sheet] : page.gfx_slot_overrides) {
    if (slot >= 0 && slot < 8) {
      *override_map.mutable_static_graphics(slot) = static_cast<uint8_t>(sheet);
    }
  }
  (void)override_map.LoadPalette();
  if (all_gfx_loaded && tiles16_size > 0) {
    auto mutable_defs = map_defs;
    (void)override_map.BuildTileset();
    (void)override_map.BuildTiles16Gfx(mutable_defs,
                                       static_cast<int>(mutable_defs.size()));
  }
  cache->render_map_id = render_map_id;
  cache->base_bitmap_serial = base_map->bitmap_serial();
  cache->palette_override = page.palette_override;
  cache->gfx_slot_overrides = page.gfx_slot_overrides;
  cache->all_gfx_loaded = all_gfx_loaded;
  cache->tiles16_size = tiles16_size;
  cache->source_data_hash = source_hash;
  return &override_map;
}

uint64_t ScratchPreviewRevision(const ScratchPage& page, gfx::Tilemap& atlas,
                                const zelda3::OverworldMap* active_map,
                                int render_map_id, bool map_blockset_loaded,
                                bool all_gfx_loaded) {
  uint64_t hash = 1469598103934665603ULL;
  const auto add = [&hash](uint64_t value) {
    hash = (hash ^ value) * 1099511628211ULL;
  };
  add(map_blockset_loaded ? 1ULL : 0ULL);
  add(all_gfx_loaded ? 1ULL : 0ULL);
  add(static_cast<uint64_t>(render_map_id + 1));
  add(static_cast<uint64_t>(page.source_map + 1));
  add(page.lock_preview_map ? 1ULL : 0ULL);
  add(page.palette_override.has_value()
          ? static_cast<uint64_t>(*page.palette_override + 1)
          : 0ULL);
  for (const auto& [slot, sheet] : page.gfx_slot_overrides) {
    add(static_cast<uint64_t>(slot * 256 + sheet + 1));
  }
  add(active_map != nullptr ? active_map->bitmap_serial() : 0ULL);
  add(active_map != nullptr && active_map->is_built() ? 1ULL : 0ULL);
  add(static_cast<uint64_t>(page.width));
  add(static_cast<uint64_t>(page.height));
  add(page.in_use ? 1ULL : 0ULL);
  add(static_cast<uint64_t>(atlas.atlas.width()));
  add(static_cast<uint64_t>(atlas.atlas.height()));

  const auto& palette = ResolveActiveScratchPalette(active_map, atlas);
  add(static_cast<uint64_t>(palette.size()));
  for (size_t i = 0; i < palette.size(); ++i) {
    add(palette[i].snes());
    add(palette[i].is_transparent() ? 1ULL : 0ULL);
  }
  if (map_blockset_loaded && page.in_use) {
    std::set<int> ids;
    for (int y = 0; y < page.height; ++y) {
      for (int x = 0; x < page.width; ++x) {
        const int tid = page.tile_data[x][y];
        if (!TileBrush::IsTransparent(tid)) {
          ids.insert(tid);
        }
      }
    }
    for (const int id : ids) {
      add(static_cast<uint64_t>(id));
      for (const auto pixel :
           ExtractActiveMapTile16Pixels(active_map, atlas, id)) {
        add(pixel);
      }
    }
  }
  return hash;
}

class ScratchWorkspaceUndoAction final : public UndoAction {
 public:
  using Apply = std::function<absl::Status(const ScratchWorkspaceState&)>;
  ScratchWorkspaceUndoAction(ScratchWorkspaceState before,
                             ScratchWorkspaceState after, Apply apply,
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
           (before_.pages.size() + after_.pages.size()) * sizeof(ScratchPage);
  }

 private:
  ScratchWorkspaceState before_;
  ScratchWorkspaceState after_;
  Apply apply_;
  std::string description_;
};

}  // namespace

float OverworldScratchPrefs::ClampPageListWidth(float width) {
  if (!std::isfinite(width)) {
    return kDefaultScratchPageListWidth;
  }
  return std::clamp(width, kMinScratchPageListWidth, kMaxScratchPageListWidth);
}

float OverworldScratchPrefs::ClampZoomScale(float scale) {
  if (!std::isfinite(scale)) {
    return 2.0f;
  }
  return std::clamp(scale, kMinScratchZoomScale, kMaxScratchZoomScale);
}

std::filesystem::path OverworldScratchPrefs::PrefsPathForScratchFile(
    const std::filesystem::path& scratch_path) {
  if (scratch_path.empty()) {
    return {};
  }
  return scratch_path.parent_path() / "overworld_scratch_prefs.json";
}

std::string OverworldScratchPrefs::ToJsonString() const {
  nlohmann::json doc;
  doc["version"] = kCurrentVersion;
  doc["page_list_width"] = ClampPageListWidth(page_list_width);
  doc["zoom_mode"] = static_cast<int>(zoom_mode);
  doc["custom_zoom"] = ClampZoomScale(custom_zoom);
  doc["show_tile16_grid"] = show_tile16_grid;
  doc["show_tile8_grid"] = show_tile8_grid;
  doc["details_open"] = details_open;
  return doc.dump(2) + "\n";
}

absl::StatusOr<OverworldScratchPrefs> OverworldScratchPrefs::FromJsonString(
    absl::string_view contents) {
  const auto doc =
      nlohmann::json::parse(contents.begin(), contents.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (doc.is_discarded() || !doc.is_object()) {
    return absl::InvalidArgumentError(
        "Overworld scratch prefs must be a JSON object");
  }
  OverworldScratchPrefs prefs;
  if (const auto it = doc.find("version"); it != doc.end()) {
    if (!it->is_number_integer() || it->get<int>() != kCurrentVersion) {
      return absl::InvalidArgumentError(
          "Unsupported overworld scratch prefs version");
    }
  }
  if (const auto it = doc.find("page_list_width");
      it != doc.end() && it->is_number()) {
    prefs.page_list_width = ClampPageListWidth(it->get<float>());
  }
  if (const auto it = doc.find("zoom_mode");
      it != doc.end() && it->is_number_integer()) {
    const int raw_mode = it->get<int>();
    if (raw_mode >= static_cast<int>(OverworldScratchZoomMode::kFit) &&
        raw_mode <= static_cast<int>(OverworldScratchZoomMode::kCustom)) {
      prefs.zoom_mode = static_cast<OverworldScratchZoomMode>(raw_mode);
    }
  }
  if (const auto it = doc.find("custom_zoom");
      it != doc.end() && it->is_number()) {
    prefs.custom_zoom = ClampZoomScale(it->get<float>());
  }
  if (const auto it = doc.find("show_tile16_grid");
      it != doc.end() && it->is_boolean()) {
    prefs.show_tile16_grid = it->get<bool>();
  }
  if (const auto it = doc.find("show_tile8_grid");
      it != doc.end() && it->is_boolean()) {
    prefs.show_tile8_grid = it->get<bool>();
  }
  if (const auto it = doc.find("details_open");
      it != doc.end() && it->is_boolean()) {
    prefs.details_open = it->get<bool>();
  }
  return prefs;
}

absl::Status OverworldScratchPrefs::Save(
    const std::filesystem::path& path) const {
  if (path.empty()) {
    return absl::FailedPreconditionError("Empty scratch prefs path");
  }
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return absl::InternalError(
          absl::StrFormat("Failed creating scratch prefs directory %s: %s",
                          path.parent_path().string(), ec.message()));
    }
  }
  const std::string payload = ToJsonString();
#ifndef __EMSCRIPTEN__
  const bool exists = std::filesystem::exists(path, ec);
  return project::WriteProjectFileAtomically(path.string(), payload, exists);
#else
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << payload;
  output.flush();
  return output.good()
             ? absl::OkStatus()
             : absl::InternalError("Cannot save overworld scratch prefs");
#endif
}

absl::StatusOr<OverworldScratchPrefs> OverworldScratchPrefs::Load(
    const std::filesystem::path& path) {
  if (path.empty()) {
    return absl::FailedPreconditionError("Empty scratch prefs path");
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return absl::NotFoundError("Overworld scratch prefs file not found");
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::PermissionDeniedError("Cannot open overworld scratch prefs");
  }
  std::string contents((std::istreambuf_iterator<char>(input)), {});
  if (input.bad()) {
    return absl::InternalError("Failed reading overworld scratch prefs");
  }
  return FromJsonString(contents);
}

float ResolveScratchZoomScale(OverworldScratchZoomMode mode, float custom_scale,
                              float avail_w, float avail_h, int page_width,
                              int page_height) {
  switch (mode) {
    case OverworldScratchZoomMode::k1x:
      return 1.0f;
    case OverworldScratchZoomMode::k2x:
      return 2.0f;
    case OverworldScratchZoomMode::k3x:
      return 3.0f;
    case OverworldScratchZoomMode::k4x:
      return 4.0f;
    case OverworldScratchZoomMode::kCustom:
      return OverworldScratchPrefs::ClampZoomScale(custom_scale);
    case OverworldScratchZoomMode::kFit:
    default: {
      const float bmp_w = static_cast<float>(std::max(1, page_width) * 16);
      const float bmp_h = static_cast<float>(std::max(1, page_height) * 16);
      const float fit_w = std::max(32.0f, avail_w - 16.0f);
      const float fit_h = std::max(32.0f, avail_h - 16.0f);
      return std::clamp(std::min(fit_w / bmp_w, fit_h / bmp_h),
                        kMinScratchZoomScale, kMaxScratchZoomScale);
    }
  }
}

float StepScratchZoom(float current_scale, float wheel_delta,
                      OverworldScratchZoomMode* out_mode) {
  constexpr std::array<float, 4> kSteps = {1.0f, 2.0f, 3.0f, 4.0f};
  constexpr std::array<OverworldScratchZoomMode, 4> kStepModes = {
      OverworldScratchZoomMode::k1x, OverworldScratchZoomMode::k2x,
      OverworldScratchZoomMode::k3x, OverworldScratchZoomMode::k4x};

  int nearest = 0;
  float best_diff = std::fabs(current_scale - kSteps[0]);
  for (size_t i = 1; i < kSteps.size(); ++i) {
    const float diff = std::fabs(current_scale - kSteps[i]);
    if (diff < best_diff) {
      best_diff = diff;
      nearest = static_cast<int>(i);
    }
  }
  const int dir = wheel_delta > 0.0f ? 1 : (wheel_delta < 0.0f ? -1 : 0);
  const int next =
      std::clamp(nearest + dir, 0, static_cast<int>(kSteps.size()) - 1);
  if (out_mode != nullptr) {
    *out_mode = kStepModes[next];
  }
  return kSteps[next];
}

int StepScratchPageIndex(int current_idx, int page_count, int delta) {
  if (page_count <= 0) {
    return 0;
  }
  return std::clamp(current_idx + delta, 0, page_count - 1);
}

int CountPopulatedScratchSlots(const ScratchPage& page) {
  if (!page.in_use) {
    return 0;
  }
  const int w = std::clamp(page.width, 1, 32);
  const int h = std::clamp(page.height, 1, 32);
  int count = 0;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const int tid = page.tile_data[x][y];
      if (!TileBrush::IsTransparent(tid) && tid != 0) {
        ++count;
      }
    }
  }
  return count;
}

std::string FormatScratchPageSlotSummary(const ScratchPage& page) {
  const int w = std::clamp(page.width, 1, 32);
  const int h = std::clamp(page.height, 1, 32);
  const int total = w * h;
  const int populated = CountPopulatedScratchSlots(page);
  if (!page.in_use && populated == 0) {
    return absl::StrFormat("%dx%d · empty", w, h);
  }
  return absl::StrFormat("%dx%d · %d/%d", w, h, populated, total);
}

TileBrush BuildScratchBrushFromRect(const ScratchPage& page, int min_x,
                                    int min_y, int max_x, int max_y) {
  const int w_bound = std::clamp(page.width, 1, 32);
  const int h_bound = std::clamp(page.height, 1, 32);
  const int x0 = std::clamp(std::min(min_x, max_x), 0, w_bound - 1);
  const int x1 = std::clamp(std::max(min_x, max_x), 0, w_bound - 1);
  const int y0 = std::clamp(std::min(min_y, max_y), 0, h_bound - 1);
  const int y1 = std::clamp(std::max(min_y, max_y), 0, h_bound - 1);
  TileBrush brush;
  brush.width = x1 - x0 + 1;
  brush.height = y1 - y0 + 1;
  brush.tile_ids.reserve(static_cast<size_t>(brush.width) * brush.height);
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      brush.tile_ids.push_back(page.tile_data[x][y]);
    }
  }
  return brush;
}

std::string FormatScratchRawTileIdsDump(const ScratchPage& page,
                                        bool selection_only, int min_x,
                                        int min_y, int max_x, int max_y) {
  const int w_bound = std::clamp(page.width, 1, 32);
  const int h_bound = std::clamp(page.height, 1, 32);
  int x0 = 0;
  int y0 = 0;
  int x1 = w_bound - 1;
  int y1 = h_bound - 1;
  if (selection_only && min_x >= 0 && min_y >= 0 && max_x >= 0 && max_y >= 0) {
    x0 = std::clamp(std::min(min_x, max_x), 0, w_bound - 1);
    x1 = std::clamp(std::max(min_x, max_x), 0, w_bound - 1);
    y0 = std::clamp(std::min(min_y, max_y), 0, h_bound - 1);
    y1 = std::clamp(std::max(min_y, max_y), 0, h_bound - 1);
  }
  std::ostringstream out;
  for (int y = y0; y <= y1; ++y) {
    if (y > y0) {
      out << '\n';
    }
    for (int x = x0; x <= x1; ++x) {
      if (x > x0) {
        out << ' ';
      }
      if (TileBrush::IsTransparent(page.tile_data[x][y])) {
        out << "----";
      } else {
        out << absl::StrFormat("$%03X", page.tile_data[x][y]);
      }
    }
  }
  return out.str();
}

OverworldScratchPrefs GetOverworldScratchPrefsForTesting(
    const OverworldEditor* editor) {
  return ScratchUiStateFor(editor).prefs;
}

void SetOverworldScratchPrefsForTesting(const OverworldEditor* editor,
                                        const OverworldScratchPrefs& prefs) {
  auto& ui = ScratchUiStateFor(editor);
  ui.prefs = prefs;
  ui.prefs.page_list_width =
      OverworldScratchPrefs::ClampPageListWidth(prefs.page_list_width);
  ui.prefs.custom_zoom =
      OverworldScratchPrefs::ClampZoomScale(prefs.custom_zoom);
  ui.prefs_loaded = true;
}

void ClearOverworldScratchUiState(const OverworldEditor* editor) {
  ScratchUiStateMap().erase(editor);
}

absl::Status OverworldEditor::LoadScratchPad() {
  if (scratch_initialized_) {
    return RebuildScratchBitmapFromTileData();
  }
  std::filesystem::path target_path;
  bool using_project_path = false;
  if (dependencies_.project != nullptr) {
    const std::string proj_scratch =
        dependencies_.project->OverworldScratchPath();
    if (!proj_scratch.empty()) {
      target_path = proj_scratch;
      using_project_path = true;
    }
  }
  if (!using_project_path) {
    const auto path = GetScratchPadPath();
    if (!path.ok()) {
      scratch_load_status_ = path.status();
      return scratch_load_status_;
    }
    target_path = *path;
  }

  std::error_code exists_ec;
  const bool target_exists =
      std::filesystem::exists(target_path, exists_ec) && !exists_ec;
  if (using_project_path && !target_exists) {
    // First-time migration: preserve existing .workspace/yaze/ScratchPad.dat
    // pages when a project-tracked scratch_sets.json does not exist yet.
    const auto legacy_path = GetScratchPadPath();
    std::error_code legacy_ec;
    if (legacy_path.ok() && std::filesystem::exists(*legacy_path, legacy_ec) &&
        !legacy_ec) {
      const auto legacy_status = scratch_workspace_.Load(*legacy_path);
      if (legacy_status.ok()) {
        scratch_workspace_.MarkLoadedAsNew();
        scratch_load_status_ = absl::OkStatus();
      } else {
        scratch_load_status_ = scratch_workspace_.Load(target_path);
      }
    } else {
      scratch_load_status_ = scratch_workspace_.Load(target_path);
    }
  } else {
    scratch_load_status_ = scratch_workspace_.Load(target_path);
  }
  if (!scratch_load_status_.ok()) {
    return scratch_load_status_;
  }
  scratch_initialized_ = true;
  scratch_path_ = target_path;
  scratch_save_status_ = absl::OkStatus();
  scratch_space_dirty_ = false;
  scratch_edit_before_.reset();

  auto& ui = ScratchUiStateFor(this);
  ui.ReviewStamp(*this, nullptr, scratch_select_active_,
                 current_mode != EditingMode::MOUSE);
  ui = OverworldScratchUiState{};
  ui.was_initialized = true;
  LoadPrefsIntoState(ui, scratch_path_);
  return RebuildScratchBitmapFromTileData();
}

absl::Status OverworldEditor::SaveScratchPad() {
  if (scratch_path_.empty()) {
    return absl::FailedPreconditionError("Scratch workspace is not loaded");
  }
  return scratch_workspace_.Save(scratch_path_);
}

absl::Status OverworldEditor::FlushScratchPadIfDirty() {
  if (!scratch_space_dirty_) {
    return absl::OkStatus();
  }
  scratch_save_status_ = SaveScratchPad();
  RETURN_IF_ERROR(scratch_save_status_);
  scratch_space_dirty_ = false;
  return absl::OkStatus();
}

void OverworldEditor::MarkScratchSpaceDirty() {
  scratch_space_dirty_ = true;
  scratch_save_status_ = absl::OkStatus();
}

void OverworldEditor::BeginScratchEdit() {
  if (!scratch_edit_before_) {
    FinalizePaintOperation();
    scratch_edit_before_ = scratch_workspace_.state();
  }
}

void OverworldEditor::FinishScratchEdit(const std::string& description) {
  scratch_paint_gesture_owned_ = false;
  if (!scratch_edit_before_) {
    return;
  }
  if (!(*scratch_edit_before_ == scratch_workspace_.state())) {
    ScratchUiStateFor(this).ReviewStamp(*this, &scratch_workspace_.current(),
                                        scratch_select_active_,
                                        current_mode != EditingMode::MOUSE);
    MarkScratchSpaceDirty();
    undo_manager_.Push(std::make_unique<ScratchWorkspaceUndoAction>(
        std::move(*scratch_edit_before_), scratch_workspace_.state(),
        [this](const ScratchWorkspaceState& state) {
          return RestoreScratchState(state);
        },
        description));
  }
  scratch_edit_before_.reset();
}

absl::Status OverworldEditor::RestoreScratchState(
    const ScratchWorkspaceState& state) {
  scratch_workspace_.Restore(state);
  MarkScratchSpaceDirty();
  RETURN_IF_ERROR(RebuildScratchBitmapFromTileData());
  // Keep the Undo operation usable after a save failure; dirty state protects
  // the recoverable snapshot and normal Save retries persistence.
  (void)FlushScratchPadIfDirty();
  return absl::OkStatus();
}

absl::Status OverworldEditor::RebuildScratchBitmapFromTileData() {
  const auto& page = scratch_workspace_.current();
  const int width = page.width * 16;
  const int height = page.height * 16;

  auto& ui = ScratchUiStateFor(this);
  ui.ReviewStamp(*this, &page, scratch_select_active_,
                 current_mode != EditingMode::MOUSE);
  int render_map_id = current_map_;
  const zelda3::OverworldMap* preview_map = ResolveScratchPreviewMap(
      page, overworld_, current_map_, IsProjectTerrainMap(current_map_),
      all_gfx_loaded_, &ui.override_cache, &render_map_id);

  // Only sync OverworldEditor's shared current_map_ blockset when previewing
  // the active map directly (never mutate current_map_ when locked to another
  // map or applying page-level palette/slot overrides).
  if (render_map_id == current_map_ && !page.HasPreviewOverrides() &&
      all_gfx_loaded_ && map_blockset_loaded_ && preview_map != nullptr &&
      preview_map->is_built() && !preview_map->current_palette().empty() &&
      !PalettesExactlyMatch(tile16_blockset_.atlas.palette(),
                            preview_map->current_palette())) {
    if (map_refresh_ != nullptr) {
      (void)RefreshTile16Blockset();
      preview_map = overworld_.overworld_map(current_map_);
    } else if (tile16_blockset_.atlas.is_active()) {
      if (!preview_map->current_tile16_blockset().empty() &&
          preview_map->current_tile16_blockset().size() ==
              tile16_blockset_.atlas.vector().size()) {
        gfx::UpdateTilemap(renderer_, tile16_blockset_,
                           preview_map->current_tile16_blockset());
      }
      tile16_blockset_.atlas.SetPalette(preview_map->current_palette());
      gfx::Arena::Get().QueueTextureCommand(
          tile16_blockset_.atlas.texture()
              ? gfx::Arena::TextureCommandType::UPDATE
              : gfx::Arena::TextureCommandType::CREATE,
          &tile16_blockset_.atlas);
    }
  }

  std::vector<uint8_t> pixels(static_cast<size_t>(width) * height, 0);
  if (map_blockset_loaded_ && page.in_use) {
    for (int ty = 0; ty < page.height; ++ty) {
      for (int tx = 0; tx < page.width; ++tx) {
        const int tid = page.tile_data[tx][ty];
        if (TileBrush::IsTransparent(tid)) {
          continue;
        }
        const auto tile =
            ExtractActiveMapTile16Pixels(preview_map, tile16_blockset_, tid);
        if (tile.size() != 16 * 16) {
          continue;
        }
        for (int y = 0; y < 16; ++y) {
          for (int x = 0; x < 16; ++x) {
            pixels[(ty * 16 + y) * width + tx * 16 + x] = tile[y * 16 + x];
          }
        }
      }
    }
  }

  const auto& active_palette =
      ResolveActiveScratchPalette(preview_map, tile16_blockset_);
  const bool same_dimensions =
      scratch_bitmap_.is_active() && scratch_bitmap_.width() == width &&
      scratch_bitmap_.height() == height && scratch_bitmap_.depth() == 8;
  if (same_dimensions) {
    scratch_bitmap_.set_data(pixels);
    scratch_bitmap_.SetPalette(active_palette);
    if (all_gfx_loaded_) {
      gfx::Arena::Get().QueueTextureCommand(
          scratch_bitmap_.texture() ? gfx::Arena::TextureCommandType::UPDATE
                                    : gfx::Arena::TextureCommandType::CREATE,
          &scratch_bitmap_);
    }
  } else {
    if (scratch_bitmap_.is_active()) {
      gfx::Arena::Get().RetireBitmap(scratch_bitmap_);
    }
    scratch_bitmap_.Create(width, height, 8, pixels);
    scratch_bitmap_.SetPalette(active_palette);
    if (all_gfx_loaded_) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, &scratch_bitmap_);
    }
  }

  scratch_preview_map_ = render_map_id;
  scratch_preview_revision_ =
      ScratchPreviewRevision(page, tile16_blockset_, preview_map, render_map_id,
                             map_blockset_loaded_, all_gfx_loaded_);
  return absl::OkStatus();
}

absl::Status OverworldEditor::DrawScratchSpace() {
  using namespace ImGui;
  gui::AutoWidgetScope scratch_scope("Overworld/Scratch");
  if (is_lyra_preview()) {
    TextDisabled("%s", tr("Read-only preview: scratch editing unavailable"));
    return absl::OkStatus();
  }
  const bool had_plan = PlanningArt() || ScratchTerrainPausedPlan();
  if (ScratchTerrainPausedPlan())
    TextDisabled("Terrain active · Plan Art paused");
  else if (PlanningArt() && selection_brush())
    TextDisabled("Plan Art active · Terrain brush paused");
  if (had_plan)
    DrawScratchPlan(PlanUi::kScratch);
  if (DrawScratchCatalog())
    return absl::OkStatus();
  const bool blocked = ScratchTerrainBlocked();
  if (blocked)
    TextWrapped(
        "Finish the Plan Art gesture or review to use terrain brushes.");
  gui::DisabledScope terrain_controls(blocked);
  if (!scratch_load_status_.ok()) {
    TextWrapped("Scratch workspace retained on disk: %s",
                std::string(scratch_load_status_.message()).c_str());
    if (Button(tr("Retry loading scratch workspace"))) {
      return LoadScratchPad();
    }
    return absl::OkStatus();
  }

  auto& ui = ScratchUiStateFor(this);
  if ((ui.was_initialized && !scratch_initialized_) ||
      ui.bound_scratch_path != scratch_path_) {
    ui = OverworldScratchUiState{};
    ui.was_initialized = scratch_initialized_;
    LoadPrefsIntoState(ui, scratch_path_);
  } else if (!ui.prefs_loaded) {
    LoadPrefsIntoState(ui, scratch_path_);
  }
  ui.was_initialized = scratch_initialized_;

  const auto report = [this, &ui](absl::Status status,
                                  const char* success_msg = nullptr) {
    scratch_action_status_ = status;
    if (status.ok()) {
      if (success_msg && *success_msg) {
        ui.status_notice = success_msg;
        ui.status_notice_is_error = false;
        ui.status_notice_time = std::chrono::steady_clock::now();
      }
    } else {
      ui.status_notice = std::string(status.message());
      ui.status_notice_is_error = true;
      ui.status_notice_time = std::chrono::steady_clock::now();
    }
  };

  // Escape cancels inline rename or clears active scratch selection/brush.
  if ((scratch_selecting_ ||
       IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) &&
      IsKeyPressed(ImGuiKey_Escape)) {
    scratch_selecting_ = false;
    ui.region_page = 0;
    if (ui.renaming_page_id != 0) {
      ui.renaming_page_id = 0;
      ui.focus_rename_input = false;
    } else if (scratch_select_active_ || selection_brush() != nullptr) {
      scratch_select_active_ = false;
      ClearSelectionBrush();
      ui.stamp_owner.Clear();
      ui.stamp_brush = {};
    }
  }

  const auto& pages = scratch_workspace_.state().pages;
  // Resolve the active page dynamically rather than caching a reference into
  // `pages`: AddPage, DeletePage, Capture, and ImportPatternBook can reallocate
  // or erase elements of `pages` mid-frame.
  const auto current_page = [&]() -> const ScratchPage& {
    return scratch_workspace_.current();
  };
  const auto draw_destination_mode = [&](bool picker = false) {
    if (!ScratchFamily(current_page()))
      return;
    // Check fit temporarily selects without arming. Preserve the user's
    // normal click preference for both the strip and the compact picker.
    bool matching = ui.use_destination && (picker || !ui.formation_dest_mode);
    if (Checkbox("Match destination", &matching)) {
      ui.use_destination = matching;
      if (ui.OwnsSelection(*this)) {
        ClearSelectionBrush();
        SetEditingMode(EditingMode::MOUSE);
        ui.stamp_owner.Clear();
        ui.stamp_brush = {};
      }
      ui.formation_dest_mode = false;
      ui.formation_check.reset();
    }
    gui::AutoRegisterLastItem("checkbox", "Match destination");
    if (IsItemHovered())
      SetTooltip(
          "Use the named brush for the page under the cursor. "
          "Turn off for manual painting.");
    if (tile_painting_ && tile_painting_->destination_brush_active()) {
      auto status = verified_formation_status();
      TextWrapped("%s", status.empty()
                            ? "Hover a destination to check the brush."
                            : status.c_str());
    }
  };
  const auto arm_destination = [&](const std::string& name, uint64_t pattern,
                                   const TileBrush& brush) {
    const auto& page = current_page();
    const auto family = ScratchFamily(page);
    if (!family || !ui.use_destination || !pattern)
      return false;
    ClearSelectionBrush();
    ui.stamp_owner.Clear();
    ui.stamp_brush = {};
    std::string error;
    if (family->empty() || !page.lock_preview_map || page.source_map < 0 ||
        page.HasPreviewOverrides() ||
        !SetVerifiedFormationBrush(brush, page.source_map, -1, &error, *family,
                                   name)) {
      SetEditingMode(EditingMode::MOUSE);
      report(absl::FailedPreconditionError(
          error.empty()
              ? "Check the variant family, locked source map and overrides."
              : error));
      return true;
    }
    ui.RememberStamp(*this, page.id, pattern, brush, page.source_map);
    SetEditingMode(EditingMode::DRAW_TILE);
    ui.status_notice.clear();
    ui.status_notice_is_error = false;
    return true;
  };
  const auto current_page_index = [&]() -> int {
    const uint64_t selected_id = scratch_workspace_.state().selected_id;
    for (size_t i = 0; i < pages.size(); ++i) {
      if (pages[i].id == selected_id) {
        return static_cast<int>(i);
      }
    }
    return 0;
  };

  const auto select_page_by_index = [&](int target_idx) {
    if (pages.empty()) {
      return;
    }
    const int clamped =
        std::clamp(target_idx, 0, static_cast<int>(pages.size()) - 1);
    if (pages[clamped].id == scratch_workspace_.state().selected_id) {
      return;
    }
    if (ui.stamp_owner.armed()) {
      if (ui.OwnsSelection(*this)) {
        ClearSelectionBrush();
        SetEditingMode(EditingMode::MOUSE);
      }
      ui.stamp_owner.Clear();
      ui.stamp_brush = {};
    }
    FinishScratchEdit("Switch scratch layout");
    ui.region_page = 0;
    scratch_workspace_.Select(pages[clamped].id);
    scratch_select_active_ = false;
    ui.renaming_page_id = 0;
    MarkScratchSpaceDirty();
    report(RebuildScratchBitmapFromTileData());
  };

  const auto begin_page_rename = [&](const ScratchPage& target,
                                     bool use_popup) {
    CopyTextBuf(target.name, ui.rename_buf.data(), ui.rename_buf.size());
    if (use_popup) {
      ui.open_rename_popup = true;
      ui.renaming_page_id = 0;
    } else {
      ui.renaming_page_id = target.id;
      ui.focus_rename_input = true;
    }
  };

  const auto commit_page_rename = [&](const std::string& raw_name) {
    const std::string trimmed =
        std::string(absl::StripAsciiWhitespace(raw_name));
    if (!trimmed.empty() && trimmed != scratch_workspace_.current().name) {
      BeginScratchEdit();
      const auto st = scratch_workspace_.Rename(trimmed);
      FinishScratchEdit("Rename scratch layout");
      report(st);
      if (st.ok()) {
        (void)FlushScratchPadIfDirty();
      }
    }
    ui.renaming_page_id = 0;
    ui.focus_rename_input = false;
  };

  const auto save_current_page = [&]() {
    FinishScratchEdit("Edit scratch layout");
    if (scratch_path_.empty() && !scratch_initialized_) {
      report(LoadScratchPad());
      if (!scratch_load_status_.ok()) {
        return;
      }
    }
    const auto st = SaveScratchPad();
    scratch_save_status_ = st;
    if (st.ok()) {
      scratch_space_dirty_ = false;
      PersistPrefsIfBound(ui, scratch_path_);
      const std::string msg = absl::StrFormat(
          "Saved page \"%s\"", scratch_workspace_.current().name.c_str());
      report(absl::OkStatus(), msg.c_str());
    } else {
      report(st);
    }
  };

  const auto push_scratch_selection_as_brush = [&]() {
    const auto& cur = scratch_workspace_.current();
    TileBrush raw_brush;
    if (scratch_select_active_) {
      raw_brush = BuildScratchBrushFromRect(
          cur, static_cast<int>(scratch_select_min_.x),
          static_cast<int>(scratch_select_min_.y),
          static_cast<int>(scratch_select_max_.x),
          static_cast<int>(scratch_select_max_.y));
    } else if (cur.in_use) {
      raw_brush = cur.AsBrush();
    }
    auto validated = TilePaintingManager::CreateBrushFromTiles(
        raw_brush.width, raw_brush.height, std::move(raw_brush.tile_ids));
    if (!validated.ok()) {
      report(absl::FailedPreconditionError(
          "Draw or right-drag a non-empty region in scratch first"));
      return;
    }
    TileBrush brush = std::move(*validated);
    if (overworld_.is_loaded() && !overworld_.tiles16().empty() &&
        std::any_of(
            brush.tile_ids.begin(), brush.tile_ids.end(), [this](int id) {
              return !TileBrush::IsTransparent(id) &&
                     id >= static_cast<int>(overworld_.tiles16().size());
            })) {
      report(absl::FailedPreconditionError(
          "Scratch layout references Tile16 IDs absent from this ROM"));
      return;
    }
    SetSelectionBrush(brush);
    ActivateScratchTerrain();
    if (current_mode == EditingMode::MOUSE) {
      current_mode = EditingMode::DRAW_TILE;
      ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
    }
    const std::string msg = absl::StrFormat("Active paint brush set (%dx%d)",
                                            brush.width, brush.height);
    report(absl::OkStatus(), msg.c_str());
  };

  // Sync preview Overworld map's Tile16 blockset and palette before building or
  // rendering the canvas preview (honors page.lock_preview_map + overrides).
  int render_map_id = current_map_;
  const zelda3::OverworldMap* active_map = ResolveScratchPreviewMap(
      current_page(), overworld_, current_map_,
      IsProjectTerrainMap(current_map_), all_gfx_loaded_, &ui.override_cache,
      &render_map_id);
  const uint64_t target_rev = ScratchPreviewRevision(
      current_page(), tile16_blockset_, active_map, render_map_id,
      map_blockset_loaded_, all_gfx_loaded_);
  if (!scratch_bitmap_.is_active() ||
      (all_gfx_loaded_ && !scratch_bitmap_.texture()) ||
      scratch_preview_map_ != render_map_id ||
      scratch_preview_revision_ != target_rev) {
    report(RebuildScratchBitmapFromTileData());
  }

  const float avail_x = GetContentRegionAvail().x;
  const float avail_y = GetContentRegionAvail().y;
  const auto& layout = CurrentOverworldLayout().scratch;
  const auto spacing = GetStyle().ItemSpacing;
  gui::StyleVarGuard scratch_spacing(
      ImGuiStyleVar_ItemSpacing,
      ImVec2(spacing.x,
             layout.gap < 0 ? spacing.y : gui::ScaledPx(layout.gap)));
  const bool compact_stacked = avail_x < gui::ScaledPx(layout.compact_below);

  // Narrow dock: picking a brush is the primary action. Keep layout tools
  // available without putting the editable canvas in front of the picker.
  if (compact_stacked) {
    const bool toggle = SmallButton(ui.edit_layout ? "Brushes" : "Edit layout");
    gui::AutoRegisterLastItem("button", "ScratchLayoutToggle");
    if (toggle)
      ui.edit_layout = !ui.edit_layout;
    if (!ui.edit_layout) {
      SameLine();
      SetNextItemWidth(-1);
      if (BeginCombo("##BrushPage", current_page().name.c_str())) {
        for (int i = 0; i < static_cast<int>(pages.size()); ++i) {
          gui::IdScope id(i);
          const bool selected = i == current_page_index();
          if (Selectable(pages[i].name.c_str(), selected))
            select_page_by_index(i);
          if (selected)
            SetItemDefaultFocus();
        }
        EndCombo();
      }
      const bool matching =
          tile_painting_ && tile_painting_->destination_brush_active();
      if (matching) {
        TextUnformatted("By page");
      } else if (const auto* active = selection_brush()) {
        Text("Brush  %d x %d", active->width, active->height);
      } else {
        Text("Tile16  $%03X", current_tile16_);
      }
      const char* capture_label =
          layout.icons ? ICON_MD_CAMERA_ALT "##Capture" : "Capture";
      const char* save_label = layout.icons ? ICON_MD_SAVE "##Save" : "Save";
      for (const auto& action : layout.actions) {
        if (action == "capture") {
          SameLineIfFits(SmallButtonWidth(capture_label));
          BeginDisabled(matching || !selection_brush() ||
                        pages.size() >= ScratchWorkspace::kMaxPages);
          if (SmallButton(capture_label))
            report(SaveCurrentSelectionToScratch());
          gui::AutoRegisterLastItem("button", "CaptureMapToScratch");
          EndDisabled();
          if (layout.icons && IsItemHovered())
            SetTooltip("Capture");
          if (matching && IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            SetTooltip(
                "Right-drag a map selection first. The brush varies by page.");
        } else if (scratch_space_dirty_) {
          SameLineIfFits(SmallButtonWidth(save_label));
          if (SmallButton(save_label))
            save_current_page();
          gui::AutoRegisterLastItem("button", "SaveScratchPage");
          if (layout.icons && IsItemHovered())
            SetTooltip("Save");
        }
      }
      if (!scratch_save_status_.ok())
        TextWrapped("%s", std::string(scratch_save_status_.message()).c_str());
      if (ui.status_notice_is_error)
        TextWrapped("%s", ui.status_notice.c_str());
      const auto& page = current_page();
      if (page.lock_preview_map && page.source_map >= 0)
        TextDisabled("Source $%02X   /   Map $%02X", page.source_map,
                     current_map_);
      draw_destination_mode(/*picker=*/true);
      if (BeginChild("##BrushPicker", ImVec2(0, 0))) {
        const float thumb = gui::ScaledPx(layout.thumbnail);
        const int columns =
            std::clamp(static_cast<int>(GetContentRegionAvail().x /
                                        (thumb + CalcTextSize("00 x 00").x +
                                         2 * GetStyle().FramePadding.x +
                                         GetStyle().ItemSpacing.x +
                                         2 * GetStyle().CellPadding.x)),
                       1, layout.columns);
        bool grid = false;
        const auto card = [&](const std::string& name, int x, int y,
                              TileBrush brush, uint64_t pattern) {
          // Use the same row bounds for the thumbnail, labels and click target.
          const float text_h =
              GetTextLineHeight() * 2 + GetStyle().ItemSpacing.y;
          const float side = std::max(thumb, text_h);
          const float pad = GetStyle().FramePadding.y;
          const auto origin = GetCursorScreenPos();
          const float width = GetContentRegionAvail().x;
          const bool chosen = selection_brush() &&
                              ui.stamp_owner.page_id == page.id &&
                              ui.stamp_owner.pattern_id == pattern &&
                              selection_brush()->tile_ids == brush.tile_ids;
          const bool clicked =
              Selectable("##brush", chosen, 0, ImVec2(width, side + pad * 2));
          gui::AutoRegisterLastItem("button", "ScratchBrush " + name);
          auto* draw = GetWindowDrawList();
          const ImVec2 p(origin.x + GetStyle().FramePadding.x, origin.y + pad);
          if (scratch_bitmap_.texture() && brush.width > 0 &&
              brush.height > 0 && scratch_bitmap_.width() > 0 &&
              scratch_bitmap_.height() > 0) {
            const float sx = 16.f / scratch_bitmap_.width();
            const float sy = 16.f / scratch_bitmap_.height();
            const float scale = side / std::max(brush.width, brush.height);
            const ImVec2 size(brush.width * scale, brush.height * scale);
            const ImVec2 start(p.x + (side - size.x) / 2,
                               p.y + (side - size.y) / 2);
            gui::ScopedNearestSampling nearest(draw);
            draw->AddImage(
                (ImTextureID)(intptr_t)scratch_bitmap_.texture(), start,
                ImVec2(start.x + size.x, start.y + size.y),
                ImVec2(x * sx, y * sy),
                ImVec2((x + brush.width) * sx, (y + brush.height) * sy));
          }
          const float left = p.x + side + GetStyle().ItemSpacing.x;
          const auto dims =
              absl::StrFormat("%d x %d", brush.width, brush.height);
          const float text_w =
              origin.x + width - left - GetStyle().FramePadding.x;
          const float top = p.y + std::floor((side - text_h) / 2);
          DrawClippedEllipsisText(draw, ImVec2(left, top), text_w,
                                  GetColorU32(ImGuiCol_Text), name);
          DrawClippedEllipsisText(
              draw, ImVec2(left, top + GetTextLineHeightWithSpacing()), text_w,
              GetColorU32(ImGuiCol_TextDisabled), dims);
          if (IsItemHovered())
            SetTooltip("%s  %s", name.c_str(), dims.c_str());
          if (!clicked || !tile_painting_)
            return;
          auto valid = TilePaintingManager::CreateBrushFromTiles(
              brush.width, brush.height, std::move(brush.tile_ids));
          if (!valid.ok()) {
            report(valid.status());
            return;
          }
          ClearSelectionBrush();
          scratch_select_active_ = scratch_selecting_ = false;
          ui.selected_pattern_id = pattern;
          ui.formation_dest_mode = false;
          ui.formation_check.reset();
          if (arm_destination(name, pattern, *valid))
            return;
          tile_painting_->SetSelectionBrush(*valid);
          ActivateScratchTerrain();
          if (pattern)
            ui.RememberStamp(*this, page.id, pattern, *valid);
          else {
            ui.stamp_owner.Clear();
            ui.stamp_brush = {};
          }
          SetEditingMode(EditingMode::DRAW_TILE);
          report(absl::OkStatus());
          ui.status_notice.clear();
          ui.status_notice_is_error = false;
        };
        if (page.in_use && page.AsBrush().valid()) {
          if (SmallButton("Name a region")) {
            ui.edit_layout = true;
            ui.region_page = 0;
          }
          gui::AutoRegisterLastItem("button", "Name a region");
          if (IsItemHovered())
            SetTooltip("Right-drag over the tiles you want to reuse.");
        } else if (page.patterns.empty()) {
          TextWrapped("Right-drag a rectangle on the map, then Capture.");
        }
        const auto whole_page = [&] {
          if (page.in_use && page.AsBrush().valid()) {
            if (grid)
              TableNextColumn();
            gui::IdScope whole("WholeScratchPage");
            const bool manual = ui.use_destination && ScratchFamily(page);
            card(manual ? "Whole page (manual)"
                        : (page.patterns.empty() ? page.name : "Whole page"),
                 0, 0, page.AsBrush(), 0);
          }
        };
        grid = columns > 1 && BeginTable("##BrushTiles", columns,
                                         ImGuiTableFlags_SizingStretchSame);
        if (layout.whole_page_first)
          whole_page();
        for (const auto& pat : page.patterns) {
          if (grid)
            TableNextColumn();
          gui::IdScope id(static_cast<int>(pat.id));
          const auto plan = PlanStampArm(page, pat, current_map_);
          if (plan.ok)
            card(pat.name, plan.x, plan.y, plan.brush, pat.id);
          else {
            TextWrapped("%s: %s", pat.name.c_str(), plan.error.c_str());
          }
        }
        if (!layout.whole_page_first)
          whole_page();
        if (grid)
          EndTable();
      }
      EndChild();
      return absl::OkStatus();
    }
  }

  const auto handle_page_step_key = [&](int delta) {
    select_page_by_index(StepScratchPageIndex(
        current_page_index(), static_cast<int>(pages.size()), delta));
  };

  // Keyboard shortcuts while Scratch Space is focused:
  // - F2: rename active page
  // - Up / Down: switch between scratch pages when not editing text
  bool handled_page_nav = false;
  if (IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      !GetIO().WantTextInput && !IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
    if (IsKeyPressed(ImGuiKey_F2)) {
      begin_page_rename(current_page(), compact_stacked);
    } else if (ui.renaming_page_id == 0 && !IsAnyItemActive() &&
               !scratch_selecting_ && !scratch_paint_gesture_owned_) {
      if (IsKeyPressed(ImGuiKey_DownArrow)) {
        handle_page_step_key(1);
        handled_page_nav = true;
      } else if (IsKeyPressed(ImGuiKey_UpArrow)) {
        handle_page_step_key(-1);
        handled_page_nav = true;
      }
    }
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImGuiStyle& style = GetStyle();
  const ImVec4 primary_col = gui::GetPrimaryVec4();

  // --- Left Resizable Page / Slot List (wide layout) ---
  if (!compact_stacked) {
    const float splitter_w = gui::ScaledPx(gui::UIConfig::kSplitterWidth);
    const float min_canvas_w = gui::ScaledPx(220.0f);
    const float min_list_w = gui::ScaledPx(kMinScratchPageListWidth);
    const float max_list_w =
        std::max(min_list_w, std::min(gui::ScaledPx(kMaxScratchPageListWidth),
                                      avail_x - splitter_w - min_canvas_w));
    const float scaled_pref = gui::ScaledPx(
        OverworldScratchPrefs::ClampPageListWidth(ui.prefs.page_list_width));
    const float draw_list_w = std::clamp(scaled_pref, min_list_w, max_list_w);

    BeginChild("##OverworldScratchPagePane", ImVec2(draw_list_w, 0.0f));
    {
      const std::string hdr = absl::StrFormat("Pages (%zu/%zu)", pages.size(),
                                              ScratchWorkspace::kMaxPages);
      TextUnformatted(hdr.c_str());

      // Compact page management actions.
      const bool can_add = pages.size() < ScratchWorkspace::kMaxPages;
      const float icon_btn_sz = GetFrameHeight();
      SameLineIfFits(4 * icon_btn_sz + 3 * style.ItemSpacing.x);
      {
        gui::DisabledScope disabled(!can_add);
        if (gui::SmallIconButton(ICON_MD_ADD "##PageNew", icon_btn_sz)) {
          BeginScratchEdit();
          const auto st = scratch_workspace_.AddPage();
          FinishScratchEdit("New scratch layout");
          scratch_select_active_ = false;
          report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
        }
      }
      if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        SetTooltip("%s", "New scratch page");
      }

      SameLineIfFits(icon_btn_sz);
      {
        gui::DisabledScope disabled(!can_add);
        if (gui::SmallIconButton(ICON_MD_CONTENT_COPY "##PageDup",
                                 icon_btn_sz)) {
          BeginScratchEdit();
          const auto st = scratch_workspace_.AddPage(true);
          FinishScratchEdit("Duplicate scratch layout");
          scratch_select_active_ = false;
          report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
        }
      }
      if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        SetTooltip("%s", "Duplicate selected page");
      }

      SameLineIfFits(icon_btn_sz);
      if (gui::SmallIconButton(ICON_MD_EDIT "##PageRename", icon_btn_sz)) {
        begin_page_rename(current_page(), false);
      }
      if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        SetTooltip("%s", "Rename page (F2)");
      }

      SameLineIfFits(icon_btn_sz);
      {
        gui::DisabledScope disabled(pages.size() <= 1);
        if (gui::SmallIconButton(ICON_MD_DELETE "##PageDel", icon_btn_sz)) {
          BeginScratchEdit();
          const auto st = scratch_workspace_.DeletePage();
          FinishScratchEdit("Delete scratch layout");
          scratch_select_active_ = false;
          report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
        }
      }
      if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        SetTooltip("%s", "Delete selected page");
      }

      // Keep the page list at a stable height as categories are added.
      SetNextItemWidth(-1.0f);
      InputTextWithHint("##ScratchSetSearch", "Filter sets/tags...",
                        ui.search_filter.data(), ui.search_filter.size());
      {
        std::vector<std::string> categories;
        const std::array<const char*, 7> kDefaultCats = {
            "Castle", "Kalyxo", "Lyra", "Goron", "Sky", "Abyss", "Custom"};
        std::set<std::string> present_cats;
        for (const auto& p : pages) {
          if (!p.category.empty()) {
            present_cats.insert(p.category);
          }
        }
        for (const char* def_cat : kDefaultCats) {
          if (present_cats.count(def_cat)) {
            categories.emplace_back(def_cat);
            present_cats.erase(def_cat);
          }
        }
        for (const auto& extra : present_cats) {
          categories.push_back(extra);
        }
        if (!ui.selected_category.empty() &&
            std::find(categories.begin(), categories.end(),
                      ui.selected_category) == categories.end())
          ui.selected_category.clear();
        if (!categories.empty()) {
          SetNextItemWidth(-1.0f);
          if (BeginCombo("##ScratchCategory",
                         ui.selected_category.empty()
                             ? "All categories"
                             : ui.selected_category.c_str())) {
            if (Selectable("All categories", ui.selected_category.empty()))
              ui.selected_category.clear();
            for (const auto& cat : categories) {
              gui::IdScope id(cat.c_str());
              if (Selectable(cat.c_str(), ui.selected_category == cat))
                ui.selected_category = cat;
            }
            EndCombo();
          }
        }
      }

      BeginChild("##OverworldScratchPageList", ImVec2(0.0f, 0.0f),
                 ImGuiChildFlags_None);
      if (!handled_page_nav && !pages.empty() &&
          IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
          !GetIO().WantTextInput && ui.renaming_page_id == 0) {
        if (IsKeyPressed(ImGuiKey_DownArrow)) {
          handle_page_step_key(1);
        } else if (IsKeyPressed(ImGuiKey_UpArrow)) {
          handle_page_step_key(-1);
        }
      }

      const float row_h =
          2.0f * GetTextLineHeight() + style.FramePadding.y * 2.0f + 2.0f;
      std::optional<uint64_t> pending_select_id;
      std::optional<uint64_t> pending_delete_id;
      bool pending_duplicate = false;
      bool pending_clear = false;

      const std::string search_q(
          absl::StripAsciiWhitespace(ui.search_filter.data()));
      for (size_t i = 0; i < pages.size(); ++i) {
        const auto& p = pages[i];
        const bool selected = (p.id == scratch_workspace_.state().selected_id);
        if (!selected) {
          if (!ui.selected_category.empty() &&
              p.category != ui.selected_category) {
            continue;
          }
          if (!search_q.empty()) {
            bool matched =
                ScratchContainsCaseInsensitive(p.name, search_q) ||
                ScratchContainsCaseInsensitive(p.category, search_q) ||
                ScratchContainsCaseInsensitive(p.notes, search_q);
            if (!matched) {
              for (const auto& tag : p.tags) {
                if (ScratchContainsCaseInsensitive(tag, search_q)) {
                  matched = true;
                  break;
                }
              }
            }
            if (!matched) {
              for (const auto& pat : p.patterns) {
                if (ScratchContainsCaseInsensitive(pat.name, search_q)) {
                  matched = true;
                  break;
                }
              }
            }
            if (!matched) {
              continue;
            }
          }
        }
        gui::IdScope pid(static_cast<int>(p.id));

        if (ui.renaming_page_id == p.id) {
          if (ui.focus_rename_input) {
            SetKeyboardFocusHere();
            ui.focus_rename_input = false;
          }
          SetNextItemWidth(-1.0f);
          const bool submitted = InputText(
              "##InlinePageRename", ui.rename_buf.data(), ui.rename_buf.size(),
              ImGuiInputTextFlags_EnterReturnsTrue |
                  ImGuiInputTextFlags_AutoSelectAll);
          if (submitted) {
            scratch_workspace_.Select(p.id);
            commit_page_rename(ui.rename_buf.data());
          } else if (IsItemDeactivated() && !IsKeyPressed(ImGuiKey_Escape)) {
            scratch_workspace_.Select(p.id);
            commit_page_rename(ui.rename_buf.data());
          }
          continue;
        }

        const ImVec2 row_min = GetCursorScreenPos();
        if (Selectable("##ScratchPageRow", selected,
                       ImGuiSelectableFlags_AllowDoubleClick,
                       ImVec2(0.0f, row_h))) {
          pending_select_id = p.id;
          if (IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            begin_page_rename(p, false);
          }
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrCat("Scratch page ", p.name));
        const ImVec2 row_max = GetItemRectMax();
        const bool row_hovered = IsItemHovered(ImGuiHoveredFlags_DelayNormal);

        if (BeginPopupContextItem("##ScratchPageCtx")) {
          if (MenuItem("Rename", "F2")) {
            pending_select_id = p.id;
            begin_page_rename(p, false);
          }
          if (MenuItem("Duplicate", nullptr, false, can_add)) {
            pending_select_id = p.id;
            pending_duplicate = true;
          }
          if (MenuItem("Clear")) {
            pending_select_id = p.id;
            pending_clear = true;
          }
          if (MenuItem("Delete", nullptr, false, pages.size() > 1)) {
            pending_delete_id = p.id;
          }
          EndPopup();
        }

        auto* dl = GetWindowDrawList();
        if (selected) {
          dl->AddRectFilled(row_min,
                            ImVec2(row_min.x + gui::ScaledPx(3.0f), row_max.y),
                            GetColorU32(primary_col));
        }

        const float text_x =
            row_min.x + style.FramePadding.x + gui::ScaledPx(4.0f);
        const float max_text_w =
            std::max(10.0f, row_max.x - text_x - style.FramePadding.x - 10.0f);
        DrawClippedEllipsisText(
            dl, ImVec2(text_x, row_min.y + style.FramePadding.y), max_text_w,
            GetColorU32(ImGuiCol_Text), p.name);

        std::string meta = FormatScratchPageSlotSummary(p);
        if (!p.category.empty()) {
          meta = p.category + " · " + meta;
        }
        if (p.source_map >= 0) {
          meta += p.lock_preview_map
                      ? absl::StrFormat(" · [Lock $%02X]", p.source_map)
                      : absl::StrFormat(" · $%02X", p.source_map);
        }
        DrawClippedEllipsisText(
            dl,
            ImVec2(text_x, row_min.y + style.FramePadding.y +
                               GetTextLineHeight() + 1.0f),
            max_text_w, GetColorU32(ImGuiCol_TextDisabled), meta);

        if (selected && scratch_space_dirty_) {
          dl->AddCircleFilled(
              ImVec2(row_max.x - gui::ScaledPx(7.0f), row_min.y + row_h * 0.5f),
              gui::ScaledPx(3.5f), GetColorU32(gui::GetWarningVec4()));
        }

        if (row_hovered && (CalcTextSize(p.name.c_str()).x > max_text_w ||
                            CalcTextSize(meta.c_str()).x > max_text_w)) {
          SetTooltip("%s (%s)", p.name.c_str(), meta.c_str());
        }
      }

      if (pending_select_id.has_value() &&
          *pending_select_id != scratch_workspace_.state().selected_id) {
        FinishScratchEdit("Switch scratch layout");
        scratch_workspace_.Select(*pending_select_id);
        scratch_select_active_ = false;
        MarkScratchSpaceDirty();
        report(RebuildScratchBitmapFromTileData());
      }
      if (pending_duplicate) {
        BeginScratchEdit();
        const auto st = scratch_workspace_.AddPage(true);
        FinishScratchEdit("Duplicate scratch layout");
        report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
      }
      if (pending_clear) {
        report(ClearScratchSpace());
      }
      if (pending_delete_id.has_value()) {
        FinishScratchEdit("Switch scratch layout");
        scratch_workspace_.Select(*pending_delete_id);
        BeginScratchEdit();
        const auto st = scratch_workspace_.DeletePage();
        FinishScratchEdit("Delete scratch layout");
        scratch_select_active_ = false;
        report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
      }

      EndChild();
    }
    EndChild();

    // Vertical draggable splitter between page list and canvas workspace.
    SameLine(0.0f, 0.0f);
    float splitter_size = ui.prefs.page_list_width;
    const float ui_scale = std::max(0.5f, gui::ScaledPx(1.0f));
    const float logical_max_w =
        std::clamp(max_list_w / ui_scale, kMinScratchPageListWidth,
                   kMaxScratchPageListWidth);
    gui::VerticalPanelSplitterOptions splitter_opts;
    splitter_opts.width = splitter_w;
    splitter_opts.reset_value = kDefaultScratchPageListWidth;
    splitter_opts.show_width_tooltip = true;
    const ImVec2 splitter_pos = GetCursorScreenPos();
    const float splitter_h = std::max(1.0f, avail_y);
    const gui::PanelSplitterResult split_res = gui::DrawVerticalPanelSplitter(
        "##OverworldScratchPageSplitter", splitter_h, &splitter_size,
        kMinScratchPageListWidth, logical_max_w, splitter_opts);
    gui::AutoRegisterLastItem("splitter", "OverworldScratchPageSplitter");
    if (split_res.hovered || split_res.active) {
      ImVec4 hi = primary_col;
      hi.w = split_res.active ? 0.95f : 0.78f;
      const float mid_x = splitter_pos.x + splitter_w * 0.5f;
      GetWindowDrawList()->AddLine(
          ImVec2(mid_x, splitter_pos.y + 4.0f),
          ImVec2(mid_x, splitter_pos.y + std::max(5.0f, splitter_h - 4.0f)),
          GetColorU32(hi), split_res.active ? 3.0f : 2.0f);
    }
    if (split_res.reset_requested) {
      ui.prefs.page_list_width = kDefaultScratchPageListWidth;
      PersistPrefsIfBound(ui, scratch_path_);
    } else if (split_res.dragging) {
      ui.prefs.page_list_width =
          OverworldScratchPrefs::ClampPageListWidth(splitter_size);
    } else if (split_res.deactivated) {
      ui.prefs.page_list_width =
          OverworldScratchPrefs::ClampPageListWidth(splitter_size);
      PersistPrefsIfBound(ui, scratch_path_);
    }
    SameLine(0.0f, 0.0f);
  }

  // --- Right Workspace Pane (or full pane in compact stacked mode) ---
  const bool in_split_pane = !compact_stacked;
  if (in_split_pane) {
    BeginChild("##OverworldScratchWorkspace", ImVec2(0.0f, 0.0f),
               ImGuiChildFlags_None);
  }

  // Compact page switcher strip when host window is narrow (< 440 px).
  if (compact_stacked) {
    const float icon_btn_w =
        std::max(GetFrameHeight(),
                 CalcTextSize(ICON_MD_ADD).x + style.FramePadding.x * 2.0f);
    const float controls_w = 4.0f * icon_btn_w + 4.0f * style.ItemSpacing.x;
    {
      const int active_idx = current_page_index();
      gui::DisabledScope disabled(active_idx <= 0);
      if (Button(ICON_MD_CHEVRON_LEFT "##CompactScratchPrev")) {
        select_page_by_index(active_idx - 1);
      }
    }
    if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      SetTooltip("%s", "Previous page (Up)");
    }
    SameLine();
    SetNextItemWidth(
        std::max(gui::ScaledPx(80.0f), GetContentRegionAvail().x - controls_w));
    const std::string combo_preview =
        absl::StrFormat("%s (%s)", current_page().name.c_str(),
                        FormatScratchPageSlotSummary(current_page()).c_str());
    if (BeginCombo("##CompactScratchPageCombo", combo_preview.c_str())) {
      for (size_t i = 0; i < pages.size(); ++i) {
        const auto& p = pages[i];
        gui::IdScope pid(static_cast<int>(p.id));
        const std::string item_lbl =
            absl::StrFormat("%s  (%s)", p.name.c_str(),
                            FormatScratchPageSlotSummary(p).c_str());
        if (Selectable(item_lbl.c_str(),
                       p.id == scratch_workspace_.state().selected_id)) {
          select_page_by_index(static_cast<int>(i));
        }
      }
      EndCombo();
    }
    SameLine();
    {
      const int active_idx = current_page_index();
      gui::DisabledScope disabled(active_idx >=
                                  static_cast<int>(pages.size()) - 1);
      if (Button(ICON_MD_CHEVRON_RIGHT "##CompactScratchNext")) {
        select_page_by_index(active_idx + 1);
      }
    }
    if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      SetTooltip("%s", "Next page (Down)");
    }
    SameLine();
    {
      gui::DisabledScope disabled(pages.size() >= ScratchWorkspace::kMaxPages);
      if (Button(ICON_MD_ADD "##CompactScratchNew")) {
        BeginScratchEdit();
        const auto st = scratch_workspace_.AddPage();
        FinishScratchEdit("New scratch layout");
        scratch_select_active_ = false;
        report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
      }
    }
    if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      SetTooltip("%s", "New page");
    }
    SameLine();
    if (Button(ICON_MD_EDIT "##CompactScratchRename")) {
      begin_page_rename(current_page(), true);
    }
    if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      SetTooltip("%s", "Rename page (F2)");
    }
  }

  // Rename popover (used by F2/button in compact mode).
  if (ui.open_rename_popup) {
    OpenPopup(kRenamePagePopupId);
    ui.open_rename_popup = false;
  }
  if (BeginPopup(kRenamePagePopupId)) {
    if (IsWindowAppearing()) {
      SetKeyboardFocusHere();
    }
    SetNextItemWidth(gui::ScaledPx(180.0f));
    const bool enter = InputText("##PopupPageRename", ui.rename_buf.data(),
                                 ui.rename_buf.size(),
                                 ImGuiInputTextFlags_EnterReturnsTrue |
                                     ImGuiInputTextFlags_AutoSelectAll);
    SameLine();
    if (enter || Button("Apply##PopupRenameApply")) {
      commit_page_rename(ui.rename_buf.data());
      CloseCurrentPopup();
    }
    EndPopup();
  }

  // Sync preview-context input buffers when switching pages.
  if (const auto& ctx_page = current_page();
      ui.synced_ctx_page_id != ctx_page.id) {
    ui.synced_ctx_page_id = ctx_page.id;
    CopyTextBuf(ctx_page.source_map >= 0
                    ? absl::StrFormat("%02X", ctx_page.source_map)
                    : "",
                ui.preview_map_buf.data(), ui.preview_map_buf.size());
    CopyTextBuf(ctx_page.palette_override.has_value()
                    ? absl::StrFormat("%02X", *ctx_page.palette_override)
                    : "",
                ui.palette_override_buf.data(), ui.palette_override_buf.size());
    CopyTextBuf(ctx_page.category, ui.page_category_buf.data(),
                ui.page_category_buf.size());
    CopyTextBuf(ctx_page.biome_id, ui.page_biome_buf.data(),
                ui.page_biome_buf.size());
  }

  // --- 1. Top Context Bar (Name + Palette/Map Lock Pill + Tool Badge) ---
  {
    const auto& bar_page = current_page();
    // The compact selector already names the page. In a wide workspace
    // keep its name visible even if a filter hides the selected list row.
    if (!compact_stacked) {
      TextWrapped("%s", bar_page.name.c_str());
      SameLineIfFits(SmallButtonWidth("Preview $FF"));
    }
    const bool locked = bar_page.lock_preview_map && bar_page.source_map >= 0;
    const auto context = absl::StrFormat(
        "%s $%02X", locked ? "Locked" : "Preview",
        locked ? bar_page.source_map : std::max(0, current_map_));
    if (DrawCompactActiveButton(context.c_str(), ui.show_preview_options,
                                "Preview map, palette and slot settings"))
      ui.show_preview_options = !ui.show_preview_options;
    gui::AutoRegisterLastItem("button", "ScratchPreviewOptions");
    if (bar_page.palette_override) {
      SameLineIfFits(CalcTextSize("Pal $FF").x);
      TextDisabled("Pal $%02X", *bar_page.palette_override);
    }
    if (ui.show_preview_options) {
      TextWrapped("%s", FormatScratchPageSlotSummary(bar_page).c_str());
      // Map/Palette lock pill: [Lock $XX | Follow Active Map]
      const std::string lock_lbl =
          bar_page.lock_preview_map && bar_page.source_map >= 0
              ? absl::StrFormat(ICON_MD_LOCK " Lock $%02X##ScratchMapLock",
                                bar_page.source_map)
              : absl::StrFormat(ICON_MD_LOCK_OPEN
                                " Follow $%02X##ScratchMapLock",
                                std::max(0, current_map_));
      if (DrawCompactActiveButton(
              lock_lbl.c_str(),
              bar_page.lock_preview_map && bar_page.source_map >= 0,
              "Lock scratch preview to this set's map palette/sheets instead "
              "of "
              "following the active map")) {
        BeginScratchEdit();
        const bool next_lock =
            !(bar_page.lock_preview_map && bar_page.source_map >= 0);
        const int next_map = (next_lock && bar_page.source_map < 0)
                                 ? current_map_
                                 : bar_page.source_map;
        const auto st = scratch_workspace_.SetPagePreviewContext(
            next_map, next_lock, bar_page.palette_override,
            bar_page.gfx_slot_overrides);
        FinishScratchEdit("Toggle scratch preview map lock");
        ui.synced_ctx_page_id = 0;
        report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
      }
      gui::AutoRegisterLastItem("button", "ScratchMapLock");

      SameLineIfFits(gui::ScaledPx(74.0f));
      TextDisabled("Map$");
      SameLine(0.0f, gui::ScaledPx(2.0f));
      SetNextItemWidth(gui::ScaledPx(36.0f));
      if (InputTextWithHint("##ScratchPreviewMapHex", "--",
                            ui.preview_map_buf.data(),
                            ui.preview_map_buf.size(),
                            ImGuiInputTextFlags_EnterReturnsTrue |
                                ImGuiInputTextFlags_CharsHexadecimal)) {
        const auto parsed =
            ParseHexByteInput(ui.preview_map_buf.data(), 0, 0xBF);
        BeginScratchEdit();
        const auto& cur = current_page();
        const auto st = scratch_workspace_.SetPagePreviewContext(
            parsed.value_or(-1), parsed.has_value(), cur.palette_override,
            cur.gfx_slot_overrides);
        FinishScratchEdit("Set scratch preview map");
        ui.synced_ctx_page_id = 0;
        report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
      }
      if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        SetTooltip("%s",
                   "Bind hex map ID ($00..$BF) for palette-accurate scratch "
                   "preview; press Enter (empty to unbind)");
      }

      SameLineIfFits(gui::ScaledPx(68.0f));
      TextDisabled("Pal$");
      SameLine(0.0f, gui::ScaledPx(2.0f));
      SetNextItemWidth(gui::ScaledPx(32.0f));
      if (InputTextWithHint("##ScratchPaletteOverride", "--",
                            ui.palette_override_buf.data(),
                            ui.palette_override_buf.size(),
                            ImGuiInputTextFlags_EnterReturnsTrue |
                                ImGuiInputTextFlags_CharsHexadecimal)) {
        const auto parsed =
            ParseHexByteInput(ui.palette_override_buf.data(), 0, 0xFF);
        BeginScratchEdit();
        const auto& cur = current_page();
        const auto st = scratch_workspace_.SetPagePreviewContext(
            cur.source_map, cur.lock_preview_map, parsed,
            cur.gfx_slot_overrides);
        FinishScratchEdit("Set scratch palette override");
        ui.synced_ctx_page_id = 0;
        report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
      }
      if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        SetTooltip("%s",
                   "Optional hex Area Palette override ($00..$FF) for preview; "
                   "press Enter (empty = map default)");
      }
    }
    const auto* active_brush = selection_brush();
    std::string tool_badge;
    if (scratch_select_active_) {
      const int sw =
          static_cast<int>(scratch_select_max_.x - scratch_select_min_.x) + 1;
      const int sh =
          static_cast<int>(scratch_select_max_.y - scratch_select_min_.y) + 1;
      tool_badge = absl::StrFormat("Sel %dx%d", sw, sh);
    } else if (tile_painting_ && tile_painting_->destination_brush_active()) {
      tool_badge = "By page";
    } else if (active_brush && active_brush->valid()) {
      tool_badge = absl::StrFormat("Brush %dx%d", active_brush->width,
                                   active_brush->height);
    } else {
      tool_badge = absl::StrFormat("Tile $%03X", current_tile16_);
    }
    SameLineIfFits(CalcTextSize(tool_badge.c_str()).x);
    TextDisabled("%s", tool_badge.c_str());

    if (scratch_space_dirty_) {
      SameLineIfFits(CalcTextSize("Unsaved").x);
      TextColored(gui::GetWarningVec4(), "%s", "Unsaved");
    }
  }

  // --- 2. Primary Action Strip ---
  {
    const auto* active_brush = selection_brush();
    const bool has_map_selection =
        !(tile_painting_ && tile_painting_->destination_brush_active()) &&
        ((active_brush && active_brush->valid()) ||
         (tile_painting_ != nullptr && ow_map_canvas_.select_rect_active()));
    const bool can_capture =
        has_map_selection && pages.size() < ScratchWorkspace::kMaxPages;
    const bool can_push_brush = scratch_select_active_ || current_page().in_use;

    const char* capture_lbl = "Capture";
    {
      gui::DisabledScope disabled(!can_capture);
      if (SmallButton(capture_lbl)) {
        report(SaveCurrentSelectionToScratch());
        if (scratch_action_status_.ok()) {
          const std::string msg =
              absl::StrFormat("Captured map selection into \"%s\"",
                              scratch_workspace_.current().name.c_str());
          report(absl::OkStatus(), msg.c_str());
        }
      }
      gui::AutoRegisterLastItem("button", "CaptureMapToScratch");
    }
    if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      SetTooltip(
          "%s",
          can_capture
              ? "Capture active Overworld map selection into a new scratch page"
              : (pages.size() >= ScratchWorkspace::kMaxPages
                     ? "Scratch workspace is full (128 pages)"
                     : "Right-drag a selection on the Overworld map first"));
    }

    const char* use_brush_lbl =
        ui.use_destination && ScratchFamily(current_page()) ? "Use raw brush"
                                                            : "Use brush";
    SameLineIfFits(ButtonWidth(use_brush_lbl));
    {
      gui::DisabledScope disabled(!can_push_brush);
      if (SmallButton(use_brush_lbl)) {
        push_scratch_selection_as_brush();
      }
      gui::AutoRegisterLastItem("button", "UseScratchAsBrush");
    }
    if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      SetTooltip("%s",
                 can_push_brush
                     ? (scratch_select_active_
                            ? "Push the selected scratch rectangle to the "
                              "Overworld paint brush"
                            : "Push the full scratch page to the Overworld "
                              "paint brush")
                     : "Draw or right-drag a region in scratch first");
    }

    const char* save_lbl = "Save";
    SameLineIfFits(ButtonWidth(save_lbl));
    if (SmallButton(save_lbl)) {
      save_current_page();
    }
    gui::AutoRegisterLastItem("button", "SaveScratchPage");
    if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
      SetTooltip("%s", "Save scratch pages and layout state to disk");
    }
    SameLineIfFits(ButtonWidth("Page tools"));
    if (SmallButton("Page tools"))
      ui.show_page_tools = !ui.show_page_tools;
    gui::AutoRegisterLastItem("button", "ScratchPageTools");
    if (ui.show_page_tools) {
      const char* pack_lbl = "Pack selection";
      {
        gui::DisabledScope disabled(!has_map_selection);
        if (Button(pack_lbl)) {
          report(SaveCurrentSelectionIntoActiveScratchPage(),
                 "Packed selection into active scratch page");
        }
        gui::AutoRegisterLastItem("button", "PackSelectionToActiveScratch");
      }
      if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        SetTooltip(
            "%s",
            has_map_selection
                ? "Auto-pack the active Overworld selection into open space on "
                  "this scratch page"
                : "Right-drag a selection on the Overworld map first");
      }

      const char* clear_lbl = "Clear page";
      SameLineIfFits(ButtonWidth(clear_lbl));
      if (Button(clear_lbl)) {
        report(ClearScratchSpace(), "Cleared scratch page");
      }
      gui::AutoRegisterLastItem("button", "ClearScratchPage");
      if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        SetTooltip("%s", "Clear all tiles on this scratch page");
      }
    }
  }

  // --- 3. Canvas Viewer Toolbar (Zoom + Grid + Labels) ---
  {
    const auto zoom_btn = [&](const char* label, const char* reg_id,
                              OverworldScratchZoomMode mode, float scale_val) {
      if (DrawCompactActiveButton(label, ui.prefs.zoom_mode == mode,
                                  "Set scratch canvas zoom")) {
        ui.prefs.zoom_mode = mode;
        if (mode != OverworldScratchZoomMode::kFit) {
          ui.prefs.custom_zoom = scale_val;
        }
        PersistPrefsIfBound(ui, scratch_path_);
      }
      gui::AutoRegisterLastItem("button", reg_id);
    };
    if (!ui.show_page_tools) {
      // Keep the group together at widths where Fit and View alone would
      // consume the last available space and leave no way into the catalog.
      const float art = !compact_stacked && !had_plan && TerrainProject()
                            ? GetStyle().ItemSpacing.x + SmallButtonWidth("Art")
                            : 0.f;
      SameLineIfFits(SmallButtonWidth("Fit") + GetStyle().ItemSpacing.x +
                     SmallButtonWidth("View") + art);
    }
    zoom_btn("Fit##ScratchZoom", "ZoomFit", OverworldScratchZoomMode::kFit,
             2.0f);
    SameLineIfFits(SmallButtonWidth("View"));
    const auto& toolbar_page = current_page();
    const std::string view_tip =
        absl::StrFormat("%dx%d px · %.1fx\nZoom levels, grids and labels",
                        toolbar_page.width * 16, toolbar_page.height * 16,
                        scratch_canvas_.GetGlobalScale());
    if (DrawCompactActiveButton("View##ScratchView", ui.show_view_options,
                                view_tip.c_str()))
      ui.show_view_options = !ui.show_view_options;
    gui::AutoRegisterLastItem("button", "ScratchViewOptions");
    if (ui.show_view_options) {
      SameLineIfFits(SmallButtonWidth("1x"), gui::ScaledPx(3.0f));
      zoom_btn("1x##ScratchZoom", "Zoom1x", OverworldScratchZoomMode::k1x,
               1.0f);
      SameLineIfFits(SmallButtonWidth("2x"), gui::ScaledPx(3.0f));
      zoom_btn("2x##ScratchZoom", "Zoom2x", OverworldScratchZoomMode::k2x,
               2.0f);
      SameLineIfFits(SmallButtonWidth("3x"), gui::ScaledPx(3.0f));
      zoom_btn("3x##ScratchZoom", "Zoom3x", OverworldScratchZoomMode::k3x,
               3.0f);
      SameLineIfFits(SmallButtonWidth("4x"), gui::ScaledPx(3.0f));
      zoom_btn("4x##ScratchZoom", "Zoom4x", OverworldScratchZoomMode::k4x,
               4.0f);

      SameLineIfFits(SmallButtonWidth("16x16"), gui::ScaledPx(8.0f));
      if (DrawCompactActiveButton("16x16##ScratchGrid16",
                                  ui.prefs.show_tile16_grid,
                                  "Toggle Tile16 (16x16) grid overlay")) {
        ui.prefs.show_tile16_grid = !ui.prefs.show_tile16_grid;
        PersistPrefsIfBound(ui, scratch_path_);
      }
      gui::AutoRegisterLastItem("button", "Grid16x16");
      SameLineIfFits(SmallButtonWidth("8x8"), gui::ScaledPx(3.0f));
      if (DrawCompactActiveButton("8x8##ScratchGrid8", ui.prefs.show_tile8_grid,
                                  "Toggle Tile8 (8x8) sub-tile grid overlay")) {
        ui.prefs.show_tile8_grid = !ui.prefs.show_tile8_grid;
        PersistPrefsIfBound(ui, scratch_path_);
      }
      gui::AutoRegisterLastItem("button", "Grid8x8");
      SameLineIfFits(SmallButtonWidth(ICON_MD_LABEL " Labels"),
                     gui::ScaledPx(3.0f));
      if (DrawCompactActiveButton(
              ICON_MD_LABEL " Labels##ScratchLabels", ui.show_labels,
              "Toggle pattern annotations and Tile16 label badges")) {
        ui.show_labels = !ui.show_labels;
      }
    }
  }

  // --- 4. Aspect-Locked Canvas Viewer & Editor ---
  const auto& canvas_page = current_page();
  // The footer holds the wrapped Stamps strip, one active-brush line and the
  // wrapped status banners. Size it from what will actually be drawn (chip
  // widths against this pane's width) so no chip row or banner is pushed
  // below the bottom edge of a narrow dock.
  const float footer_w = std::max(1.0f, GetContentRegionAvail().x);
  const auto wrapped_h = [&](const std::string& text) {
    return CalcTextSize(text.c_str(), nullptr, false, footer_w).y +
           GetStyle().ItemSpacing.y;
  };
  // Describes the armed stamp from the page itself (never from a cached
  // string) so the line cannot disagree with the brush that will paint.
  struct ActiveBrushLine {
    std::string text;     // Name, size, rectangle, bound source.
    std::string warning;  // Empty when nothing is missing.
    bool armed = false;
  };
  const auto describe_active_brush = [&]() {
    ActiveBrushLine line;
    const auto& page = current_page();
    if (page.patterns.empty())
      return line;
    const TileBrush* active = selection_brush();
    if (active && verified_formation_active()) {
      line.armed = true;
      if (tile_painting_->destination_brush_active()) {
        line.text = "Matching the destination page";
        return line;
      }
      line.text = absl::StrFormat("Verified brush %dx%d", active->width,
                                  active->height);
      if (ui.stamp_owner.checked_source >= 0 && ui.OwnsSelection(*this) &&
          !ui.stamp_owner.StaleFor(page.id) && ui.MatchesStamp(active)) {
        for (const auto& pat : page.patterns) {
          if (pat.id != ui.stamp_owner.pattern_id)
            continue;
          line.text = absl::StrFormat("Verified %s %dx%d for $%02X", pat.name,
                                      active->width, active->height,
                                      ui.formation_cached_dest);
          break;
        }
      }
      return line;
    }
    if (ui.stamp_owner.checked_source < 0 && ui.OwnsSelection(*this) &&
        !ui.stamp_owner.StaleFor(page.id) && ui.MatchesStamp(active)) {
      for (const auto& pat : page.patterns) {
        if (pat.id != ui.stamp_owner.pattern_id)
          continue;
        const StampArmPlan plan = PlanStampArm(page, pat, current_map_);
        line.armed = true;
        line.text = absl::StrFormat("Brush: \"%s\" %dx%d at (%d,%d) from %s",
                                    pat.name, plan.width, plan.height, plan.x,
                                    plan.y, plan.source);
        line.warning = plan.missing;
        break;
      }
    }
    if (!line.armed) {
      if (active) {
        line.text = absl::StrFormat("Manual brush %dx%d", active->width,
                                    active->height);
      } else {
        line.text = ui.formation_dest_mode
                        ? "Select a stamp to check its fit."
                        : "Brush: none armed. Click a stamp above to load it.";
      }
    }
    return line;
  };
  // The collapsed "Details & Slot Setup" header is always submitted below the
  // scroll child, and EndChild advances the cursor by ItemSpacing.y first. Both
  // paths below must therefore reserve one header plus that spacing, taken from
  // the live style rather than a fixed fraction of a frame.
  const float details_header_h = GetFrameHeight() + GetStyle().ItemSpacing.y;
  float footer_h = details_header_h;
  if (canvas_page.in_use)
    footer_h += GetFrameHeightWithSpacing();
  if (!canvas_page.patterns.empty()) {
    if (ScratchFamily(canvas_page)) {
      footer_h += GetFrameHeightWithSpacing();
      if (tile_painting_ && tile_painting_->destination_brush_active()) {
        const auto status = verified_formation_status();
        footer_h +=
            wrapped_h(status.empty() ? "Hover a destination to check the brush."
                                     : status);
      }
    }
    const float gap = gui::ScaledPx(4.0f);
    int rows = 1;
    float x = CalcTextSize("Stamps").x + GetFrameHeight() +
              CalcTextSize("Check fit").x + GetStyle().ItemInnerSpacing.x +
              GetStyle().ItemSpacing.x;
    for (const auto& pat : canvas_page.patterns) {
      const std::string chip_text =
          StampChipLabel(pat.name, pat.width, pat.height);
      const float w = SmallButtonWidth(chip_text.c_str()) + gap;
      if (x + gap + w > footer_w) {
        ++rows;
        x = w;
      } else {
        x += gap + w;
      }
    }
    footer_h += GetFrameHeightWithSpacing() * static_cast<float>(rows);
    const ActiveBrushLine brush_line = describe_active_brush();
    // Reserve at least three text lines for the brush (text, source/lock
    // detail, missing-item warning) so arming or clearing a stamp does not
    // resize the footer and move the chips; more if the wrapped text needs it.
    float brush_h = wrapped_h(brush_line.text);
    if (!brush_line.warning.empty())
      brush_h += wrapped_h(brush_line.warning);
    if (ui.formation_dest_mode && !ui.formation_fit_line.empty())
      brush_h += wrapped_h(ui.formation_fit_line) + GetFrameHeightWithSpacing();
    footer_h += std::max(brush_h, GetTextLineHeightWithSpacing() * 3.0f);
  } else {
    footer_h += GetFrameHeightWithSpacing() * 0.4f;
  }
  if (!scratch_action_status_.ok()) {
    footer_h += wrapped_h(absl::StrCat(
        "Scratch action: ", std::string(scratch_action_status_.message())));
  } else if (!ui.status_notice.empty()) {
    footer_h += wrapped_h(ui.status_notice);
  }
  if (!scratch_save_status_.ok()) {
    footer_h +=
        wrapped_h(absl::StrCat("Unsaved scratch layouts: ",
                               std::string(scratch_save_status_.message()))) +
        GetFrameHeightWithSpacing();
  }
  if (ui.prefs.details_open) {
    footer_h += gui::ScaledPx(190.0f);
  }
  // On short stamp pages leave room for Check fit below the canvas. Keep
  // two rows of canvas visible and allow the rest to scroll inside the child.
  float scroll_child_min_h = gui::ScaledPx(150.0f);
  if (compact_stacked && !canvas_page.patterns.empty()) {
    scroll_child_min_h =
        std::min(scroll_child_min_h, GetFrameHeightWithSpacing() * 2.0f);
  }
  const float scroll_child_h =
      std::max(scroll_child_min_h, GetContentRegionAvail().y - footer_h);

  const bool short_stamp_page = compact_stacked &&
                                !canvas_page.patterns.empty() &&
                                scroll_child_h <= scroll_child_min_h;
  BeginChild("##ScratchSpaceScrollRegion", ImVec2(0.0f, scroll_child_h),
             ImGuiChildFlags_None,
             ImGuiWindowFlags_AlwaysVerticalScrollbar |
                 ImGuiWindowFlags_HorizontalScrollbar);

  const ImVec2 inner_avail = GetContentRegionAvail();
  const float effective_scale = ResolveScratchZoomScale(
      ui.prefs.zoom_mode, ui.prefs.custom_zoom, inner_avail.x, inner_avail.y,
      canvas_page.width, canvas_page.height);
  scratch_canvas_.SetGlobalScale(effective_scale);

  // Ctrl/Cmd + MouseWheel zoom inside the canvas region.
  const ImGuiIO& io = GetIO();
  if (IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
      (io.KeyCtrl || io.KeySuper) && std::fabs(io.MouseWheel) > 0.01f) {
    const float next_scale =
        StepScratchZoom(effective_scale, io.MouseWheel, &ui.prefs.zoom_mode);
    ui.prefs.custom_zoom = next_scale;
    scratch_canvas_.SetGlobalScale(next_scale);
    GetIO().MouseWheel = 0.0f;
    GetIO().MouseWheelH = 0.0f;
    PersistPrefsIfBound(ui, scratch_path_);
  }

  gui::CanvasFrameOptions options;
  options.canvas_size =
      ImVec2(canvas_page.width * 16 + 4, canvas_page.height * 16 + 4);
  options.draw_grid = false;
  options.draw_context_menu = false;
  options.draw_overlay = false;
  options.render_popups = false;
  options.use_child_window = false;

  auto canvas = gui::BeginCanvas(scratch_canvas_, options);
  const ImVec2 origin = scratch_canvas_.zero_point();
  const ImVec2 scroll = scratch_canvas_.scrolling();
  const float scale = canvas.scale;
  const float cell_size = 16.0f * scale;
  const ImVec2 grid_min(origin.x + scroll.x + 2.0f, origin.y + scroll.y + 2.0f);
  const ImVec2 grid_max(grid_min.x + canvas_page.width * cell_size,
                        grid_min.y + canvas_page.height * cell_size);

  // Middle-drag or Space+Left-drag pan inside the scrollable canvas.
  const bool space_held = IsKeyDown(ImGuiKey_Space);
  const bool middle_pan = IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                          IsMouseDragging(ImGuiMouseButton_Middle, 0.0f);
  const bool space_pan = (canvas.hovered || scratch_paint_gesture_owned_) &&
                         space_held &&
                         IsMouseDragging(ImGuiMouseButton_Left, 0.0f);
  if (middle_pan || space_pan) {
    SetScrollX(GetScrollX() - io.MouseDelta.x);
    SetScrollY(GetScrollY() - io.MouseDelta.y);
    SetMouseCursor(ImGuiMouseCursor_Hand);
  }

  // Backdrop behind scratch_bitmap_: fill with active map's palette[0] when
  // tiles are present so transparent index-0 pixels match the Overworld map
  // instead of washing out over dark gray.
  const auto& active_palette =
      ResolveActiveScratchPalette(active_map, tile16_blockset_);
  if (canvas_page.in_use && !active_palette.empty()) {
    const ImVec4 bg = active_palette[0].rgb();
    canvas.draw_list->AddRectFilled(
        grid_min, grid_max,
        IM_COL32(static_cast<int>(bg.x), static_cast<int>(bg.y),
                 static_cast<int>(bg.z), 255));  // yaze-lint: allow-color
  } else {
    DrawThemeCheckerboard(canvas.draw_list, grid_min, grid_max,
                          std::max(4.0f, 4.0f * std::min(scale, 2.0f)));
  }

  {
    gui::ScopedNearestSampling nearest_sampling(canvas.draw_list);
    scratch_canvas_.DrawBitmap(scratch_bitmap_, 2, 2, scale);
  }

  // Render transparent (-1) cells as checkerboard so Tile16 $000 stays distinct
  // from empty transparent slots.
  if (canvas_page.in_use) {
    const float chk_step = std::max(4.0f, 4.0f * std::min(scale, 2.0f));
    for (int ty = 0; ty < canvas_page.height; ++ty) {
      for (int tx = 0; tx < canvas_page.width; ++tx) {
        if (TileBrush::IsTransparent(canvas_page.tile_data[tx][ty])) {
          const ImVec2 cmin(grid_min.x + tx * cell_size,
                            grid_min.y + ty * cell_size);
          const ImVec2 cmax(cmin.x + cell_size, cmin.y + cell_size);
          DrawThemeCheckerboard(canvas.draw_list, cmin, cmax, chk_step);
        }
      }
    }
  }

  // Optional Tile8 (8x8) and Tile16 (16x16) grid overlays.
  if (ui.prefs.show_tile8_grid) {
    const ImU32 grid8_col = GetColorU32(
        static_cast<ImVec4>(theme.editor_grid.WithAlpha(34.0f / 255.0f)));
    const float sub_step = 8.0f * scale;
    for (int col = 1; col < canvas_page.width * 2; ++col) {
      if (ui.prefs.show_tile16_grid && (col % 2 == 0)) {
        continue;
      }
      const float x = grid_min.x + col * sub_step;
      canvas.draw_list->AddLineV(x, grid_min.y, grid_max.y, grid8_col);
    }
    for (int row = 1; row < canvas_page.height * 2; ++row) {
      if (ui.prefs.show_tile16_grid && (row % 2 == 0)) {
        continue;
      }
      const float y = grid_min.y + row * sub_step;
      canvas.draw_list->AddLineH(grid_min.x, grid_max.x, y, grid8_col);
    }
  }
  if (ui.prefs.show_tile16_grid) {
    const ImU32 grid16_col = GetColorU32(
        static_cast<ImVec4>(theme.editor_grid.WithAlpha(64.0f / 255.0f)));
    for (int col = 0; col <= canvas_page.width; ++col) {
      const float x = grid_min.x + col * cell_size;
      canvas.draw_list->AddLineV(x, grid_min.y, grid_max.y, grid16_col);
    }
    for (int row = 0; row <= canvas_page.height; ++row) {
      const float y = grid_min.y + row * cell_size;
      canvas.draw_list->AddLineH(grid_min.x, grid_max.x, y, grid16_col);
    }
  }
  canvas.draw_list->AddRect(
      grid_min, grid_max,
      GetColorU32(static_cast<ImVec4>(theme.border.WithAlpha(85.0f / 255.0f))));

  // Draw Tile16 label badges and named pattern sub-region overlays on canvas.
  if (map_blockset_loaded_ && ui.show_labels) {
    if (canvas_page.in_use && !scratch_workspace_.state().tile_labels.empty()) {
      const ImU32 badge_col = GetColorU32(
          static_cast<ImVec4>(theme.warning.WithAlpha(225.0f / 255.0f)));
      const float tri = std::max(3.5f, 4.0f * scale);
      for (int ty = 0; ty < canvas_page.height; ++ty) {
        for (int tx = 0; tx < canvas_page.width; ++tx) {
          if (scratch_workspace_.FindTileLabel(canvas_page.tile_data[tx][ty]) !=
              nullptr) {
            const float cx = grid_min.x + (tx + 1) * cell_size;
            const float cy = grid_min.y + ty * cell_size;
            canvas.draw_list->AddTriangleFilled(
                ImVec2(cx - tri, cy + 1.0f), ImVec2(cx - 1.0f, cy + 1.0f),
                ImVec2(cx - 1.0f, cy + tri), badge_col);
          }
        }
      }
    }
    for (const auto& pat : canvas_page.patterns) {
      const bool is_selected = (pat.id == ui.selected_pattern_id);
      const float px0 = grid_min.x + pat.x * cell_size;
      const float py0 = grid_min.y + pat.y * cell_size;
      const float px1 = grid_min.x + (pat.x + pat.width) * cell_size;
      const float py1 = grid_min.y + (pat.y + pat.height) * cell_size;
      const ImU32 border = ColorForPatternRole(pat.role, is_selected);
      if (is_selected) {
        canvas.draw_list->AddRectFilled(
            ImVec2(px0, py0), ImVec2(px1, py1),
            GetColorU32(static_cast<ImVec4>(
                theme.text_primary.WithAlpha(36.0f / 255.0f))));
      }
      canvas.draw_list->AddRect(ImVec2(px0, py0), ImVec2(px1, py1), border,
                                0.0f, is_selected ? 2.5f : 1.75f);
      const ImVec2 label_sz = CalcTextSize(pat.name.c_str());
      const ImVec2 pill_min(px0 + 1.0f, py0 + 1.0f);
      const ImVec2 pill_max(px0 + label_sz.x + 7.0f, py0 + label_sz.y + 3.0f);
      canvas.draw_list->AddRectFilled(
          pill_min, pill_max,
          GetColorU32(
              static_cast<ImVec4>(theme.background.WithAlpha(210.0f / 255.0f))),
          2.0f);
      canvas.draw_list->AddText(ImVec2(px0 + 4.0f, py0 + 2.0f), border,
                                pat.name.c_str());
    }
  }

  // Render active selection rectangle.
  if (scratch_select_active_) {
    const float x0 = grid_min.x + scratch_select_min_.x * cell_size;
    const float y0 = grid_min.y + scratch_select_min_.y * cell_size;
    const float x1 = grid_min.x + (scratch_select_max_.x + 1.0f) * cell_size;
    const float y1 = grid_min.y + (scratch_select_max_.y + 1.0f) * cell_size;
    ImVec4 sel_fill = primary_col;
    sel_fill.w = 0.20f;
    ImVec4 sel_border = primary_col;
    sel_border.w = 0.92f;
    canvas.draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1),
                                    GetColorU32(sel_fill));
    canvas.draw_list->AddRect(ImVec2(x0, y0), ImVec2(x1, y1),
                              GetColorU32(sel_border), 0.0f, 2.0f);
  }

  // A release after changing layouts or hiding Scratch belongs to the old
  // canvas. Do not sample a different tile or arm a brush on the new page.
  const int pick_frame = GetFrameCount();
  if (scratch_selecting_ &&
      (ui.pick_page != canvas_page.id || ui.pick_width != canvas_page.width ||
       ui.pick_height != canvas_page.height || !map_blockset_loaded_ ||
       ui.pick_map != current_map_ || ui.pick_revision != target_rev ||
       ui.pick_origin.x != grid_min.x || ui.pick_origin.y != grid_min.y ||
       ui.pick_scale != scale || ui.pick_tiles != canvas_page.tile_data ||
       pick_frame - ui.pick_frame > 1 || pick_frame < ui.pick_frame)) {
    scratch_selecting_ = false;
  }
  if (scratch_selecting_ || (canvas.hovered && map_blockset_loaded_)) {
    const auto cursor = ScratchMousePosition(scratch_canvas_);
    const int x = static_cast<int>(std::floor(cursor.x / 16.0f));
    const int y = static_cast<int>(std::floor(cursor.y / 16.0f));

    // Right mouse drag-selection or single right-click Tile16 pick.
    if (canvas.hovered && map_blockset_loaded_ &&
        IsMouseClicked(ImGuiMouseButton_Right) && x >= 0 && y >= 0 &&
        x < canvas_page.width && y < canvas_page.height) {
      scratch_select_active_ = false;
      scratch_selecting_ = true;
      ui.pick_page = canvas_page.id;
      // A dock move can put a different cell under a stationary cursor.
      // Tile swaps can also leave the set of preview graphics unchanged.
      ui.pick_origin = grid_min;
      ui.pick_scale = scale;
      ui.pick_map = current_map_;
      ui.pick_revision = target_rev;
      ui.pick_tiles = canvas_page.tile_data;
      ui.pick_width = canvas_page.width;
      ui.pick_height = canvas_page.height;
      scratch_drag_start_ =
          ImVec2(static_cast<float>(x), static_cast<float>(y));
      scratch_select_min_ = scratch_drag_start_;
      scratch_select_max_ = scratch_drag_start_;
    }

    if (scratch_selecting_)
      ui.pick_frame = pick_frame;
    if (scratch_selecting_ && IsMouseDragging(ImGuiMouseButton_Right)) {
      const int cur_x = std::clamp(x, 0, canvas_page.width - 1);
      const int cur_y = std::clamp(y, 0, canvas_page.height - 1);
      const int min_x =
          std::min(static_cast<int>(scratch_drag_start_.x), cur_x);
      const int min_y =
          std::min(static_cast<int>(scratch_drag_start_.y), cur_y);
      const int max_x =
          std::max(static_cast<int>(scratch_drag_start_.x), cur_x);
      const int max_y =
          std::max(static_cast<int>(scratch_drag_start_.y), cur_y);
      scratch_select_min_ =
          ImVec2(static_cast<float>(min_x), static_cast<float>(min_y));
      scratch_select_max_ =
          ImVec2(static_cast<float>(max_x), static_cast<float>(max_y));

      const float x0 = grid_min.x + min_x * cell_size;
      const float y0 = grid_min.y + min_y * cell_size;
      const float x1 = grid_min.x + (max_x + 1.0f) * cell_size;
      const float y1 = grid_min.y + (max_y + 1.0f) * cell_size;
      ImVec4 drag_fill = primary_col;
      drag_fill.w = 0.28f;
      canvas.draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1),
                                      GetColorU32(drag_fill));
      canvas.draw_list->AddRect(
          ImVec2(x0, y0), ImVec2(x1, y1),
          GetColorU32(static_cast<ImVec4>(theme.text_primary)), 0.0f, 2.0f);
    }

    if (scratch_selecting_ && !IsMouseDown(ImGuiMouseButton_Right)) {
      scratch_selecting_ = false;
      const int start_x = static_cast<int>(scratch_drag_start_.x);
      const int start_y = static_cast<int>(scratch_drag_start_.y);
      const int end_x = std::clamp(x, 0, canvas_page.width - 1);
      const int end_y = std::clamp(y, 0, canvas_page.height - 1);

      // Keep the selected cells separate from the label editor and the active
      // map brush. A single right click still picks a Tile16 as before.
      ui.region_page = canvas_page.id;
      ui.region_x = std::min(start_x, end_x);
      ui.region_y = std::min(start_y, end_y);
      ui.region_width = std::abs(start_x - end_x) + 1;
      ui.region_height = std::abs(start_y - end_y) + 1;
      ui.region_name[0] = '\0';
      ui.region_tiles = BuildScratchBrushFromRect(
                            canvas_page, ui.region_x, ui.region_y,
                            std::max(start_x, end_x), std::max(start_y, end_y))
                            .tile_ids;

      if (start_x == end_x && start_y == end_y) {
        const int picked = canvas_page.tile_data[start_x][start_y];
        if (!TileBrush::IsTransparent(picked)) {
          RequestTile16Selection(picked);
        }
        scratch_select_active_ = false;
      } else {
        const int min_x = std::min(start_x, end_x);
        const int max_x = std::max(start_x, end_x);
        const int min_y = std::min(start_y, end_y);
        const int max_y = std::max(start_y, end_y);
        SetSelectionBrush(
            BuildScratchBrushFromRect(canvas_page, min_x, min_y, max_x, max_y));
        scratch_select_active_ = true;
        scratch_select_min_ =
            ImVec2(static_cast<float>(min_x), static_cast<float>(min_y));
        scratch_select_max_ =
            ImVec2(static_cast<float>(max_x), static_cast<float>(max_y));
      }
    }

    if (canvas.hovered && map_blockset_loaded_ && !space_held) {
      if (x >= 0 && y >= 0 && x < canvas_page.width && y < canvas_page.height) {
        // A right release above can replace or clear the brush this frame.
        const auto* active_brush = selection_brush();
        if (active_brush && active_brush->valid()) {
          const float bx0 = grid_min.x + x * cell_size;
          const float by0 = grid_min.y + y * cell_size;
          const float bx1 = grid_min.x + (x + active_brush->width) * cell_size;
          const float by1 = grid_min.y + (y + active_brush->height) * cell_size;

          if (tile16_blockset_.atlas.is_active() &&
              tile16_blockset_.atlas.texture()) {
            const int cols = std::max(1, tile16_blockset_.atlas.width() / 16);
            const float atlas_w =
                static_cast<float>(tile16_blockset_.atlas.width());
            const float atlas_h =
                static_cast<float>(tile16_blockset_.atlas.height());
            if (atlas_w > 0.0f && atlas_h > 0.0f) {
              const ImU32 preview_tint = GetColorU32(static_cast<ImVec4>(
                  gui::Color{1.0f, 1.0f, 1.0f, 170.0f / 255.0f}));
              gui::ScopedNearestSampling ghost_nearest(canvas.draw_list);
              for (int by = 0; by < active_brush->height; ++by) {
                for (int bx = 0; bx < active_brush->width; ++bx) {
                  if (x + bx < 0 || x + bx >= canvas_page.width || y + by < 0 ||
                      y + by >= canvas_page.height) {
                    continue;
                  }
                  const int brush_idx = by * active_brush->width + bx;
                  if (brush_idx >=
                      static_cast<int>(active_brush->tile_ids.size())) {
                    continue;
                  }
                  const int tile_id = active_brush->tile_ids[brush_idx];
                  const float tx0 = grid_min.x + (x + bx) * cell_size;
                  const float ty0 = grid_min.y + (y + by) * cell_size;
                  if (TileBrush::IsTransparent(tile_id)) {
                    ImVec4 transp = primary_col;
                    transp.w = 0.35f;
                    canvas.draw_list->AddRect(
                        ImVec2(tx0, ty0),
                        ImVec2(tx0 + cell_size, ty0 + cell_size),
                        GetColorU32(transp));
                    continue;
                  }
                  const int tile_col = tile_id % cols;
                  const int tile_row = tile_id / cols;
                  const float uv0_x = (tile_col * 16.0f) / atlas_w;
                  const float uv0_y = (tile_row * 16.0f) / atlas_h;
                  const float uv1_x = ((tile_col + 1) * 16.0f) / atlas_w;
                  const float uv1_y = ((tile_row + 1) * 16.0f) / atlas_h;
                  canvas.draw_list->AddImage(
                      (ImTextureID)(intptr_t)tile16_blockset_.atlas.texture(),
                      ImVec2(tx0, ty0),
                      ImVec2(tx0 + cell_size, ty0 + cell_size),
                      ImVec2(uv0_x, uv0_y), ImVec2(uv1_x, uv1_y), preview_tint);
                }
              }
            }
          }
          ImVec4 outline_col = primary_col;
          outline_col.w = 0.88f;
          canvas.draw_list->AddRect(ImVec2(bx0, by0), ImVec2(bx1, by1),
                                    GetColorU32(outline_col), 0.0f, 2.0f);

          if (IsMouseClicked(ImGuiMouseButton_Left)) {
            BeginScratchEdit();
            const auto status = scratch_workspace_.Stamp(*active_brush, x, y);
            FinishScratchEdit("Stamp scratch layout");
            if (!status.ok()) {
              report(status);
            } else {
              report(RebuildScratchBitmapFromTileData());
            }
          }
        } else {
          const float hx0 = grid_min.x + x * cell_size;
          const float hy0 = grid_min.y + y * cell_size;
          ImVec4 hover_col = primary_col;
          hover_col.w = 0.82f;
          canvas.draw_list->AddRect(ImVec2(hx0, hy0),
                                    ImVec2(hx0 + cell_size, hy0 + cell_size),
                                    GetColorU32(hover_col), 0.0f, 1.5f);

          if (IsMouseClicked(ImGuiMouseButton_Left)) {
            BeginScratchEdit();
            scratch_paint_gesture_owned_ = true;
          }
          if (scratch_paint_gesture_owned_ &&
              IsMouseDown(ImGuiMouseButton_Left)) {
            DrawScratchSpaceEdits();
          }
        }

        // Hover info tooltip (gated via TileSelectorWidget contract / Alt peek).
        if (!scratch_selecting_ && !IsMouseDown(ImGuiMouseButton_Left) &&
            !IsMouseDown(ImGuiMouseButton_Right) && canvas_page.in_use &&
            gui::TileSelectorWidget::ShouldShowHoverTooltip(
                show_tile_hover_tooltips(), io.KeyAlt)) {
          const int tile_id = canvas_page.tile_data[x][y];
          if (BeginTooltip()) {
            if (TileBrush::IsTransparent(tile_id)) {
              TextDisabled("%s", "Transparent / Empty (-1)");
            } else {
              Text(tr("Tile %d (0x%03X)"), tile_id, tile_id);
            }
            if (!TileBrush::IsTransparent(tile_id)) {
              if (const auto* lbl = scratch_workspace_.FindTileLabel(tile_id);
                  lbl != nullptr) {
                TextColored(
                    static_cast<ImVec4>(theme.accent), "%s%s",
                    lbl->name.c_str(),
                    lbl->category.empty()
                        ? ""
                        : absl::StrFormat(" [%s]", lbl->category.c_str())
                              .c_str());
                if (!lbl->notes.empty()) {
                  gui::TextWrapScope wrap(gui::ScaledPx(280.0f));
                  TextUnformatted(lbl->notes.c_str());
                }
              }
            }
            const auto pat_hits = scratch_workspace_.PatternsAtCell(x, y);
            for (const auto* pat : pat_hits) {
              TextColored(static_cast<ImVec4>(theme.warning),
                          "Pattern: %s (%s)", pat->name.c_str(),
                          pat->role.empty() ? "pattern" : pat->role.c_str());
              if (!pat->notes.empty()) {
                gui::TextWrapScope wrap(gui::ScaledPx(280.0f));
                TextDisabled("%s", pat->notes.c_str());
              }
            }
            TextDisabled("Scratch: (%d, %d)", x, y);
            const int usage = TileBrush::IsTransparent(tile_id)
                                  ? 0
                                  : GetTile16UsageCount(tile_id);
            if (usage > 0) {
              Text(tr("Placed %d times (%s)"), usage,
                   GetTile16ScopeLabel().c_str());
            }
            if (!TileBrush::IsTransparent(tile_id)) {
              // Prefer cropping directly from scratch_bitmap_ so locked
              // preview_map / palette_override / gfx_slot_overrides match 1:1.
              if (scratch_bitmap_.is_active() && scratch_bitmap_.texture() &&
                  scratch_bitmap_.width() > 0 && scratch_bitmap_.height() > 0) {
                const float sb_w = static_cast<float>(scratch_bitmap_.width());
                const float sb_h = static_cast<float>(scratch_bitmap_.height());
                const float uv0_x = (x * 16.0f) / sb_w;
                const float uv0_y = (y * 16.0f) / sb_h;
                const float uv1_x = ((x + 1) * 16.0f) / sb_w;
                const float uv1_y = ((y + 1) * 16.0f) / sb_h;
                gui::ScopedNearestSampling tooltip_nearest(GetWindowDrawList());
                Image((ImTextureID)(intptr_t)scratch_bitmap_.texture(),
                      gui::ScaledSize(64.0f, 64.0f), ImVec2(uv0_x, uv0_y),
                      ImVec2(uv1_x, uv1_y));
              } else if (tile16_blockset_.atlas.is_active() &&
                         tile16_blockset_.atlas.texture()) {
                const int cols =
                    std::max(1, tile16_blockset_.atlas.width() / 16);
                const int tile_col = tile_id % cols;
                const int tile_row = tile_id / cols;
                const float atlas_w =
                    static_cast<float>(tile16_blockset_.atlas.width());
                const float atlas_h =
                    static_cast<float>(tile16_blockset_.atlas.height());
                if (atlas_w > 0.0f && atlas_h > 0.0f) {
                  const float uv0_x = (tile_col * 16.0f) / atlas_w;
                  const float uv0_y = (tile_row * 16.0f) / atlas_h;
                  const float uv1_x = ((tile_col + 1) * 16.0f) / atlas_w;
                  const float uv1_y = ((tile_row + 1) * 16.0f) / atlas_h;
                  gui::ScopedNearestSampling tooltip_nearest(
                      GetWindowDrawList());
                  Image((ImTextureID)(intptr_t)tile16_blockset_.atlas.texture(),
                        gui::ScaledSize(64.0f, 64.0f), ImVec2(uv0_x, uv0_y),
                        ImVec2(uv1_x, uv1_y));
                }
              }
            }
            EndTooltip();
          }
        }
      }
    }
  }
  gui::EndCanvas(scratch_canvas_, canvas, options);
  EndChild();

  // While choosing a destination stamp, neither the old brush nor the
  // individual Tile16 underneath it should be left active on the canvas.
  const auto disarm_stamp = [&]() {
    ClearSelectionBrush();
    if (current_mode != EditingMode::MOUSE) {
      current_mode = EditingMode::MOUSE;
      ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kEntityManipulation);
    }
    ui.formation_check.reset();
    scratch_select_active_ = false;
    ui.stamp_owner.Clear();
    ui.stamp_brush = {};
  };
  const auto formation_dests = [&]() {
    std::vector<int> ids = {current_map_};
    for (int sc : sea_zora::kScreens)
      ids.push_back(sc);
    return ids;
  };
  // Keeps ui.formation_check current for the selected stamp and returns why a
  // check cannot run (empty when it is current). Shared by the always-visible
  // fit line and Details > Pattern Book. Never builds or paints.
  const auto refresh_formation_check = [&]() -> std::string {
    const ScratchPage& fpage = current_page();
    const auto* fpat = scratch_workspace_.FindPattern(ui.selected_pattern_id);
    if (fpat == nullptr)
      return "Select a Stamps chip to check a formation.";
    const std::vector<int> dest_ids = formation_dests();
    ui.formation_dest_choice = std::clamp(
        ui.formation_dest_choice, 0, static_cast<int>(dest_ids.size()) - 1);
    const int dest_screen = dest_ids[ui.formation_dest_choice];
    const int source_screen = fpage.source_map;
    std::string gate;
    if (!fpage.lock_preview_map || source_screen < 0) {
      gate = "Lock the stamp to its donor map before checking.";
    } else if (fpage.palette_override || !fpage.gfx_slot_overrides.empty()) {
      gate =
          "Clear scratch palette and sheet overrides to check the original "
          "donor graphics.";
    } else if (graphics_source_ && graphics_source_->any_dirty()) {
      gate = "Save or revert project graphics before checking.";
    }
    if (!gate.empty()) {
      if (verified_formation_active())
        disarm_stamp();
      ui.formation_check.reset();
      return gate;
    }
    TileBrush fbrush = fpage.PatternAsBrush(*fpat);
    if (!ui.formation_check.has_value() ||
        (ui.formation_check->ok &&
         (ui.formation_check->width != fbrush.width ||
          ui.formation_check->height != fbrush.height)) ||
        ui.formation_cached_generation != ui.formation_generation ||
        ui.formation_cached_pattern != fpat->id ||
        ui.formation_cached_source != source_screen ||
        ui.formation_cached_dest != dest_screen ||
        ui.formation_cached_tiles != fbrush.tile_ids) {
      if (verified_formation_active())
        disarm_stamp();
      ui.formation_check = formation::CheckFormation(
          overworld_, fbrush, source_screen, dest_screen,
          graphics_source_.get(), graphics_preview_config_path_);
      ui.formation_cached_generation = ui.formation_generation;
      ui.formation_cached_pattern = fpat->id;
      ui.formation_cached_source = source_screen;
      ui.formation_cached_dest = dest_screen;
      ui.formation_cached_tiles = fbrush.tile_ids;
    }
    return {};
  };
  // Both controls must describe the exact brush handed to the cursor.
  const auto arm_checked_stamp = [&](const ScratchPatternAnnotation& pattern,
                                     const TileBrush& brush, int dest) {
    const auto& page = current_page();
    if (!ui.formation_check || !ui.formation_check->placeable() ||
        ui.formation_cached_pattern != pattern.id ||
        ui.formation_cached_source != page.source_map ||
        ui.formation_cached_dest != dest ||
        ui.formation_cached_generation != ui.formation_generation ||
        ui.formation_check->width != brush.width ||
        ui.formation_check->height != brush.height ||
        ui.formation_cached_tiles != brush.tile_ids) {
      report(absl::FailedPreconditionError("Stamp changed. Check fit again."));
      return;
    }
    std::string error;
    if (!SetVerifiedFormationBrush(brush, page.source_map, dest, &error)) {
      report(absl::FailedPreconditionError(error));
      return;
    }
    ui.RememberStamp(*this, page.id, pattern.id, brush, page.source_map);
    report(absl::OkStatus());
    ui.status_notice.clear();
    ui.status_notice_is_error = false;
  };
  if (current_page().in_use) {
    if (ui.region_page != current_page().id) {
      if (short_stamp_page) {
        if (IsItemHovered())
          SetTooltip("Right-drag to name a brush");
      } else {
        TextDisabled("Right-drag to name a brush");
      }
    } else {
      const float button_w = ButtonWidth("Save brush");
      SetNextItemWidth(std::max(40.0f, GetContentRegionAvail().x - button_w -
                                           GetStyle().ItemSpacing.x));
      const auto hint = absl::StrFormat("Name %dx%d brush", ui.region_width,
                                        ui.region_height);
      const bool enter = InputTextWithHint(
          "##RegionName", hint.c_str(), ui.region_name.data(),
          ui.region_name.size(), ImGuiInputTextFlags_EnterReturnsTrue);
      gui::AutoRegisterLastItem("input", "Scratch brush name");
      SameLine();
      const bool save = Button("Save brush");
      gui::AutoRegisterLastItem("button", "Save brush");
      if (enter || save) {
        ui.status_notice_is_error = false;
        const auto add = [&]() -> absl::Status {
          ScratchPatternAnnotation pat;
          pat.name =
              std::string(absl::StripAsciiWhitespace(ui.region_name.data()));
          pat.role = "custom";
          pat.x = ui.region_x;
          pat.y = ui.region_y;
          pat.width = ui.region_width;
          pat.height = ui.region_height;
          if (scratch_workspace_.FindPatternByName(pat.name))
            return absl::AlreadyExistsError("Choose a different brush name");
          const auto& page = current_page();
          const auto plan = PlanStampArm(page, pat, current_map_);
          if (!plan.ok || pat.x + pat.width > page.width ||
              pat.y + pat.height > page.height ||
              plan.brush.tile_ids != ui.region_tiles)
            return absl::FailedPreconditionError(
                "Select a nonempty region again. Its tiles changed or are "
                "empty.");
          auto valid = TilePaintingManager::CreateBrushFromTiles(
              pat.width, pat.height, plan.brush.tile_ids);
          if (!valid.ok())
            return valid.status();
          if (!tile_painting_ ||
              std::any_of(ui.region_tiles.begin(), ui.region_tiles.end(),
                          [&](int id) {
                            return !TileBrush::IsTransparent(id) &&
                                   static_cast<size_t>(id) >=
                                       overworld_.tiles16().size();
                          }))
            return absl::FailedPreconditionError(
                "Brush uses tiles missing from this map");
          BeginScratchEdit();
          const auto name = pat.name;
          auto added = scratch_workspace_.AddPattern(std::move(pat));
          FinishScratchEdit("Name Scratch brush");
          if (!added.ok())
            return added.status();
          disarm_stamp();
          ui.region_page = 0;
          ui.selected_pattern_id = *added;
          CopyTextBuf(ui.region_name.data(), ui.pattern_name.data(),
                      ui.pattern_name.size());
          ui.pattern_role_idx = 5;
          ui.pattern_tags[0] = ui.pattern_notes[0] = '\0';
          if (!ui.formation_dest_mode &&
              !arm_destination(name, *added, *valid)) {
            tile_painting_->SetSelectionBrush(*valid);
            ActivateScratchTerrain();
            ui.RememberStamp(*this, current_page().id, *added, *valid);
            SetEditingMode(EditingMode::DRAW_TILE);
          }
          return FlushScratchPadIfDirty();
        };
        const auto status = add();
        if (!status.ok() || !ui.status_notice_is_error)
          report(status, "Brush saved");
        if (status.ok() && compact_stacked && !ui.formation_dest_mode)
          ui.edit_layout = false;
      }
    }
  }
  // --- Quick-Stamp Formation Strip (1-click brush load without Details) ---
  if (const auto& stamp_page = current_page(); !stamp_page.patterns.empty()) {
    draw_destination_mode();
    AlignTextToFramePadding();
    if (Checkbox("Check fit##QuickStamp", &ui.formation_dest_mode)) {
      disarm_stamp();
      ui.formation_dest_choice = 0;
      ++ui.formation_generation;
    }
    gui::AutoRegisterLastItem("checkbox", "Check fit");
    if (IsItemHovered())
      SetTooltip(
          "%s",
          ui.use_destination && ScratchFamily(stamp_page)
              ? "Select without painting. Turn off to resume matching the "
                "destination."
              : "Select without painting. Turn off to resume manual painting.");
    SameLine();
    TextDisabled("Stamps");
    for (const auto& pat : stamp_page.patterns) {
      const std::string chip_text =
          StampChipLabel(pat.name, pat.width, pat.height);
      const std::string chip_id =
          absl::StrFormat("%s##QuickStamp_%llu", chip_text,
                          static_cast<unsigned long long>(pat.id));
      SameLineIfFits(SmallButtonWidth(chip_text.c_str()) + gui::ScaledPx(4.0f),
                     gui::ScaledPx(4.0f));
      const bool active_chip = (ui.selected_pattern_id == pat.id);
      const bool clicked = DrawCompactActiveButton(
          chip_id.c_str(), active_chip,
          ui.formation_dest_mode ? "Select for destination checks"
                                 : "Load this stamp for painting");
      gui::AutoRegisterLastItem("button", absl::StrCat("Stamp ", pat.name));
      if (clicked) {
        ui.selected_pattern_id = pat.id;
        // One plan drives the highlight, the brush and the status text, so
        // the armed rectangle is exactly the clicked stamp and nothing from a
        // previous page or stamp survives a failed arm.
        const StampArmPlan plan = PlanStampArm(stamp_page, pat, current_map_);
        if (ui.formation_dest_mode) {
          disarm_stamp();
          scratch_select_active_ = true;
          scratch_select_min_ =
              ImVec2(static_cast<float>(plan.x), static_cast<float>(plan.y));
          scratch_select_max_ =
              ImVec2(static_cast<float>(plan.x + plan.width - 1),
                     static_cast<float>(plan.y + plan.height - 1));
          // The fit line and action directly below are the next step.
          report(absl::OkStatus());
          ui.status_notice.clear();
          ui.status_notice_is_error = false;
          continue;
        }
        disarm_stamp();  // Never keep the previous stamp while arming.
        auto validated = plan.ok ? TilePaintingManager::CreateBrushFromTiles(
                                       plan.brush.width, plan.brush.height,
                                       plan.brush.tile_ids)
                                 : absl::StatusOr<TileBrush>(
                                       absl::InvalidArgumentError(plan.error));
        if (validated.ok()) {
          if (arm_destination(pat.name, pat.id, *validated))
            continue;
          SetSelectionBrush(*validated);
          ActivateScratchTerrain();
          scratch_select_active_ = true;
          scratch_select_min_ =
              ImVec2(static_cast<float>(plan.x), static_cast<float>(plan.y));
          scratch_select_max_ =
              ImVec2(static_cast<float>(plan.x + plan.width - 1),
                     static_cast<float>(plan.y + plan.height - 1));
          ui.RememberStamp(*this, stamp_page.id, pat.id, *validated);
          if (current_mode == EditingMode::MOUSE) {
            current_mode = EditingMode::DRAW_TILE;
            ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
          }
          // The Brush lines below the strip already state name, rectangle and
          // source, so no timed "Loaded stamp" notice (it shifted the layout
          // and duplicated them). Report success and drop any stale notice,
          // including an earlier arm error.
          report(absl::OkStatus());
          ui.status_notice.clear();
          ui.status_notice_is_error = false;
        } else {
          report(validated.status());
        }
      }
    }
    // Destination mode: the fit of the selected stamp on the chosen
    // destination, always visible (read-only; the Pattern Book tab still
    // offers other destinations and the full grids).
    if (ui.formation_dest_mode) {
      ui.formation_fit_ok = false;
      ui.formation_fit_line = refresh_formation_check();
      if (ui.formation_fit_line.empty() && ui.formation_check.has_value()) {
        const auto fit = formation::SummarizeFit(*ui.formation_check);
        ui.formation_fit_ok = fit.fits;
        ui.formation_fit_line = fit.text;
      }
      PushTextWrapPos(0.0f);
      if (scratch_workspace_.FindPattern(ui.selected_pattern_id) == nullptr) {
        TextDisabled("%s", ui.formation_fit_line.c_str());
      } else {
        TextColored(
            ui.formation_fit_ok ? gui::GetSuccessVec4() : gui::GetWarningVec4(),
            "%s", ui.formation_fit_line.c_str());
      }
      PopTextWrapPos();
      if (ui.formation_fit_ok && ui.formation_cached_dest == current_map_) {
        // Keep the verified action beside a short fit result when it fits.
        if (short_stamp_page &&
            GetItemRectMax().x + GetStyle().ItemSpacing.x +
                    SmallButtonWidth("Use on this map") <=
                GetCursorScreenPos().x + GetContentRegionAvail().x)
          SameLine();
        const bool use_here = SmallButton("Use on this map##QuickVerified");
        gui::AutoRegisterLastItem("button", "Use on this map");
        const auto* pattern =
            scratch_workspace_.FindPattern(ui.selected_pattern_id);
        if (use_here && pattern) {
          arm_checked_stamp(*pattern, current_page().PatternAsBrush(*pattern),
                            current_map_);
        }
      }
    }
    // Always-visible active brush: name, rectangle and bound source, read
    // from the page after any click above so it never shows a stale brush.
    const ActiveBrushLine brush_line = describe_active_brush();
    PushTextWrapPos(0.0f);
    if (brush_line.armed) {
      TextColored(gui::GetSuccessVec4(), "%s", brush_line.text.c_str());
      if (!brush_line.warning.empty()) {
        TextColored(gui::GetWarningVec4(), "%s", brush_line.warning.c_str());
      }
    } else {
      TextDisabled("%s", brush_line.text.c_str());
    }
    PopTextWrapPos();
  }

  if (!IsMouseDown(ImGuiMouseButton_Left)) {
    FinishScratchEdit("Paint scratch layout");
    if (scratch_save_status_.ok()) {
      (void)FlushScratchPadIfDirty();
    }
  }

  // --- Status / Error Banner ---
  PushTextWrapPos(0.0f);
  if (!scratch_action_status_.ok()) {
    TextColored(gui::GetErrorVec4(), "Scratch action: %s",
                std::string(scratch_action_status_.message()).c_str());
  } else if (!ui.status_notice.empty()) {
    const auto elapsed =
        std::chrono::steady_clock::now() - ui.status_notice_time;
    if (ui.status_notice_is_error || elapsed < std::chrono::seconds(4)) {
      TextColored(ui.status_notice_is_error ? gui::GetErrorVec4()
                                            : gui::GetSuccessVec4(),
                  "%s", ui.status_notice.c_str());
    } else {
      ui.status_notice.clear();
    }
  }
  PopTextWrapPos();
  if (!scratch_save_status_.ok()) {
    PushTextWrapPos(0.0f);
    TextColored(gui::GetWarningVec4(), "Unsaved scratch layouts: %s",
                std::string(scratch_save_status_.message()).c_str());
    PopTextWrapPos();
    SameLineIfFits(ButtonWidth(tr("Retry scratch save")));
    if (Button(tr("Retry scratch save"))) {
      (void)FlushScratchPadIfDirty();
    }
  }

  // --- Sync Page / Tile16 label buffers ---
  if (const auto& sync_page = current_page();
      ui.synced_page_id != sync_page.id) {
    ui.ReviewStamp(*this, &sync_page, scratch_select_active_,
                   current_mode != EditingMode::MOUSE);
    ui.synced_page_id = sync_page.id;
    ui.selected_pattern_id = 0;
    CopyTextBuf(ScratchWorkspace::JoinTagsCsv(sync_page.tags),
                ui.page_tags.data(), ui.page_tags.size());
    CopyTextBuf(sync_page.notes, ui.page_notes.data(), ui.page_notes.size());
  }
  if (ui.synced_tile_id != current_tile16_) {
    ui.synced_tile_id = current_tile16_;
    if (const auto* lbl = scratch_workspace_.FindTileLabel(current_tile16_);
        lbl != nullptr) {
      CopyTextBuf(lbl->name, ui.tile_name.data(), ui.tile_name.size());
      ui.tile_cat_idx = FindComboIndex(kTileLabelCategories, 8, lbl->category);
      CopyTextBuf(ScratchWorkspace::JoinTagsCsv(lbl->tags), ui.tile_tags.data(),
                  ui.tile_tags.size());
      CopyTextBuf(lbl->notes, ui.tile_notes.data(), ui.tile_notes.size());
    } else {
      ui.tile_name[0] = '\0';
      ui.tile_cat_idx = 0;
      ui.tile_tags[0] = '\0';
      ui.tile_notes[0] = '\0';
    }
  }
  {
    std::string default_book;
    if (dependencies_.project != nullptr &&
        dependencies_.project->project_opened()) {
      if (!dependencies_.project->code_folder.empty()) {
        default_book =
            (std::filesystem::path(dependencies_.project->code_folder) /
             "Data" / "overworld" / "scratch_patterns.json")
                .string();
      } else if (!dependencies_.project->filepath.empty()) {
        default_book = (std::filesystem::path(dependencies_.project->filepath)
                            .parent_path() /
                        "scratch_patterns.json")
                           .string();
      }
    }
    if (default_book != ui.bound_project_dir) {
      ui.bound_project_dir = default_book;
      if (!default_book.empty()) {
        CopyTextBuf(default_book, ui.export_path.data(), ui.export_path.size());
      }
    }
  }

  // --- 5. Collapsible Details & Slot Setup Disclosure Section ---
  if (ui.force_open_drawer) {
    SetNextItemOpen(true, ImGuiCond_Always);
    ui.force_open_drawer = false;
  } else {
    SetNextItemOpen(ui.prefs.details_open, ImGuiCond_Once);
  }
  const bool details_open =
      CollapsingHeader("Details & Slot Setup###ScratchDetailsSetup");
  gui::AutoRegisterLastItem("collapsing", "DetailsAndSlotSetup");
  if (details_open != ui.prefs.details_open) {
    ui.prefs.details_open = details_open;
    PersistPrefsIfBound(ui, scratch_path_);
  }
  if (details_open) {
    if (BeginTabBar("##ScratchDetailsTabs")) {
      // Tab 1: Slot Configuration & Storage
      if (BeginTabItem("Slot & Storage")) {
        if (const auto& name_page = current_page();
            scratch_name_id_ != name_page.id || !IsAnyItemActive()) {
          CopyTextBuf(name_page.name, scratch_name_buffer_.data(),
                      scratch_name_buffer_.size());
          scratch_name_id_ = name_page.id;
        }
        const float apply_w = ButtonWidth("Rename") + style.ItemSpacing.x;
        SetNextItemWidth(std::max(gui::ScaledPx(110.0f),
                                  GetContentRegionAvail().x - apply_w));
        const bool enter_rename = InputText(
            "##DetailsRename", scratch_name_buffer_.data(),
            scratch_name_buffer_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
        SameLine();
        if (enter_rename || Button("Rename##DetailsRenameBtn")) {
          commit_page_rename(scratch_name_buffer_.data());
        }

        if (const auto& resize_page = current_page();
            scratch_resize_id_ != resize_page.id || !IsAnyItemActive()) {
          scratch_resize_dimensions_[0] = resize_page.width;
          scratch_resize_dimensions_[1] = resize_page.height;
          scratch_resize_id_ = resize_page.id;
        }
        const float resize_btn_w = ButtonWidth("Apply") + style.ItemSpacing.x;
        SetNextItemWidth(std::max(
            gui::ScaledPx(110.0f),
            GetContentRegionAvail().x - resize_btn_w - gui::ScaledPx(76.0f)));
        const bool enter_resize = InputInt2(
            "Tiles (W x H)##ScratchResize", scratch_resize_dimensions_.data(),
            ImGuiInputTextFlags_EnterReturnsTrue);
        SameLine();
        if (enter_resize || Button("Apply##ScratchResize")) {
          BeginScratchEdit();
          const auto resize = scratch_workspace_.Resize(
              scratch_resize_dimensions_[0], scratch_resize_dimensions_[1]);
          FinishScratchEdit("Resize scratch layout");
          report(resize.ok() ? RebuildScratchBitmapFromTileData() : resize);
        }

        const bool can_add = pages.size() < ScratchWorkspace::kMaxPages;
        {
          gui::DisabledScope disabled(!can_add);
          if (SmallButton(ICON_MD_CONTENT_COPY " Duplicate Page")) {
            BeginScratchEdit();
            const auto st = scratch_workspace_.AddPage(true);
            FinishScratchEdit("Duplicate scratch layout");
            report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
          }
        }
        SameLineIfFits(SmallButtonWidth(ICON_MD_DELETE " Delete Page"));
        {
          gui::DisabledScope disabled(pages.size() <= 1);
          if (SmallButton(ICON_MD_DELETE " Delete Page")) {
            BeginScratchEdit();
            const auto st = scratch_workspace_.DeletePage();
            FinishScratchEdit("Delete scratch layout");
            scratch_select_active_ = false;
            report(st.ok() ? RebuildScratchBitmapFromTileData() : st);
          }
        }
        SameLineIfFits(
            SmallButtonWidth(ICON_MD_BOOKMARK_ADD " Save Preset..."));
        {
          gui::DisabledScope disabled(!scratch_select_active_ &&
                                      !current_page().in_use);
          if (SmallButton(ICON_MD_BOOKMARK_ADD " Save Preset...")) {
            RequestSavePresetFromScratch();
          }
        }
        SameLineIfFits(SmallButtonWidth("Shape Presets..."));
        if (SmallButton("Shape Presets...")) {
          OpenShapePresetsWindow();
        }
        SameLineIfFits(SmallButtonWidth(ICON_MD_REFRESH " Refresh Preview"));
        if (SmallButton(ICON_MD_REFRESH " Refresh Preview")) {
          ui.override_cache.map.reset();
          report(RebuildScratchBitmapFromTileData());
        }

        Separator();
        {
          const auto& stats_page = current_page();
          TextDisabled("Populated slots: %d / %d (%dx%d)%s",
                       CountPopulatedScratchSlots(stats_page),
                       stats_page.width * stats_page.height, stats_page.width,
                       stats_page.height,
                       stats_page.source_map >= 0
                           ? absl::StrFormat("  |  Source map: $%02X",
                                             stats_page.source_map)
                                 .c_str()
                           : "");
        }
        if (!scratch_path_.empty()) {
          TextDisabled("Scratch file: %s", scratch_path_.string().c_str());
        }

        SetNextItemWidth(-1.0f);
        InputTextWithHint(
            "##PageCategory", "Material/category (sand, cliff, grass...)",
            ui.page_category_buf.data(), ui.page_category_buf.size());
        SetNextItemWidth(-1.0f);
        InputTextWithHint("##PageBiome", "Biome id (lyra_std, abyss_...)",
                          ui.page_biome_buf.data(), ui.page_biome_buf.size());
        SetNextItemWidth(-1.0f);
        InputTextWithHint("##PageTags", "Layout tags (csv)",
                          ui.page_tags.data(), ui.page_tags.size());
        SetNextItemWidth(-1.0f);
        InputTextWithHint("##PageNotes",
                          "Layout notes / design rules for agents & team",
                          ui.page_notes.data(), ui.page_notes.size());
        if (SmallButton(ICON_MD_CHECK " Apply Page Notes")) {
          BeginScratchEdit();
          auto st =
              scratch_workspace_.SetPageCategory(ui.page_category_buf.data());
          if (st.ok()) {
            st = scratch_workspace_.SetPageBiomeId(ui.page_biome_buf.data());
          }
          if (st.ok()) {
            st = scratch_workspace_.SetPageMetadata(
                ScratchWorkspace::ParseTagsCsv(ui.page_tags.data()),
                ui.page_notes.data());
          }
          FinishScratchEdit("Update scratch layout metadata");
          report(st);
          if (st.ok()) {
            (void)FlushScratchPadIfDirty();
          }
        }
        EndTabItem();
      }

      // Tab 2: Raw Tile IDs Dump
      if (BeginTabItem("Raw Tile IDs")) {
        if (scratch_select_active_) {
          Checkbox("Selection only##RawTileSelOnly",
                   &ui.raw_dump_selection_only);
          SameLineIfFits(SmallButtonWidth(ICON_MD_CONTENT_COPY " Copy Hex"));
        } else {
          ui.raw_dump_selection_only = false;
        }
        const std::string dump = FormatScratchRawTileIdsDump(
            current_page(),
            ui.raw_dump_selection_only && scratch_select_active_,
            static_cast<int>(scratch_select_min_.x),
            static_cast<int>(scratch_select_min_.y),
            static_cast<int>(scratch_select_max_.x),
            static_cast<int>(scratch_select_max_.y));
        if (SmallButton(ICON_MD_CONTENT_COPY " Copy Hex")) {
          SetClipboardText(dump.c_str());
          report(absl::OkStatus(), "Copied raw Tile16 hex grid to clipboard");
        }
        BeginChild("##ScratchRawTileIds", ImVec2(0.0f, gui::ScaledPx(110.0f)),
                   ImGuiChildFlags_Borders,
                   ImGuiWindowFlags_HorizontalScrollbar);
        TextUnformatted(dump.c_str());
        EndChild();
        EndTabItem();
      }

      // Tab 3: Sub-region Pattern Labels
      if (BeginTabItem(absl::StrFormat("Patterns (%zu)###ScratchPatTab",
                                       current_page().patterns.size())
                           .c_str())) {
        const auto& pat_page = current_page();
        const int rx = scratch_select_active_
                           ? static_cast<int>(scratch_select_min_.x)
                           : 0;
        const int ry = scratch_select_active_
                           ? static_cast<int>(scratch_select_min_.y)
                           : 0;
        const int rw = scratch_select_active_
                           ? static_cast<int>(scratch_select_max_.x -
                                              scratch_select_min_.x) +
                                 1
                           : pat_page.width;
        const int rh = scratch_select_active_
                           ? static_cast<int>(scratch_select_max_.y -
                                              scratch_select_min_.y) +
                                 1
                           : pat_page.height;
        TextDisabled(scratch_select_active_
                         ? "Target rect: selection (%d,%d) %dx%d"
                         : "Target rect: full layout (0,0) %dx%d (right-drag "
                           "to select sub-region)",
                     scratch_select_active_ ? rx : rw,
                     scratch_select_active_ ? ry : rh, rw, rh);

        const float role_w = gui::ScaledPx(105.0f);
        const float pat_name_w = std::max(
            gui::ScaledPx(110.0f),
            std::min(gui::ScaledPx(160.0f),
                     GetContentRegionAvail().x - role_w - style.ItemSpacing.x));
        SetNextItemWidth(pat_name_w);
        InputTextWithHint("##PatName", "Pattern name (e.g. sand_grass_nw)",
                          ui.pattern_name.data(), ui.pattern_name.size());
        SameLine();
        SetNextItemWidth(std::max(role_w, GetContentRegionAvail().x));
        Combo("##PatRole", &ui.pattern_role_idx, kPatternRoles, 6);

        SetNextItemWidth(-1.0f);
        InputTextWithHint("##PatTags", "Tags (csv, e.g. lyra_sea, shoreline)",
                          ui.pattern_tags.data(), ui.pattern_tags.size());
        SetNextItemWidth(-1.0f);
        InputTextWithHint("##PatNotes",
                          "Placement / corner spacing rules for agents & team",
                          ui.pattern_notes.data(), ui.pattern_notes.size());

        const bool editing_existing =
            (ui.selected_pattern_id != 0 &&
             scratch_workspace_.FindPattern(ui.selected_pattern_id) != nullptr);
        if (Button(editing_existing ? ICON_MD_SAVE " Update Pattern"
                                    : ICON_MD_ADD_BOX " Label Pattern")) {
          ScratchPatternAnnotation pat;
          pat.id = ui.selected_pattern_id;
          pat.name = ui.pattern_name.data();
          pat.role = kPatternRoles[std::clamp(ui.pattern_role_idx, 0, 5)];
          pat.tags = ScratchWorkspace::ParseTagsCsv(ui.pattern_tags.data());
          pat.notes = ui.pattern_notes.data();
          if (editing_existing && !scratch_select_active_) {
            const auto* prev =
                scratch_workspace_.FindPattern(ui.selected_pattern_id);
            pat.x = prev->x;
            pat.y = prev->y;
            pat.width = prev->width;
            pat.height = prev->height;
          } else {
            pat.x = rx;
            pat.y = ry;
            pat.width = rw;
            pat.height = rh;
          }
          BeginScratchEdit();
          absl::Status st;
          if (editing_existing) {
            st = scratch_workspace_.UpdatePattern(pat);
          } else {
            auto added = scratch_workspace_.AddPattern(std::move(pat));
            st = added.status();
            if (added.ok()) {
              ui.selected_pattern_id = *added;
            }
          }
          FinishScratchEdit(editing_existing ? "Update scratch pattern label"
                                             : "Add scratch pattern label");
          report(st);
          if (st.ok()) {
            (void)FlushScratchPadIfDirty();
          }
        }
        if (editing_existing) {
          SameLine();
          if (Button("New...")) {
            ui.selected_pattern_id = 0;
            ui.pattern_name[0] = '\0';
            ui.pattern_tags[0] = '\0';
            ui.pattern_notes[0] = '\0';
          }
        }

        if (const auto& list_page = current_page();
            !list_page.patterns.empty()) {
          Separator();
          if (BeginChild("##ScratchPatList", ImVec2(0.0f, gui::ScaledPx(96.0f)),
                         ImGuiChildFlags_Borders)) {
            uint64_t pending_delete = 0;
            for (const auto& pat : list_page.patterns) {
              gui::IdScope pid(static_cast<int>(pat.id));
              const bool sel = (pat.id == ui.selected_pattern_id);
              const std::string lbl = absl::StrFormat(
                  "%s [%s] (%dx%d @ %d,%d)", pat.name.c_str(),
                  pat.role.empty() ? "pattern" : pat.role.c_str(), pat.width,
                  pat.height, pat.x, pat.y);
              if (Selectable(lbl.c_str(), sel,
                             ImGuiSelectableFlags_AllowOverlap)) {
                if (ui.formation_dest_mode)
                  disarm_stamp();
                ui.selected_pattern_id = pat.id;
                CopyTextBuf(pat.name, ui.pattern_name.data(),
                            ui.pattern_name.size());
                ui.pattern_role_idx =
                    FindComboIndex(kPatternRoles, 6, pat.role);
                CopyTextBuf(ScratchWorkspace::JoinTagsCsv(pat.tags),
                            ui.pattern_tags.data(), ui.pattern_tags.size());
                CopyTextBuf(pat.notes, ui.pattern_notes.data(),
                            ui.pattern_notes.size());
              }
              const char* action = ui.formation_dest_mode ? "Select" : "Brush";
              const float pat_actions_w =
                  CalcTextSize(action).x + style.FramePadding.x * 2.0f +
                  GetFrameHeight() + style.ItemSpacing.x * 2.0f;
              SameLine(std::max(gui::ScaledPx(140.0f),
                                GetContentRegionAvail().x - pat_actions_w));
              if (SmallButton(action)) {
                if (ui.formation_dest_mode) {
                  disarm_stamp();
                  ui.selected_pattern_id = pat.id;
                } else {
                  const auto brush = list_page.PatternAsBrush(pat);
                  ui.selected_pattern_id = pat.id;
                  if (!arm_destination(pat.name, pat.id, brush)) {
                    SetSelectionBrush(brush);
                    ActivateScratchTerrain();
                    ui.RememberStamp(*this, list_page.id, pat.id, brush);
                  }
                }
                scratch_select_active_ = true;
                scratch_select_min_ = ImVec2(static_cast<float>(pat.x),
                                             static_cast<float>(pat.y));
                scratch_select_max_ =
                    ImVec2(static_cast<float>(pat.x + pat.width - 1),
                           static_cast<float>(pat.y + pat.height - 1));
              }
              SameLine();
              if (gui::CenteredIconButton(ICON_MD_DELETE "##DeletePattern",
                                          GetFrameHeight())) {
                pending_delete = pat.id;
              }
            }
            if (pending_delete != 0) {
              BeginScratchEdit();
              const auto st = scratch_workspace_.RemovePattern(pending_delete);
              FinishScratchEdit("Remove scratch pattern label");
              if (st.ok() && ui.selected_pattern_id == pending_delete) {
                ui.selected_pattern_id = 0;
              }
              report(st);
              if (st.ok()) {
                (void)FlushScratchPadIfDirty();
              }
            }
            EndChild();
          }
        }
        EndTabItem();
      }

      // Tab 4: Labeled Tile16 Dictionary
      if (BeginTabItem(
              absl::StrFormat("Tile16 Labels (%zu)###ScratchLblTab",
                              scratch_workspace_.state().tile_labels.size())
                  .c_str())) {
        Text("Active Tile16: $%03X (%d)", current_tile16_, current_tile16_);
        SameLineIfFits(
            CalcTextSize("(right-click any scratch cell to pick)").x);
        TextDisabled("(right-click any scratch cell to pick)");

        const float cat_w = gui::ScaledPx(105.0f);
        const float tile_lbl_w = std::max(
            gui::ScaledPx(110.0f),
            std::min(gui::ScaledPx(150.0f),
                     GetContentRegionAvail().x - cat_w - style.ItemSpacing.x));
        SetNextItemWidth(tile_lbl_w);
        InputTextWithHint("##TileLblName", "Label (e.g. sand_grass_edge_n)",
                          ui.tile_name.data(), ui.tile_name.size());
        SameLine();
        SetNextItemWidth(std::max(cat_w, GetContentRegionAvail().x));
        Combo("##TileLblCat", &ui.tile_cat_idx, kTileLabelCategories, 8);

        SetNextItemWidth(-1.0f);
        InputTextWithHint("##TileLblTags", "Tags (csv)", ui.tile_tags.data(),
                          ui.tile_tags.size());
        SetNextItemWidth(-1.0f);
        InputTextWithHint("##TileLblNotes",
                          "Adjacency / collision / usage notes",
                          ui.tile_notes.data(), ui.tile_notes.size());

        if (Button(ICON_MD_LABEL " Save Tile16 Label")) {
          ScratchTileLabel lbl;
          lbl.tile_id = current_tile16_;
          lbl.name = ui.tile_name.data();
          lbl.category =
              kTileLabelCategories[std::clamp(ui.tile_cat_idx, 0, 7)];
          lbl.tags = ScratchWorkspace::ParseTagsCsv(ui.tile_tags.data());
          lbl.notes = ui.tile_notes.data();
          lbl.source_map = current_map_;
          BeginScratchEdit();
          const auto st = scratch_workspace_.SetTileLabel(std::move(lbl));
          FinishScratchEdit("Label Tile16 in scratch dictionary");
          report(st);
          if (st.ok()) {
            (void)FlushScratchPadIfDirty();
          }
        }
        if (scratch_workspace_.FindTileLabel(current_tile16_) != nullptr) {
          SameLine();
          if (Button(ICON_MD_DELETE " Remove Label")) {
            BeginScratchEdit();
            scratch_workspace_.RemoveTileLabel(current_tile16_);
            FinishScratchEdit("Remove Tile16 label");
            ui.tile_name[0] = '\0';
            ui.tile_tags[0] = '\0';
            ui.tile_notes[0] = '\0';
            (void)FlushScratchPadIfDirty();
          }
        }

        if (!scratch_workspace_.state().tile_labels.empty()) {
          Separator();
          SetNextItemWidth(-1.0f);
          InputTextWithHint("##TileLblFilter",
                            ICON_MD_SEARCH " Filter labeled Tile16s...",
                            ui.tile_filter.data(), ui.tile_filter.size());
          const std::string filt =
              absl::AsciiStrToLower(std::string_view(ui.tile_filter.data()));
          if (BeginChild("##ScratchTileLblList",
                         ImVec2(0.0f, gui::ScaledPx(96.0f)),
                         ImGuiChildFlags_Borders)) {
            for (const auto& [tid, lbl] :
                 scratch_workspace_.state().tile_labels) {
              const std::string row = absl::StrFormat(
                  "$%03X  %s  [%s]", tid, lbl.name.c_str(),
                  lbl.category.empty() ? "tile" : lbl.category.c_str());
              if (!filt.empty() &&
                  absl::AsciiStrToLower(row).find(filt) == std::string::npos) {
                continue;
              }
              if (Selectable(row.c_str(), tid == current_tile16_)) {
                RequestTile16Selection(tid);
              }
            }
            EndChild();
          }
        }
        EndTabItem();
      }

      // Tab 5: Agent-Readable Pattern Book Export / Import
      if (BeginTabItem("Pattern Book")) {
        // ---- Formation destination (read-only check; manual painting stays
        // available and unchanged) ----
        if (Checkbox("Destination mode", &ui.formation_dest_mode)) {
          disarm_stamp();
          ui.formation_dest_choice = 0;
          ++ui.formation_generation;
        }
        if (IsItemHovered()) {
          SetTooltip("%s",
                     "On: clicking a Stamps chip selects the formation without "
                     "loading a brush. The check below must verify every cell "
                     "the destination before it can be loaded. Turn off to "
                     "resume your previous brush mode.");
        }
        if (ui.formation_dest_mode) {
          const ScratchPage& fpage = current_page();
          const auto* fpat =
              scratch_workspace_.FindPattern(ui.selected_pattern_id);
          const std::vector<int> dest_ids = formation_dests();
          ui.formation_dest_choice =
              std::clamp(ui.formation_dest_choice, 0,
                         static_cast<int>(dest_ids.size()) - 1);
          std::string combo_label =
              ui.formation_dest_choice == 0
                  ? absl::StrFormat("Current map $%02X", current_map_)
                  : absl::StrFormat("$%02X",
                                    dest_ids[ui.formation_dest_choice]);
          SetNextItemWidth(-1.0f);
          if (BeginCombo("##FormationDest", combo_label.c_str())) {
            for (int i = 0; i < static_cast<int>(dest_ids.size()); ++i) {
              const std::string label =
                  i == 0 ? absl::StrFormat("Current map $%02X", current_map_)
                         : absl::StrFormat("$%02X", dest_ids[i]);
              if (Selectable(label.c_str(), i == ui.formation_dest_choice)) {
                if (i != ui.formation_dest_choice)
                  disarm_stamp();
                ui.formation_dest_choice = i;
              }
            }
            EndCombo();
          }
          const int dest_screen = dest_ids[ui.formation_dest_choice];
          const int source_screen = fpage.source_map;
          if (SmallButton("Build donor + destination")) {
            // Explicit user action; may evict other cached maps (LRU of 8).
            if (source_screen >= 0)
              (void)overworld_.EnsureMapBuilt(source_screen);
            (void)overworld_.EnsureMapBuilt(dest_screen);
            ++ui.formation_generation;
          }
          SameLine();
          if (SmallButton("Re-check"))
            ++ui.formation_generation;
          const std::string gate = refresh_formation_check();
          if (!gate.empty()) {
            if (fpat == nullptr) {
              TextDisabled("%s", gate.c_str());
            } else {
              TextWrapped("%s", gate.c_str());
            }
          } else {
            TileBrush fbrush = fpage.PatternAsBrush(*fpat);
            const formation::Check& chk = *ui.formation_check;
            TextWrapped("%s", absl::StrFormat("%s  %dx%d", fpat->name,
                                              fpat->width, fpat->height)
                                  .c_str());
            if (!chk.ok) {
              PushTextWrapPos(0);
              TextColored(gui::GetWarningVec4(), "%s", chk.error.c_str());
              PopTextWrapPos();
            } else {
              TextWrapped("%s", absl::StrFormat(
                                    "%d verified, %d blocked, %d unresolved, "
                                    "%d empty",
                                    chk.verified, chk.blocked, chk.unresolved,
                                    chk.empty)
                                    .c_str());
              const float gap = GetStyle().ItemSpacing.x;
              const float available = GetContentRegionAvail().x;
              const float half = (available - gap) * 0.5f;
              const float width = 16.0f * chk.width;
              const bool paired =
                  half >=
                  std::max(width * 2.0f, CalcTextSize("Destination $FF").x);
              const float column = paired ? half : available;
              const float px =
                  std::min(4.0f, std::max(1.0f, std::floor(column / width)));
              const float cell = 16.0f * px;
              ImDrawList* dl = GetWindowDrawList();
              const auto draw_grid = [&](const char* title, bool dest) {
                BeginGroup();
                Text("%s $%02X", title, dest ? dest_screen : source_screen);
                const ImVec2 o = GetCursorScreenPos();
                for (const auto& c : chk.cells) {
                  const ImVec2 co(o.x + c.dx * cell, o.y + c.dy * cell);
                  if (c.result == formation::CellResult::kEmpty) {
                    dl->AddRect(
                        co, ImVec2(co.x + cell, co.y + cell),
                        // yaze-lint: allow-color: Preview contrast over game art.
                        IM_COL32(70, 70, 70, 255));
                    continue;
                  }
                  if (c.has_pixels) {
                    const auto& pxs = dest ? c.dest_px : c.source_px;
                    for (int y = 0; y < 16; ++y)
                      for (int x = 0; x < 16; ++x) {
                        const auto& p = pxs[y * 16 + x];
                        const ImU32 col =
                            (p.index & 0x0F) == 0
                                // yaze-lint: allow-color: Preview contrast over game art.
                                ? IM_COL32(35, 35, 35, 255)
                                // yaze-lint: allow-color: Source pixels.
                                : IM_COL32(p.r, p.g, p.b, 255);
                        dl->AddRectFilled(
                            ImVec2(co.x + x * px, co.y + y * px),
                            ImVec2(co.x + (x + 1) * px, co.y + (y + 1) * px),
                            col);
                      }
                  }
                  if (dest && c.result != formation::CellResult::kVerified) {
                    const ImU32 edge =
                        c.result == formation::CellResult::kBlocked
                            // yaze-lint: allow-color: Preview contrast over game art.
                            ? IM_COL32(230, 60, 60, 255)
                            // yaze-lint: allow-color: Preview contrast over game art.
                            : IM_COL32(230, 160, 40, 255);
                    const bool first =
                        chk.first_failure == c.dy * chk.width + c.dx;
                    const bool hover = IsMouseHoveringRect(
                        co, ImVec2(co.x + cell, co.y + cell));
                    // yaze-lint: allow-tooltip: Item hover exposes clipped details.
                    if (hover && BeginTooltip()) {
                      PushTextWrapPos(GetFontSize() * 26.0f);
                      TextUnformatted(c.reason.c_str());
                      PopTextWrapPos();
                      EndTooltip();
                    }
                    if (!first && !hover) {
                      const float mark = std::max(3.0f, px * 2.0f);
                      dl->AddTriangleFilled(co, ImVec2(co.x + mark, co.y),
                                            ImVec2(co.x, co.y + mark), edge);
                      continue;
                    }
                    for (int q = 0; q < 4; ++q) {
                      if (!c.quadrant_bad[q] &&
                          c.result == formation::CellResult::kBlocked)
                        continue;
                      const ImVec2 qo(co.x + (q & 1) * 8 * px,
                                      co.y + (q >> 1) * 8 * px);
                      dl->AddRect(qo, ImVec2(qo.x + 8 * px, qo.y + 8 * px),
                                  edge, 0.0f, 1.0f);
                    }
                  }
                }
                Dummy(ImVec2(std::max(column, chk.width * cell),
                             chk.height * cell));
                EndGroup();
              };
              const bool scroll = width > available;
              if (!scroll || BeginChild("##formation_scroll",
                                        ImVec2(0, gui::ScaledPx(320.0f)),
                                        ImGuiChildFlags_None,
                                        ImGuiWindowFlags_HorizontalScrollbar)) {
                draw_grid("Donor", false);
                if (paired)
                  SameLine(0.0f, gap);
                draw_grid("Destination", true);
              }
              if (scroll)
                EndChild();
              if (chk.first_failure >= 0) {
                const auto& fc = chk.cells[chk.first_failure];
                PushTextWrapPos(0);
                TextColored(
                    fc.result == formation::CellResult::kBlocked
                        ? gui::GetErrorVec4()
                        : gui::GetWarningVec4(),
                    "%s",
                    absl::StrFormat("First failure: cell (%d,%d) Tile16 $%03X",
                                    fc.dx, fc.dy, fc.tile16)
                        .c_str());
                PopTextWrapPos();
                TextWrapped("%s", fc.reason.c_str());
              }
              TextWrapped(
                  "Keep one tile inside the page. The cursor checks the "
                  "border.");
              BeginDisabled(!chk.placeable());
              if (Button("Arm verified brush (cursor-checked paste)")) {
                arm_checked_stamp(*fpat, fbrush, dest_screen);
              }
              EndDisabled();
              if (!chk.placeable() &&
                  IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                SetTooltip("%s",
                           "Disabled until every cell is verified on "
                           "the destination. Arming never pastes: each "
                           "paste re-verifies the exact footprint, "
                           "one-tile border and page at the cursor.");
              }
            }
            if (verified_formation_active()) {
              const std::string vs = verified_formation_status();
              TextWrapped("%s", ("Verified brush armed. " + vs).c_str());
            }
            if (Button("Load raw Tile16 brush (manual, unverified)")) {
              auto validated = TilePaintingManager::CreateBrushFromTiles(
                  fbrush.width, fbrush.height, fbrush.tile_ids);
              if (validated.ok()) {
                SetSelectionBrush(*validated);
                ActivateScratchTerrain();
                ui.RememberStamp(*this, fpage.id, fpat->id, *validated);
                current_mode = EditingMode::DRAW_TILE;
                ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
                report(absl::OkStatus(),
                       "Loaded raw Tile16 brush (unverified, manual).");
              } else {
                report(validated.status());
              }
            }
          }
        }
        Separator();
        TextUnformatted("Agent-Readable Project Pattern Book JSON:");
        SetNextItemWidth(-1.0f);
        InputTextWithHint("##PatternBookPath",
                          "Path to scratch_patterns.json...",
                          ui.export_path.data(), ui.export_path.size());
        if (Button(ICON_MD_FILE_UPLOAD " Export Pattern Book")) {
          const auto st = scratch_workspace_.ExportPatternBook(
              std::filesystem::path(ui.export_path.data()));
          if (st.ok()) {
            ui.export_status =
                absl::StrFormat("Exported %zu Tile16 labels & layouts to %s",
                                scratch_workspace_.state().tile_labels.size(),
                                ui.export_path.data());
            ui.export_status_is_error = false;
          } else {
            ui.export_status = std::string(st.message());
            ui.export_status_is_error = true;
          }
        }
        SameLineIfFits(ButtonWidth(ICON_MD_FILE_DOWNLOAD " Import / Merge"));
        if (Button(ICON_MD_FILE_DOWNLOAD " Import / Merge")) {
          const auto count_stamps = [&]() {
            size_t total = 0;
            for (const auto& p : scratch_workspace_.state().pages)
              total += p.patterns.size();
            return total;
          };
          const size_t before_pages = pages.size();
          const size_t before_stamps = count_stamps();
          const size_t before_labels =
              scratch_workspace_.state().tile_labels.size();
          BeginScratchEdit();
          const auto st = scratch_workspace_.ImportPatternBook(
              std::filesystem::path(ui.export_path.data()));
          FinishScratchEdit("Import pattern book into scratch workspace");
          if (st.ok()) {
            ui.region_page = 0;
            ui.formation_check.reset();
            const auto saved = FlushScratchPadIfDirty();
            ui.export_status =
                saved.ok() ? absl::StrFormat(
                                 "Added %d pages, %d brushes and %d labels.",
                                 pages.size() - before_pages,
                                 count_stamps() - before_stamps,
                                 scratch_workspace_.state().tile_labels.size() -
                                     before_labels)
                           : absl::StrCat("Imported in memory. Save failed. ",
                                          saved.message());
            ui.export_status_is_error = !saved.ok();
            ui.synced_page_id = 0;
            ui.synced_tile_id = -1;
            report(RebuildScratchBitmapFromTileData());
          } else {
            ui.export_status = std::string(st.message());
            ui.export_status_is_error = true;
          }
        }
        if (!ui.export_status.empty()) {
          PushTextWrapPos(0);
          TextColored(ui.export_status_is_error ? gui::GetErrorVec4()
                                                : gui::GetSuccessVec4(),
                      "%s", ui.export_status.c_str());
          PopTextWrapPos();
        }
        EndTabItem();
      }
      EndTabBar();
    }
  }

  if (in_split_pane) {
    EndChild();
  }
  return absl::OkStatus();
}

void OverworldEditor::DrawScratchSpaceEdits() {
  const auto cursor = ScratchMousePosition(scratch_canvas_);
  const int x = static_cast<int>(std::floor(cursor.x / 16.0f));
  const int y = static_cast<int>(std::floor(cursor.y / 16.0f));
  auto& page = scratch_workspace_.current();
  if (x < 0 || y < 0 || x >= page.width || y >= page.height ||
      current_tile16_ < 0 || current_tile16_ > 0xFFFF) {
    return;
  }
  if (page.in_use && page.tile_data[x][y] == current_tile16_) {
    return;
  }
  if (scratch_workspace_.Stamp({1, 1, {current_tile16_}}, x, y).ok()) {
    MarkScratchSpaceDirty();
    UpdateScratchBitmapTile(x, y, current_tile16_);
  }
}

void OverworldEditor::DrawScratchSpacePattern() {
  if (!dependencies_.shared_clipboard ||
      !dependencies_.shared_clipboard->has_overworld_tile16) {
    return;
  }
  const auto& clipboard = *dependencies_.shared_clipboard;
  const auto cursor = ScratchMousePosition(scratch_canvas_);
  BeginScratchEdit();
  const auto status = scratch_workspace_.Stamp(
      {clipboard.overworld_width, clipboard.overworld_height,
       clipboard.overworld_tile16_ids},
      static_cast<int>(std::floor(cursor.x / 16.0f)),
      static_cast<int>(std::floor(cursor.y / 16.0f)));
  FinishScratchEdit("Stamp scratch layout");
  if (status.ok()) {
    (void)RebuildScratchBitmapFromTileData();
  } else {
    status_ = status;
  }
}

void OverworldEditor::UpdateScratchBitmapTile(int tile_x, int tile_y,
                                              int tile_id) {
  const auto& page = scratch_workspace_.current();
  auto& ui = ScratchUiStateFor(this);
  int render_map_id = current_map_;
  const zelda3::OverworldMap* preview_map = ResolveScratchPreviewMap(
      page, overworld_, current_map_, IsProjectTerrainMap(current_map_),
      all_gfx_loaded_, &ui.override_cache, &render_map_id);
  if (TileBrush::IsTransparent(tile_id)) {
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        scratch_bitmap_.WriteToPixel(
            (tile_y * 16 + y) * scratch_bitmap_.width() + tile_x * 16 + x, 0);
      }
    }
  } else {
    const auto tile =
        ExtractActiveMapTile16Pixels(preview_map, tile16_blockset_, tile_id);
    if (tile.size() != 16 * 16) {
      return;
    }
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        scratch_bitmap_.WriteToPixel(
            (tile_y * 16 + y) * scratch_bitmap_.width() + tile_x * 16 + x,
            tile[y * 16 + x]);
      }
    }
  }
  scratch_bitmap_.set_modified(true);
  if (all_gfx_loaded_) {
    gfx::Arena::Get().QueueTextureCommand(
        scratch_bitmap_.texture() ? gfx::Arena::TextureCommandType::UPDATE
                                  : gfx::Arena::TextureCommandType::CREATE,
        &scratch_bitmap_);
  }
  scratch_preview_map_ = render_map_id;
  scratch_preview_revision_ =
      ScratchPreviewRevision(page, tile16_blockset_, preview_map, render_map_id,
                             map_blockset_loaded_, all_gfx_loaded_);
}

absl::Status OverworldEditor::SaveCurrentSelectionIntoActiveScratchPage() {
  if (tile_painting_ && tile_painting_->destination_brush_active())
    return absl::FailedPreconditionError(
        "Right-drag a map selection first. A matching brush varies by page.");
  TileBrush captured;
  if (const auto* brush =
          tile_painting_ ? tile_painting_->selection_brush() : nullptr;
      brush != nullptr && brush->valid()) {
    captured = *brush;
  } else if (tile_painting_) {
    ASSIGN_OR_RETURN(captured, tile_painting_->CreateBrushFromSelection());
  } else {
    return absl::FailedPreconditionError("Select an overworld rectangle first");
  }
  BeginScratchEdit();
  const auto& cur = scratch_workspace_.current();
  const std::string pat_name =
      absl::StrFormat("map_%02X_stamp_%llu", std::max(0, current_map_),
                      static_cast<unsigned long long>(cur.next_pattern_id));
  auto placed =
      scratch_workspace_.CaptureIntoCurrentPage(captured, pat_name, "stamp");
  if (placed.ok() && terrain_catalog_.has_value()) {
    const auto index = terrain_catalog_->IndexByTileId();
    std::map<std::string, int> tag_votes;
    for (int id : captured.tile_ids) {
      if (TileBrush::IsTransparent(id)) {
        continue;
      }
      if (auto it = index.find(id); it != index.end()) {
        for (const auto& tag : it->second.tags) {
          ++tag_votes[tag];
        }
      }
    }
    std::string best_tag;
    int best_count = 0;
    for (const auto& [tag, count] : tag_votes) {
      if (count > best_count) {
        best_count = count;
        best_tag = tag;
      }
    }
    if (!best_tag.empty() && scratch_workspace_.current().category.empty()) {
      (void)scratch_workspace_.SetPageCategory(best_tag);
      auto tags = scratch_workspace_.current().tags;
      if (std::find(tags.begin(), tags.end(), best_tag) == tags.end()) {
        tags.push_back(best_tag);
        (void)scratch_workspace_.SetPageMetadata(
            tags, scratch_workspace_.current().notes);
      }
    }
  }
  FinishScratchEdit("Pack selection into active scratch page");
  RETURN_IF_ERROR(placed.status());
  scratch_select_active_ = true;
  scratch_select_min_ = ImVec2(static_cast<float>(placed->first),
                               static_cast<float>(placed->second));
  scratch_select_max_ =
      ImVec2(static_cast<float>(placed->first + captured.width - 1),
             static_cast<float>(placed->second + captured.height - 1));
  RETURN_IF_ERROR(RebuildScratchBitmapFromTileData());
  return FlushScratchPadIfDirty();
}

absl::Status OverworldEditor::SaveCurrentSelectionToScratch() {
  if (tile_painting_ && tile_painting_->destination_brush_active())
    return absl::FailedPreconditionError(
        "Right-drag a map selection first. A matching brush varies by page.");
  TileBrush captured;
  if (const auto* brush =
          tile_painting_ ? tile_painting_->selection_brush() : nullptr;
      brush != nullptr && brush->valid()) {
    captured = *brush;
  } else if (tile_painting_) {
    ASSIGN_OR_RETURN(captured, tile_painting_->CreateBrushFromSelection());
  } else {
    return absl::FailedPreconditionError("Select an overworld rectangle first");
  }
  BeginScratchEdit();
  const auto status = scratch_workspace_.Capture(captured, current_map_);
  if (status.ok() && terrain_catalog_.has_value()) {
    const auto index = terrain_catalog_->IndexByTileId();
    std::map<std::string, int> tag_votes;
    for (int id : captured.tile_ids) {
      if (TileBrush::IsTransparent(id)) {
        continue;
      }
      if (auto it = index.find(id); it != index.end()) {
        for (const auto& tag : it->second.tags) {
          ++tag_votes[tag];
        }
      }
    }
    std::string best_tag;
    int best_count = 0;
    for (const auto& [tag, count] : tag_votes) {
      if (count > best_count) {
        best_count = count;
        best_tag = tag;
      }
    }
    if (!best_tag.empty()) {
      (void)scratch_workspace_.SetPageCategory(best_tag);
      std::vector<std::string> tags = {best_tag};
      (void)scratch_workspace_.SetPageMetadata(tags, "");
    }
  }
  FinishScratchEdit("Capture map selection in scratch layout");
  RETURN_IF_ERROR(status);
  scratch_select_active_ = false;
  RETURN_IF_ERROR(RebuildScratchBitmapFromTileData());
  return FlushScratchPadIfDirty();
}

absl::Status OverworldEditor::LoadScratchToSelection() {
  const auto& page = scratch_workspace_.current();
  if (!page.in_use) {
    return absl::FailedPreconditionError("Scratch layout is empty");
  }
  const auto brush = page.AsBrush();
  if (overworld_.is_loaded() &&
      std::any_of(brush.tile_ids.begin(), brush.tile_ids.end(), [this](int id) {
        return !TileBrush::IsTransparent(id) &&
               id >= static_cast<int>(overworld_.tiles16().size());
      })) {
    return absl::FailedPreconditionError(
        "Scratch layout references Tile16 IDs absent from this ROM");
  }
  if (ScratchTerrainBlocked())
    return absl::FailedPreconditionError(
        "Finish the Plan Art gesture or review first.");
  SetSelectionBrush(brush);
  ActivateScratchTerrain();
  return absl::OkStatus();
}

absl::Status OverworldEditor::ClearScratchSpace() {
  BeginScratchEdit();
  scratch_workspace_.Clear();
  FinishScratchEdit("Clear scratch layout");
  scratch_select_active_ = false;
  ClearSelectionBrush();
  RETURN_IF_ERROR(RebuildScratchBitmapFromTileData());
  return FlushScratchPadIfDirty();
}

}  // namespace yaze::editor
