#define IMGUI_DEFINE_MATH_OPERATORS
#include "app/editor/graphics/pixel_editor_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <queue>
#include <set>

#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/focused_tile_edit.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/graphics_undo_actions.h"
#include "app/editor/graphics/graphics_usage_palette.h"
#include "app/editor/graphics/palette_controls_panel.h"
#include "app/editor/graphics/palette_controls_panel_internal.h"
#include "app/editor/graphics/pixel_index_command.h"
#include "app/editor/graphics/sheet_png_transfer.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/sheet_role.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "app/gui/animation/animator.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/color.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/panel_splitter.h"
#include "app/gui/widgets/themed_widgets.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "app/platform/sdl_compat.h"
#include "core/custom_gfx_manifest.h"
#include "core/graphics_sheet_labels.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/hex.h"
#include "util/image_clipboard.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_png.h"

namespace yaze {
namespace editor {

namespace {

struct SheetRoleInfo {
  const char* badge;
  const char* full_name;
  gfx::SheetRole role;
};

std::string ToLowerAscii(std::string_view input) {
  std::string out(input);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

bool ContainsAscii(std::string_view haystack, std::string_view needle) {
  return ToLowerAscii(haystack).find(ToLowerAscii(needle)) != std::string::npos;
}

SheetRoleInfo RoleInfoFromSheetRole(gfx::SheetRole role, uint16_t sheet_id) {
  switch (role) {
    case gfx::SheetRole::kOverworldMain:
      return {"OW", "Overworld Main", role};
    case gfx::SheetRole::kOverworldGfx:
      return {"OW", "Overworld Terrain", role};
    case gfx::SheetRole::kOverworldAreaAux1:
    case gfx::SheetRole::kOverworldAreaAux2:
      return {"OW", "Overworld Aux", role};
    case gfx::SheetRole::kOverworldAnimated:
      return {"Anim", "Animated Tiles", role};
    case gfx::SheetRole::kSpriteAux1:
      return {"Sprite", "Sprite / Actor", role};
    case gfx::SheetRole::kHud:
      return {"HUD", "HUD / Font / Menu", role};
    case gfx::SheetRole::kDungeonMain:
      return {"Wall", "Dungeon Wall / Floor", role};
    case gfx::SheetRole::kUnclassified:
    default:
      if (sheet_id >= 0xDF && sheet_id <= 0xFE) {
        return {"Custom", "Isolated OOSG Sheet ($DF-$FE)",
                gfx::SheetRole::kUnclassified};
      }
      return {"Custom", "Custom Sheet", gfx::SheetRole::kUnclassified};
  }
}

SheetRoleInfo ResolveActiveSheetRole(
    const GraphicsEditorState& state, const GraphicsScratchView* scratch_view,
    const GraphicsScratchAsset* scratch,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* associations) {
  if (scratch != nullptr) {
    if (scratch_view != nullptr &&
        scratch_view->BindingFor(scratch->id) != nullptr) {
      return {"Custom", "Custom Manifest Asset", gfx::SheetRole::kUnclassified};
    }
    const auto* src = state.SourceTarget();
    if ((src != nullptr && src->is_4bpp_preview) ||
        (scratch_view != nullptr &&
         scratch_view->IsPreviewBridgeAsset(scratch->id))) {
      return {"Custom", "4bpp Preview Override", gfx::SheetRole::kUnclassified};
    }
    return {"Scratch", "Scratch Sheet", gfx::SheetRole::kUnclassified};
  }

  const uint16_t sheet_id = state.current_sheet_id;
  if (state.source_context && state.source_context->owner == state.game_data) {
    for (const auto& slot : state.source_context->resolved.slots) {
      if (slot.sheet_id == sheet_id) {
        if (slot.slot == 7 || ContainsAscii(slot.role, "anim")) {
          return RoleInfoFromSheetRole(gfx::SheetRole::kOverworldAnimated,
                                       sheet_id);
        }
        if (slot.palette_group == "ow_main" || slot.palette_group == "ow_aux") {
          return RoleInfoFromSheetRole(gfx::SheetRole::kOverworldGfx, sheet_id);
        }
        if (slot.palette_group == "dungeon_main") {
          return RoleInfoFromSheetRole(gfx::SheetRole::kDungeonMain, sheet_id);
        }
        if (slot.palette_group == "sprites_aux1" ||
            slot.palette_group == "global_sprites") {
          return RoleInfoFromSheetRole(gfx::SheetRole::kSpriteAux1, sheet_id);
        }
        if (slot.palette_group == "hud") {
          return RoleInfoFromSheetRole(gfx::SheetRole::kHud, sheet_id);
        }
      }
    }
  }

  if (associations != nullptr) {
    if (const auto* entry = associations->Find(sheet_id)) {
      if (ContainsAscii(entry->kind, "anim")) {
        return RoleInfoFromSheetRole(gfx::SheetRole::kOverworldAnimated,
                                     sheet_id);
      }
      if (ContainsAscii(entry->kind, "wall") ||
          ContainsAscii(entry->kind, "dungeon")) {
        return RoleInfoFromSheetRole(gfx::SheetRole::kDungeonMain, sheet_id);
      }
      if (ContainsAscii(entry->kind, "ow") ||
          ContainsAscii(entry->kind, "overworld") ||
          ContainsAscii(entry->kind, "terrain")) {
        return RoleInfoFromSheetRole(gfx::SheetRole::kOverworldGfx, sheet_id);
      }
      if (ContainsAscii(entry->kind, "sprite") ||
          ContainsAscii(entry->kind, "npc") ||
          ContainsAscii(entry->kind, "enemy") ||
          ContainsAscii(entry->kind, "boss")) {
        return RoleInfoFromSheetRole(gfx::SheetRole::kSpriteAux1, sheet_id);
      }
      if (ContainsAscii(entry->kind, "hud") ||
          ContainsAscii(entry->kind, "font") ||
          ContainsAscii(entry->kind, "menu")) {
        return RoleInfoFromSheetRole(gfx::SheetRole::kHud, sheet_id);
      }
      if (ContainsAscii(entry->kind, "custom") ||
          ContainsAscii(entry->kind, "oosg")) {
        return {"Custom", "Custom Project Sheet",
                gfx::SheetRole::kUnclassified};
      }
    }
  }

  if (inventory.has_value() && sheet_id < inventory->sheets.size()) {
    const auto& entry = inventory->sheets[sheet_id];
    const auto& use = entry.usage;
    if (entry.kind == zelda3::GfxSheetStorageKind::kCompressed2bpp ||
        entry.engine_loaded) {
      return {"HUD", "2bpp HUD / Font", gfx::SheetRole::kHud};
    }
    if (!use.spritesets.empty() || !use.ow_areas_sprite.empty() ||
        !use.rooms_sprite.empty() || entry.sprite_value.has_value()) {
      return RoleInfoFromSheetRole(gfx::SheetRole::kSpriteAux1, sheet_id);
    }
    if (!use.room_blocksets.empty() && use.ow_areas_static.empty() &&
        use.main_blocksets.empty()) {
      return RoleInfoFromSheetRole(gfx::SheetRole::kDungeonMain, sheet_id);
    }
    if (!use.ow_areas_static.empty() || !use.main_blocksets.empty()) {
      return RoleInfoFromSheetRole(gfx::SheetRole::kOverworldGfx, sheet_id);
    }
    if (sheet_id >= 0xDF && sheet_id <= 0xFE) {
      return {"Custom", "Isolated OOSG Sheet ($DF-$FE)",
              gfx::SheetRole::kUnclassified};
    }
  }

  if (sheet_id >= 0xDF && sheet_id <= 0xFE) {
    return {"Custom", "Isolated OOSG Sheet ($DF-$FE)",
            gfx::SheetRole::kUnclassified};
  }
  return RoleInfoFromSheetRole(gfx::RoleForSheetId(sheet_id), sheet_id);
}

constexpr const char* kAllPaletteGroupKeys[] = {
    "ow_main",        "ow_aux",       "ow_animated",  "dungeon_main",
    "global_sprites", "sprites_aux1", "sprites_aux2", "sprites_aux3",
    "armors",         "hud",          "swords",       "shields",
    "grass",          "3d_object",    "ow_mini_map",
};

absl::Status WriteBinaryBytes(const std::string& path,
                              const std::vector<uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) {
    return absl::PermissionDeniedError("Could not open output file: " + path);
  }
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  if (!out.good()) {
    return absl::InternalError("Failed writing file: " + path);
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<uint8_t>> ReadBinaryBytes(const std::string& path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) {
    return absl::NotFoundError("Could not open input file: " + path);
  }
  const std::streamsize size = in.tellg();
  if (size <= 0) {
    return absl::InvalidArgumentError("File is empty: " + path);
  }
  in.seekg(0, std::ios::beg);
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) {
    return absl::InternalError("Failed reading file: " + path);
  }
  return bytes;
}

std::string FriendlyPaletteGroupName(std::string_view group) {
  return group.empty() ? "Custom"
                       : core::PaletteCatalog::DefaultGroupDisplayName(group);
}

std::vector<const char*> RecommendedGroupsForRole(gfx::SheetRole role,
                                                  std::string_view badge) {
  if (badge == "Wall" || role == gfx::SheetRole::kDungeonMain) {
    return {"dungeon_main", "3d_object", "ow_main", "hud"};
  }
  if (badge == "OW" || role == gfx::SheetRole::kOverworldMain ||
      role == gfx::SheetRole::kOverworldGfx ||
      role == gfx::SheetRole::kOverworldAreaAux1 ||
      role == gfx::SheetRole::kOverworldAreaAux2) {
    return {"ow_main", "ow_aux", "ow_animated", "grass"};
  }
  if (badge == "Anim" || role == gfx::SheetRole::kOverworldAnimated) {
    return {"ow_animated", "dungeon_main", "ow_main"};
  }
  if (badge == "Sprite" || role == gfx::SheetRole::kSpriteAux1) {
    return {"global_sprites", "sprites_aux1", "sprites_aux2", "sprites_aux3",
            "armors"};
  }
  if (badge == "HUD" || role == gfx::SheetRole::kHud) {
    return {"hud", "ow_mini_map", "swords", "shields"};
  }
  return {"dungeon_main", "ow_main", "global_sprites", "sprites_aux1", "hud"};
}

std::string HumanPaletteName(std::string_view group, int index,
                             const core::PaletteCatalog* catalog) {
  return core::PaletteCatalog::ResolvePaletteLabel(catalog, group, index);
}

std::string HumanSubpaletteRowName(std::string_view group, int palette_idx,
                                   int row, int row_count, int half_offset,
                                   int colors_per_row, uint16_t sheet_id,
                                   const core::PaletteCatalog* catalog) {
  std::string base;
  if (catalog != nullptr &&
      catalog->HasCustomSubpaletteLabel(group, palette_idx, row)) {
    base = catalog->GetSubpaletteLabel(group, palette_idx, row);
  }
  if (base.empty() && catalog != nullptr) {
    const int sprite_val =
        sheet_id >= 0x73 ? static_cast<int>(sheet_id) - 0x73 : -1;
    if (const auto* entry = catalog->FindEntry(group, palette_idx)) {
      for (const auto& usage : entry->usages) {
        if (usage.obj_row != row || usage.name.empty()) {
          continue;
        }
        const bool direct =
            std::find(usage.sheets.begin(), usage.sheets.end(),
                      static_cast<int>(sheet_id)) != usage.sheets.end();
        const bool spr =
            sprite_val >= 0 &&
            std::find(usage.sprite_sheets.begin(), usage.sprite_sheets.end(),
                      sprite_val) != usage.sprite_sheets.end();
        if (direct || spr) {
          base = usage.name;
          break;
        }
      }
    }
  }
  if (base.empty()) {
    std::string resolved = core::PaletteCatalog::ResolveSubpaletteLabel(
        catalog, group, palette_idx, row);
    if (!resolved.empty()) {
      base = std::move(resolved);
    } else {
      base = absl::StrFormat("Sub %d/%d", row + 1, std::max(1, row_count));
    }
  }
  if (colors_per_row >= 15) {
    absl::StrAppend(&base, half_offset >= 8 ? " (Hi)" : " (Lo)");
  }
  return base;
}

ImVec4 ContrastTextForFill(const ImVec4& bg) {
  return gui::TextColorForFill(
      bg, ImGui::GetStyleColorVec4(ImGuiCol_Text),
      gui::ResolveSemanticColor(gui::SemanticColor::OnSurface),
      gui::Color{1.0f, 1.0f, 1.0f, 1.0f}, gui::Color{0.0f, 0.0f, 0.0f, 1.0f});
}

std::string TruncateLabel(std::string text, size_t max_chars) {
  if (text.size() <= max_chars || max_chars <= 3) {
    return text;
  }
  text.resize(max_chars - 3);
  text += "...";
  return text;
}

}  // namespace

void PixelEditorPanel::Initialize() {
  // PixelEditorPanel owns cursor-anchored zoom via state_->zoom_level.
  canvas_.SetWheelZoomEnabled(false);
}

PixelEditorPanel::~PixelEditorPanel() {
  gfx::Arena::Get().RetireBitmap(context_sheet_);
  gfx::Arena::Get().RetireBitmap(scratch_display_bitmap_);
  for (auto& [id, entry] : popout_scratch_bitmaps_) {
    gfx::Arena::Get().RetireBitmap(entry.bitmap);
  }
}

bool PixelEditorPanel::HasActiveStroke() const {
  return stroke_.has_value() ||
         (scratch_view_ != nullptr && scratch_view_->HasActiveStroke());
}

bool PixelEditorPanel::IsEditingScratch() const {
  return ActiveScratchAsset() != nullptr;
}

GraphicsScratchAsset* PixelEditorPanel::ActiveScratchAsset() {
  if (!scratch_view_ || !state_->active_scratch_asset_id.has_value())
    return nullptr;
  return scratch_view_->AssetById(*state_->active_scratch_asset_id);
}

const GraphicsScratchAsset* PixelEditorPanel::ActiveScratchAsset() const {
  if (!scratch_view_ || !state_->active_scratch_asset_id.has_value())
    return nullptr;
  return scratch_view_->AssetById(*state_->active_scratch_asset_id);
}

int PixelEditorPanel::ActiveCanvasWidth() const {
  if (IsEditingScratch())
    return 128;
  const auto& sheet = gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id];
  return sheet.is_active() ? sheet.width() : 128;
}

int PixelEditorPanel::ActiveCanvasHeight() const {
  if (IsEditingScratch())
    return 32;
  const auto& sheet = gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id];
  return sheet.is_active() ? sheet.height() : 32;
}

int PixelEditorPanel::ActiveMaxColors() const {
  if (const auto* scratch = ActiveScratchAsset())
    return 1 << scratch->bpp;
  return 8;
}

bool PixelEditorPanel::IsColorAllowed(int index) const {
  if (index < 0 || index >= ActiveMaxColors())
    return false;
  if (const auto* scratch = ActiveScratchAsset()) {
    return scratch_view_->IsColorAllowedForAsset(scratch->id, index);
  }
  return true;
}

uint8_t PixelEditorPanel::ReadActivePixel(int x, int y) const {
  if (const auto* scratch = ActiveScratchAsset()) {
    if (x < 0 || x >= 128 || y < 0 || y >= 32)
      return 0;
    return scratch->pixels[static_cast<size_t>(y) * 128 + x];
  }
  const auto& sheet = gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id];
  if (!sheet.is_active() || x < 0 || x >= sheet.width() || y < 0 ||
      y >= sheet.height()) {
    return 0;
  }
  return sheet.GetPixel(x, y);
}

bool PixelEditorPanel::WriteActivePixel(int x, int y, uint8_t color) {
  if (auto* scratch = ActiveScratchAsset()) {
    if (!scratch_view_->CanEditPixel(scratch->id, x, y))
      return false;
    if (!IsColorAllowed(color))
      return false;
    auto& dst = scratch->pixels[static_cast<size_t>(y) * 128 + x];
    if (dst == color)
      return false;
    dst = color;
    scratch_view_->NotifyAssetPixelsMutated(scratch->id);
    return true;
  }
  auto* edit = StrokeEdit();
  if (edit == nullptr)
    return false;
  return edit->Set(x, y, color);
}

void PixelEditorPanel::ComputeSymmetryBounds(int x, int y, int* min_x,
                                             int* min_y, int* max_x,
                                             int* max_y) const {
  const auto b = ComputePixelSymmetryBounds(
      x, y, state_->symmetry_scope, state_->selection.is_active,
      state_->selection.x, state_->selection.y, state_->selection.width,
      state_->selection.height, ActiveCanvasWidth(), ActiveCanvasHeight());
  *min_x = b.min_x;
  *min_y = b.min_y;
  *max_x = b.max_x;
  *max_y = b.max_y;
}

bool PixelEditorPanel::WriteSymmetryPixel(int x, int y, uint8_t color) {
  const auto bounds = ComputePixelSymmetryBounds(
      x, y, state_->symmetry_scope, state_->selection.is_active,
      state_->selection.x, state_->selection.y, state_->selection.width,
      state_->selection.height, ActiveCanvasWidth(), ActiveCanvasHeight());
  bool changed = false;
  for (const auto& pt :
       ComputePixelSymmetryTargets(x, y, state_->symmetry_mode, bounds)) {
    changed |= WriteActivePixel(pt.x, pt.y, color);
  }
  return changed;
}

// ============================================================================
// Focused source-tile edit mode
//
// A view and input mapping over the same live sheet store, stroke and undo
// history as the full-sheet editor. Nothing here keeps a second pixel copy.
// ============================================================================

bool PixelEditorPanel::FocusedTileEditActive() const {
  if (!state_ || full_sheet_requested_ || state_->selection.is_floating) {
    return false;
  }
  const auto* target = state_->SourceTarget();
  focused_tile::EligibilityInputs in;
  in.has_context = state_->source_context.has_value();
  in.owner_matches =
      in.has_context && state_->source_context->owner == state_->game_data;
  in.has_target = target != nullptr;
  in.is_4bpp_preview = target != nullptr && target->is_4bpp_preview;
  in.has_render_preview =
      in.has_context &&
      static_cast<bool>(state_->source_context->render_preview);
  in.editing_scratch = IsEditingScratch();
  in.overworld_tile16 =
      in.has_context &&
      state_->source_context->resolved.surface == "overworld_map" &&
      state_->source_context->pattern_width == 16 &&
      state_->source_context->pattern_height == 16 &&
      !state_->source_context->pattern_cells.empty();
  if (!focused_tile::Eligible(in)) {
    return false;
  }
  return focused_tile::RectForTile(target->tile_index).has_value();
}

std::optional<focused_tile::TileRect> PixelEditorPanel::FocusedTileRect()
    const {
  if (!FocusedTileEditActive()) {
    return std::nullopt;
  }
  return focused_tile::RectForTile(state_->SourceTarget()->tile_index);
}

uint8_t PixelEditorPanel::FocusedReadPixel(uint16_t sheet, int x, int y) const {
  if (x < 0 || y < 0 ||
      x >= static_cast<int>(zelda3::GraphicsSheetStore::kSheetWidth) ||
      y >= static_cast<int>(zelda3::GraphicsSheetStore::kSheetHeight)) {
    return 0;
  }
  // The store is the live truth: strokes write it immediately, before any
  // Arena bitmap or texture catches up.
  if (const auto* store = ActiveSheetStore(*state_);
      store != nullptr && store->HasSheet(sheet)) {
    return store->Sheet(sheet)[static_cast<size_t>(y) *
                                   zelda3::GraphicsSheetStore::kSheetWidth +
                               static_cast<size_t>(x)];
  }
  return 0;
}

bool PixelEditorPanel::FocusedPaintLocalPixel(int local_x, int local_y) {
  const auto rect = FocusedTileRect();
  if (!rect || local_x < 0 || local_y < 0 || local_x >= rect->size ||
      local_y >= rect->size) {
    return false;
  }
  const bool changed = WriteActivePixel(rect->x + local_x, rect->y + local_y,
                                        state_->current_color_index);
  ShowStrokeChanges(changed);
  return changed;
}

bool PixelEditorPanel::FocusedEntryNeeded() const {
  if (!FocusedTileEditActive()) {
    return false;
  }
  return !focused_entry_seen_ ||
         focused_entry_revision_ != state_->source_context_revision ||
         focused_entry_target_ != state_->source_context->selected_target;
}

void PixelEditorPanel::EnterFocusedTileEdit() {
  full_sheet_requested_ = false;
  if (!FocusedTileEditActive()) {
    focused_entry_seen_ = false;
    return;
  }
  // Any earlier stroke belongs to the earlier target; commit it first.
  FinishGesture();
  if (annotation_tool_.active()) {
    annotation_tool_.Stop();
  }
  state_->current_tool = PixelTool::kPencil;
  gesture_tool_ = PixelTool::kPencil;
  state_->selection.Clear();
  state_->is_selecting = false;
  show_tool_preview_ = false;
  cursor_in_canvas_ = false;
  const int colors =
      std::max<int>(2, static_cast<int>(DisplayPalette().size()));
  // Index 0 is transparent: a pencil must be ready to leave a visible mark.
  state_->current_color_index =
      focused_tile::PaintableColor(state_->current_color_index, colors);
  show_source_preview_ = true;
  focused_last_x_ = focused_last_y_ = -1;
  focused_entry_seen_ = true;
  focused_entry_revision_ = state_->source_context_revision;
  focused_entry_target_ = state_->source_context->selected_target;
}

void PixelEditorPanel::RequestFullSheet() {
  FinishGesture();
  full_sheet_requested_ = true;
  fit_canvas_requested_ = false;
}

void PixelEditorPanel::RequestFocusedTile() {
  full_sheet_requested_ = false;
  EnterFocusedTileEdit();
}

bool PixelEditorPanel::CanNavigateNow() const {
  return FocusedTileEditActive() && state_->source_context &&
         static_cast<bool>(state_->source_context->navigate) && !is_drawing_ &&
         !HasActiveStroke() && !annotation_tool_.active() &&
         !state_->selection.is_floating;
}

bool PixelEditorPanel::QueueFocusedNavigation(
    const GraphicsNavRequest& request) {
  // Never switch targets mid-stroke; the gesture belongs to the old target.
  if (!CanNavigateNow()) {
    return false;
  }
  // Only +/-1 steps coalesce. Picks, swatch clicks, Cancel and Apply each
  // replace whatever was pending so an explicit Apply is never swallowed.
  const bool is_step =
      request.kind == GraphicsNavRequest::Kind::kStepMap ||
      request.kind == GraphicsNavRequest::Kind::kStepTile16 ||
      request.kind == GraphicsNavRequest::Kind::kStepQuadrant ||
      request.kind == GraphicsNavRequest::Kind::kStepPalette;
  if (is_step && request.delta == 0) {
    return false;
  }
  if (is_step && pending_nav_ && pending_nav_->kind == request.kind) {
    const int sum = pending_nav_->delta + request.delta;
    if (sum == 0) {
      pending_nav_.reset();
    } else {
      pending_nav_->delta = sum > 0 ? 1 : -1;
    }
    return true;
  }
  pending_nav_ = request;
  if (is_step) {
    pending_nav_->delta = request.delta > 0 ? 1 : -1;
  }
  return true;
}

void PixelEditorPanel::ApplyPendingNavigation() {
  if (!pending_nav_ && CanNavigateNow()) {
    // The source history moved outside this panel (a palette marker ran Undo
    // or Redo). Re-resolve the same target so the tile, swatches and every
    // map use repaint from the model. Never replaces a queued request.
    const auto& source = *state_->source_context;
    if (source.history_epoch &&
        source.history_epoch() != source.history_epoch_at_open) {
      pending_nav_ = GraphicsNavRequest{};
      pending_nav_->kind = GraphicsNavRequest::Kind::kRefresh;
    }
  }
  if (!pending_nav_) {
    return;
  }
  const GraphicsNavRequest request = *pending_nav_;
  pending_nav_.reset();
  if (!CanNavigateNow()) {
    return;  // a stroke began or the mode changed since it was queued
  }
  // The callback may replace state_->source_context (and itself), so keep a
  // copy and hold no reference into the old context across the call.
  const auto navigate = state_->source_context->navigate;
  const bool had_palette_preview = state_->source_context->palette_nav.dirty;
  const PixelTool tool = state_->current_tool;
  const uint8_t color = state_->current_color_index;
  const uint8_t secondary = state_->secondary_color_index;
  nav_status_.clear();
  const absl::Status status = navigate(request);
  if (!status.ok()) {
    nav_status_ = std::string(status.message());
    return;
  }
  if (!FocusedTileEditActive()) {
    return;
  }
  // Re-opening the context resets the brush (SelectSourceTarget zeroes the
  // color, Enter forces pencil). Navigation must not change what the artist
  // is holding, only the color range the new palette can address.
  state_->current_tool = tool;
  gesture_tool_ = tool;
  const int colors =
      std::max<int>(2, static_cast<int>(DisplayPalette().size()));
  state_->current_color_index =
      color < colors ? color : focused_tile::PaintableColor(color, colors);
  if (secondary < colors) {
    state_->secondary_color_index = secondary;
  }
  if (request.kind == GraphicsNavRequest::Kind::kApplyPalette &&
      had_palette_preview) {
    // The Tile16 write is one step in the source's own history (the single
    // source of truth). Push a marker so Undo/Redo here stays in order with
    // pixel strokes; the marker only delegates and refuses unless that source
    // step is on top. Pixel history already recorded stays untouched.
    std::unique_ptr<UndoAction> step;
    if (state_->source_context &&
        state_->source_context->take_applied_history_step) {
      step = state_->source_context->take_applied_history_step();
    }
    if (step != nullptr && undo_manager_ != nullptr) {
      undo_manager_->Push(std::move(step));
      nav_status_ =
          "Applied to every use. Undo/Redo here steps it in order with pixel "
          "edits.";
    } else {
      nav_status_ =
          "Applied as one Tile16 undo step in the Overworld history (Return, "
          "then Undo). It cannot be ordered with pixel undo here.";
    }
  }
}

void PixelEditorPanel::HandleNavigationWheel(
    GraphicsNavRequest::Kind kind, focused_tile::WheelStepper& stepper,
    bool hovered) {
  auto& io = ImGui::GetIO();
  const bool usable =
      hovered && state_->source_context && state_->source_context->navigate &&
      !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt && !io.KeySuper &&
      !io.KeyShift && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
  if (!usable) {
    stepper.Reset();
    return;
  }
  // Own the wheel while hovering so windows never scroll underneath.
  ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetID("##FocusedNavWheel"));
  if (io.MouseWheel == 0.0f) {
    return;
  }
  const float wheel = io.MouseWheel;
  io.MouseWheel = 0.0f;
  if (ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
      ImGui::IsMouseDown(ImGuiMouseButton_Right) || !CanNavigateNow()) {
    stepper.Reset();
    return;
  }
  const int steps = stepper.Feed(wheel);
  if (steps != 0) {
    GraphicsNavRequest request;
    request.kind = kind;
    request.delta = steps > 0 ? 1 : -1;
    QueueFocusedNavigation(request);
  }
}

void PixelEditorPanel::HandleMapNavigation() {
  const bool hovered_child =
      ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
  if (!focused_source_surface_) {
    return;
  }
  const focused_tile::ImageRect surface = focused_source_surface_();
  const ImVec2 mouse = ImGui::GetMousePos();
  const auto hit = hovered_child ? focused_tile::ImagePixelFromScreen(
                                       surface, mouse.x, mouse.y)
                                 : std::nullopt;
  HandleNavigationWheel(GraphicsNavRequest::Kind::kStepMap, map_wheel_,
                        hit.has_value());
  if (!hit || !CanNavigateNow()) {
    return;
  }
  // Show exactly what a click selects: the Tile16 cell and its quadrant.
  const float sx = surface.w / static_cast<float>(surface.px_w);
  const float sy = surface.h / static_cast<float>(surface.px_h);
  const int cell_x = hit->first / 16 * 16;
  const int cell_y = hit->second / 16 * 16;
  const int quadrant =
      focused_tile::QuadrantFromTilePixel(hit->first, hit->second);
  const ImVec2 c0(surface.x + cell_x * sx, surface.y + cell_y * sy);
  const ImVec2 c1(c0.x + 16 * sx, c0.y + 16 * sy);
  const ImVec2 q0(c0.x + (quadrant & 1 ? 8 : 0) * sx,
                  c0.y + (quadrant & 2 ? 8 : 0) * sy);
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRect(c0, c1, ImGui::GetColorU32(gui::GetInfoColor()), 0.0f, 1.0f);
  dl->AddRect(q0, ImVec2(q0.x + 8 * sx, q0.y + 8 * sy),
              ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 2.0f);
  ImGui::SetTooltip("%s", tr("Click: edit this tile's quadrant. Wheel: change "
                             "map."));
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
      !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
    GraphicsNavRequest request;
    request.kind = GraphicsNavRequest::Kind::kPickPreviewPixel;
    request.x = hit->first;
    request.y = hit->second;
    QueueFocusedNavigation(request);
  }
}

void PixelEditorPanel::DrawFocusedNavigation() {
  const auto& context = *state_->source_context;
  if (!context.navigate) {
    return;
  }
  const auto& style = ImGui::GetStyle();
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  bool first = true;
  gui::DisabledScope disabled(!CanNavigateNow());
  const auto group = [&](const char* label, const char* id,
                         GraphicsNavRequest::Kind kind, const char* hint) {
    const float arrow = ImGui::CalcTextSize("<").x + style.FramePadding.x * 2;
    const float width =
        arrow * 2 + ImGui::CalcTextSize(label).x + style.ItemSpacing.x * 2;
    if (!first && ImGui::GetItemRectMax().x + style.ItemSpacing.x * 2 + width <=
                      row_right) {
      ImGui::SameLine(0.0f, style.ItemSpacing.x * 2);
    }
    first = false;
    for (int dir = -1; dir <= 1; dir += 2) {
      if (dir > 0) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
      }
      const std::string button_id = absl::StrCat(dir < 0 ? "<" : ">", "##Nav",
                                                 id, dir < 0 ? "Prev" : "Next");
      const bool clicked = ImGui::SmallButton(button_id.c_str());
      gui::AutoRegisterLastItem(
          "button", absl::StrCat(dir < 0 ? "Previous " : "Next ", id));
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", hint);
      }
      if (clicked) {
        GraphicsNavRequest request;
        request.kind = kind;
        request.delta = dir;
        QueueFocusedNavigation(request);
      }
    }
  };
  group("Map", "Map", GraphicsNavRequest::Kind::kStepMap,
        "Step through maps. Mouse wheel over the map does the same.");
  group("Tile16", "Tile16", GraphicsNavRequest::Kind::kStepTile16,
        "Step through the Tile16s used on this map. Mouse wheel over the "
        "assembled tile does the same.");
  group("Quad", "Quadrant", GraphicsNavRequest::Kind::kStepQuadrant,
        "Step through this Tile16's quadrants. Mouse wheel over the source "
        "tile does the same.");
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", context.nav_summary.c_str());
  // The navigation status shares the single status line DrawFocusedPalette
  // always draws, so a result message never adds a row and shifts the map.
  DrawFocusedPalette();
}

void PixelEditorPanel::DrawFocusedPalette() {
  const auto& view = state_->source_context->palette_nav;
  if (!view.available) {
    ImGui::AlignTextToFramePadding();
    if (!nav_status_.empty()) {
      ImGui::TextColored(gui::GetWarningColor(), "%s", nav_status_.c_str());
    } else if (!view.unavailable_reason.empty()) {
      ImGui::TextDisabled("%s", view.unavailable_reason.c_str());
    } else {
      ImGui::TextDisabled(" ");  // keep the line so the layout is stable
    }
    return;
  }
  const auto& style = ImGui::GetStyle();
  const auto request = [&](GraphicsNavRequest::Kind kind, int delta, int x) {
    GraphicsNavRequest next;
    next.kind = kind;
    next.delta = delta;
    next.x = x;
    QueueFocusedNavigation(next);
  };
  gui::DisabledScope disabled(!CanNavigateNow());
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(tr("Palette"));
  ImGui::SameLine();
  if (ImGui::SmallButton("<##NavPalettePrev")) {
    request(GraphicsNavRequest::Kind::kStepPalette, -1, 0);
  }
  gui::AutoRegisterLastItem("button", "Previous palette row");
  ImGui::SameLine(0.0f, style.ItemSpacing.x * 0.5f);
  // One chip per palette row, drawn with that row's real colors for this
  // quadrant's sheet half (or 4bpp override). Saved row: info outline.
  // Previewed row: selected outline.
  const bool wide = view.swatch_count > 8;
  const int columns = wide ? 8 : 4;
  const float cell = 6.0f;
  const ImVec2 chip(columns * cell + 4.0f, 2 * cell + 4.0f);
  bool strip_hovered = false;
  for (int row = 0; row < 8; ++row) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const std::string id = absl::StrCat("##NavPaletteRow", row);
    const bool clicked = ImGui::InvisibleButton(id.c_str(), chip);
    gui::AutoRegisterLastItem("button", absl::StrCat("Palette row ", row));
    strip_hovered = strip_hovered || ImGui::IsItemHovered();
    auto* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < view.swatch_count; ++i) {
      const ImVec2 p0(origin.x + 2.0f + (i % columns) * cell,
                      origin.y + 2.0f + (i / columns) * cell);
      dl->AddRectFilled(p0, ImVec2(p0.x + cell, p0.y + cell),
                        view.rows[row][i]);
    }
    const ImVec2 end(origin.x + chip.x, origin.y + chip.y);
    if (row == view.saved) {
      dl->AddRect(origin, end, ImGui::GetColorU32(gui::GetInfoColor()), 0.0f,
                  1.0f);
    }
    if (row == view.shown) {
      dl->AddRect(ImVec2(origin.x - 1, origin.y - 1),
                  ImVec2(end.x + 1, end.y + 1),
                  ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 2.0f);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (row == view.saved) {
        ImGui::SetTooltip("Row %d (saved)", row);
      } else {
        ImGui::SetTooltip("Row %d: preview only, nothing is written", row);
      }
    }
    if (clicked) {
      request(GraphicsNavRequest::Kind::kSetPalette, 0, row);
    }
    ImGui::SameLine(0.0f, style.ItemSpacing.x * 0.5f);
  }
  if (ImGui::SmallButton(">##NavPaletteNext")) {
    request(GraphicsNavRequest::Kind::kStepPalette, +1, 0);
  }
  gui::AutoRegisterLastItem("button", "Next palette row");
  HandleNavigationWheel(GraphicsNavRequest::Kind::kStepPalette, palette_wheel_,
                        strip_hovered);
  {
    gui::DisabledScope needs_preview(!view.dirty);
    ImGui::SameLine();
    if (ImGui::SmallButton("Cancel##NavPaletteCancel")) {
      request(GraphicsNavRequest::Kind::kCancelPalette, 0, 0);
    }
    gui::AutoRegisterLastItem("button", "Cancel palette preview");
    ImGui::SameLine();
    if (ImGui::SmallButton("Apply##NavPaletteApply")) {
      request(GraphicsNavRequest::Kind::kApplyPalette, 0, 0);
    }
    gui::AutoRegisterLastItem("button", "Apply palette row to quadrant");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", tr("Write this row to the quadrant as one Tile16 undo step. "
                   "Nothing is written until you press Apply."));
    }
  }
  ImGui::AlignTextToFramePadding();
  if (!nav_status_.empty()) {
    ImGui::TextColored(gui::GetWarningColor(), "%s", nav_status_.c_str());
  } else if (view.dirty) {
    ImGui::TextColored(gui::GetWarningColor(), "Row %d -> %d (preview). %s",
                       view.saved, view.shown, view.scope.c_str());
  } else {
    ImGui::TextDisabled("Row %d. %s", view.saved, view.scope.c_str());
  }
}

void PixelEditorPanel::HandleFocusedShortcuts() {
  const auto& io = ImGui::GetIO();
  const PixelEditorShortcutGateInput gate{
      gui::EditorKeyGuard::CanProcessShortcuts(),
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows),
      io.WantTextInput,
      ImGui::IsAnyItemActive(),
      ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId),
  };
  if (!ShouldHandlePixelEditorShortcuts(gate) || io.KeyCtrl || io.KeySuper ||
      io.KeyAlt) {
    return;
  }
  if (!io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_X, false)) {
    SwapForegroundSecondaryColor();
  }
  // Escape drops an unapplied palette-row preview. Nothing was written.
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && state_->source_context &&
      state_->source_context->palette_nav.available &&
      state_->source_context->palette_nav.dirty) {
    GraphicsNavRequest cancel;
    cancel.kind = GraphicsNavRequest::Kind::kCancelPalette;
    QueueFocusedNavigation(cancel);
  }
  const int colors = static_cast<int>(DisplayPalette().size());
  for (int digit = 1; digit <= 7 && digit < colors; ++digit) {
    if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_0 + digit))) {
      state_->current_color_index = static_cast<uint8_t>(digit);
    }
  }
}

void PixelEditorPanel::DrawFocusedHeader() {
  auto& context = *state_->source_context;
  const float font = ImGui::GetFontSize();
  if (ImGui::SmallButton(ICON_MD_GRID_ON " Full sheet##FocusedFullSheet")) {
    RequestFullSheet();
    return;
  }
  gui::AutoRegisterLastItem("button", "Focused full sheet");
  HOVER_HINT("Edit the whole sheet instead. Your edits and undo are kept.");
  {
    gui::DisabledScope disabled(!context.return_to_source);
    ImGui::SameLine();
    const bool back = ImGui::SmallButton("Return to source##FocusedReturn");
    gui::AutoRegisterLastItem("button", "Return to source");
    if (back) {
      auto navigate = context.return_to_source;
      FinishGesture();
      navigate();
      return;
    }
  }
  if (context.targets.size() > 1) {
    ImGui::SameLine();
    gui::DisabledScope disabled(HasActiveStroke());
    ImGui::SetNextItemWidth(16 * font);
    const auto& current = context.targets[context.selected_target];
    if (ImGui::BeginCombo("##FocusedSourceTile", current.label.c_str())) {
      for (size_t i = 0; i < context.targets.size(); ++i) {
        gui::IdScope target_id(static_cast<int>(i));
        if (ImGui::Selectable(context.targets[i].label.c_str(),
                              i == context.selected_target)) {
          state_->SelectSourceTarget(i);
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("Source tile %zu", i));
      }
      ImGui::EndCombo();
    }
    gui::AutoRegisterLastItem("combo", "Source tile");
  }
  ImGui::SameLine();
  ImGui::TextDisabled("%s", context.label.c_str());
  if (!context.palette_error.empty()) {
    ImGui::TextColored(gui::GetWarningColor(),
                       tr("Source colors could not refresh: %s"),
                       context.palette_error.c_str());
  }
  // The shared-sheet warning must not depend on the browser being open.
  if (state_->current_sheet_id < 0xDF) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(
        gui::GetWarningColor(),
        tr("Shared sheet $%02X: every use of this art changes, and saving "
           "writes it to the ROM."),
        state_->current_sheet_id);
    ImGui::PopTextWrapPos();
  }
}

void PixelEditorPanel::DrawFocusedToolStrip() {
  const float frame_h = ImGui::GetFrameHeight();
  const auto& style = ImGui::GetStyle();
  const float row_left = ImGui::GetCursorScreenPos().x;
  const float row_right = row_left + ImGui::GetContentRegionAvail().x;
  bool first = true;
  const auto place = [&](float width) {
    if (!first &&
        ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= row_right) {
      ImGui::SameLine();
    }
    first = false;
  };
  const auto tool_button = [&](const char* label, const char* id,
                               PixelTool tool, const char* hint) {
    const float width = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2;
    place(width);
    const bool selected = state_->current_tool == tool;
    {
      std::optional<gui::StyleColorGuard> bg;
      std::optional<gui::StyleColorGuard> fg;
      if (selected) {
        const ImVec4 primary = gui::GetPrimaryVec4();
        bg.emplace(ImGuiCol_Button, primary);
        fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
      }
      if (ImGui::Button(absl::StrCat(label, "##", id).c_str())) {
        FinishGesture();
        state_->current_tool = tool;
      }
    }
    gui::AutoRegisterLastItem("button", absl::StrCat("Focused ", id));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", hint);
    }
  };
  tool_button("Pencil", "Pencil", PixelTool::kPencil,
              "Paint the chosen color (1-7 pick a color)");
  tool_button("Eraser", "Eraser", PixelTool::kEraser,
              "Paint transparent (index 0)");
  tool_button("Fill", "Fill", PixelTool::kFill,
              "Fill the connected area of this tile");
  tool_button("Pick", "Pick", PixelTool::kEyedropper,
              "Pick the color under the cursor (right-click also picks)");
  {
    const float width =
        ImGui::CalcTextSize("Undo").x + style.FramePadding.x * 2;
    place(width);
    gui::DisabledScope dis(HasActiveStroke() || !undo_manager_ ||
                           !undo_manager_->CanUndo());
    if (ImGui::Button("Undo##FocusedUndo") && undo_manager_) {
      ExecuteHistoryStep(false);
    }
    gui::AutoRegisterLastItem("button", "Focused Undo");
  }
  {
    const float width =
        ImGui::CalcTextSize("Redo").x + style.FramePadding.x * 2;
    place(width);
    gui::DisabledScope dis(HasActiveStroke() || !undo_manager_ ||
                           !undo_manager_->CanRedo());
    if (ImGui::Button("Redo##FocusedRedo") && undo_manager_) {
      ExecuteHistoryStep(true);
    }
    gui::AutoRegisterLastItem("button", "Focused Redo");
  }

  // The displayed palette, always visible next to the tools.
  const auto palette = DisplayPalette();
  const float swatch = frame_h * 1.25f;
  const int count = std::min<int>(8, static_cast<int>(palette.size()));
  auto* dl = ImGui::GetWindowDrawList();
  for (int i = 0; i < count; ++i) {
    place(swatch);
    ImVec4 color = gui::ConvertSnesColorToImVec4(palette[i]);
    color.w = i == 0 ? 0.0f : 1.0f;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::ColorButton(
        absl::StrFormat("##FocusedColor%d", i).c_str(), color,
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder,
        ImVec2(swatch, swatch));
    gui::AutoRegisterLastItem("color",
                              absl::StrFormat("Focused palette index %d", i));
    if (clicked) {
      state_->current_color_index = static_cast<uint8_t>(i);
    }
    if (ImGui::IsItemHovered() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
      state_->secondary_color_index = static_cast<uint8_t>(i);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", i == 0 ? "Index 0 (transparent)"
                                     : absl::StrFormat("Index %d", i).c_str());
    }
    const ImVec2 end(pos.x + swatch, pos.y + swatch);
    if (state_->current_color_index == i) {
      dl->AddRect(ImVec2(pos.x - 1, pos.y - 1), ImVec2(end.x + 1, end.y + 1),
                  ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 2.0f);
    } else if (state_->secondary_color_index == i) {
      dl->AddRect(ImVec2(pos.x - 1, pos.y - 1), ImVec2(end.x + 1, end.y + 1),
                  ImGui::GetColorU32(gui::GetInfoColor()), 0.0f, 1.5f);
    }
  }
}

namespace {

void DrawFocusedCell(ImDrawList* dl, const ImVec2& p0, const ImVec2& p1,
                     bool transparent, const ImVec4& color, bool odd) {
  if (!transparent) {
    dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(color));
    return;
  }
  // Index 0 is backdrop: show a checker so it reads as empty, not black.
  const ImU32 a = ImGui::GetColorU32(ImGuiCol_FrameBg);
  const ImU32 b = ImGui::GetColorU32(ImGuiCol_TextDisabled);
  const ImVec2 mid((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
  dl->AddRectFilled(p0, p1, odd ? b : a);
  dl->AddRectFilled(p0, mid, odd ? a : b);
  dl->AddRectFilled(mid, p1, odd ? a : b);
}

}  // namespace

void PixelEditorPanel::DrawFocusedAssembled(float max_w, float max_h) {
  const auto& context = *state_->source_context;
  if (context.pattern_cells.empty() || context.pattern_width <= 0 ||
      context.pattern_height <= 0 || context.pattern_width > 256 ||
      context.pattern_height > 256) {
    return;
  }
  const float scale =
      std::clamp(std::floor(std::min(max_w / context.pattern_width,
                                     max_h / context.pattern_height)),
                 4.0f, 24.0f);
  const ImVec2 size(context.pattern_width * scale,
                    context.pattern_height * scale);
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::Dummy(size);
  gui::AutoRegisterLastItem("canvas", "Focused assembled tile");
  auto* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                    ImGui::GetColorU32(ImGuiCol_WindowBg));
  for (const auto& cell : context.pattern_cells) {
    if (cell.target >= context.targets.size()) {
      continue;
    }
    const auto& target = context.targets[cell.target];
    const auto rect = focused_tile::RectForTile(target.tile_index);
    if (!rect) {
      continue;
    }
    for (int py = 0; py < focused_tile::kTileSize; ++py) {
      for (int px = 0; px < focused_tile::kTileSize; ++px) {
        const int sx = cell.hflip ? focused_tile::kTileSize - 1 - px : px;
        const int sy = cell.vflip ? focused_tile::kTileSize - 1 - py : py;
        // A project preview can border an editable sheet quadrant.
        const uint8_t index =
            target.is_4bpp_preview
                ? target.preview_pixels[sy * focused_tile::kTileSize + sx]
                : FocusedReadPixel(target.sheet_id, rect->x + sx, rect->y + sy);
        const int dx = cell.x * focused_tile::kTileSize + px;
        const int dy = cell.y * focused_tile::kTileSize + py;
        const ImVec2 p0(origin.x + dx * scale, origin.y + dy * scale);
        const ImVec2 p1(p0.x + scale, p0.y + scale);
        ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
        if (index < target.palette.size()) {
          color = gui::ConvertSnesColorToImVec4(target.palette[index]);
          color.w = 1.0f;
        }
        DrawFocusedCell(dl, p0, p1, index == 0, color, ((dx + dy) & 1) != 0);
      }
    }
  }
  dl->AddRect(origin, ImVec2(origin.x + size.x, origin.y + size.y),
              ImGui::GetColorU32(ImGuiCol_Border));
}

void PixelEditorPanel::DrawFocusedTileCanvas(float cell) {
  const auto rect = *FocusedTileRect();
  const auto palette = DisplayPalette();
  const float side = cell * focused_tile::kTileSize;
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(
      "##FocusedSourceTile", ImVec2(side, side),
      ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  gui::AutoRegisterLastItem("canvas", "Focused source tile");
  HandleFocusedTileInput(rect, origin, cell);
  auto* dl = ImGui::GetWindowDrawList();
  const uint16_t sheet = state_->current_sheet_id;
  for (int y = 0; y < focused_tile::kTileSize; ++y) {
    for (int x = 0; x < focused_tile::kTileSize; ++x) {
      const uint8_t index = FocusedReadPixel(sheet, rect.x + x, rect.y + y);
      const ImVec2 p0(origin.x + x * cell, origin.y + y * cell);
      const ImVec2 p1(p0.x + cell, p0.y + cell);
      ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
      if (index < palette.size()) {
        color = gui::ConvertSnesColorToImVec4(palette[index]);
        color.w = 1.0f;
      }
      DrawFocusedCell(dl, p0, p1, index == 0, color, ((x + y) & 1) != 0);
    }
  }
  const ImU32 grid = ImGui::GetColorU32(ImGuiCol_Border, 0.6f);
  for (int i = 0; i <= focused_tile::kTileSize; ++i) {
    const float o = i * cell;
    dl->AddLine(ImVec2(origin.x + o, origin.y),
                ImVec2(origin.x + o, origin.y + side), grid);
    dl->AddLine(ImVec2(origin.x, origin.y + o),
                ImVec2(origin.x + side, origin.y + o), grid);
  }
  if (ImGui::IsItemHovered()) {
    if (const auto local = focused_tile::LocalPixelFromScreen(
            ImGui::GetMousePos().x, ImGui::GetMousePos().y, origin.x, origin.y,
            cell)) {
      const ImVec2 p0(origin.x + local->first * cell,
                      origin.y + local->second * cell);
      dl->AddRect(p0, ImVec2(p0.x + cell, p0.y + cell),
                  ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 2.0f);
    }
  }
  dl->AddRect(origin, ImVec2(origin.x + side, origin.y + side),
              ImGui::GetColorU32(ImGuiCol_Border), 0.0f, 2.0f);
}

void PixelEditorPanel::ApplyFocusedTool(const focused_tile::TileRect& rect,
                                        int local_x, int local_y,
                                        bool first_point) {
  const PixelTool tool = gesture_tool_;
  const int from_x =
      first_point || focused_last_x_ < 0 ? local_x : focused_last_x_;
  const int from_y =
      first_point || focused_last_y_ < 0 ? local_y : focused_last_y_;
  const auto write_line = [&](uint8_t color) {
    bool changed = false;
    // Bresenham so a fast drag leaves no gaps; every point stays in the tile.
    int x = from_x;
    int y = from_y;
    const int dx = std::abs(local_x - x);
    const int dy = std::abs(local_y - y);
    const int sx = x < local_x ? 1 : -1;
    const int sy = y < local_y ? 1 : -1;
    int err = dx - dy;
    while (true) {
      changed |= WriteActivePixel(rect.x + x, rect.y + y, color);
      if (x == local_x && y == local_y) {
        break;
      }
      const int e2 = 2 * err;
      if (e2 > -dy) {
        err -= dy;
        x += sx;
      }
      if (e2 < dx) {
        err += dx;
        y += sy;
      }
    }
    ShowStrokeChanges(changed);
  };
  switch (tool) {
    case PixelTool::kEraser:
      write_line(0);
      break;
    case PixelTool::kFill:
      if (first_point) {
        ShowStrokeChanges(FocusedFill(rect, local_x, local_y));
      }
      break;
    case PixelTool::kEyedropper:
      state_->current_color_index = FocusedReadPixel(
          state_->current_sheet_id, rect.x + local_x, rect.y + local_y);
      break;
    case PixelTool::kPencil:
    default:
      write_line(state_->current_color_index);
      break;
  }
  focused_last_x_ = local_x;
  focused_last_y_ = local_y;
}

bool PixelEditorPanel::FocusedFill(const focused_tile::TileRect& rect,
                                   int local_x, int local_y) {
  if (StrokeEdit() == nullptr) {
    return false;
  }
  const uint16_t sheet = state_->current_sheet_id;
  const uint8_t target_color =
      FocusedReadPixel(sheet, rect.x + local_x, rect.y + local_y);
  const uint8_t fill_color = state_->current_color_index;
  if (target_color == fill_color) {
    return false;
  }
  std::array<bool, focused_tile::kTileSize * focused_tile::kTileSize> seen{};
  std::queue<std::pair<int, int>> queue;
  queue.push({local_x, local_y});
  seen[local_y * focused_tile::kTileSize + local_x] = true;
  bool changed = false;
  while (!queue.empty()) {
    const auto [cx, cy] = queue.front();
    queue.pop();
    changed |= WriteActivePixel(rect.x + cx, rect.y + cy, fill_color);
    constexpr int kDx[] = {0, 0, -1, 1};
    constexpr int kDy[] = {-1, 1, 0, 0};
    for (int i = 0; i < 4; ++i) {
      const int nx = cx + kDx[i];
      const int ny = cy + kDy[i];
      if (nx < 0 || ny < 0 || nx >= focused_tile::kTileSize ||
          ny >= focused_tile::kTileSize) {
        continue;
      }
      const int idx = ny * focused_tile::kTileSize + nx;
      if (!seen[idx] &&
          FocusedReadPixel(sheet, rect.x + nx, rect.y + ny) == target_color) {
        seen[idx] = true;
        queue.push({nx, ny});
      }
    }
  }
  return changed;
}

void PixelEditorPanel::HandleFocusedTileInput(
    const focused_tile::TileRect& rect, const ImVec2& origin, float cell) {
  const bool hovered = ImGui::IsItemHovered();
  const ImVec2 mouse = ImGui::GetMousePos();
  if (hovered && !is_drawing_ &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    if (const auto local = focused_tile::LocalPixelFromScreen(
            mouse.x, mouse.y, origin.x, origin.y, cell)) {
      state_->current_color_index =
          FocusedReadPixel(state_->current_sheet_id, rect.x + local->first,
                           rect.y + local->second);
    }
    return;
  }
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (const auto local = focused_tile::LocalPixelFromScreen(
            mouse.x, mouse.y, origin.x, origin.y, cell)) {
      active_stroke_popout_key_ = rendering_popout_key_;
      is_drawing_ = true;
      gesture_tool_ = state_->current_tool;
      focused_last_x_ = focused_last_y_ = -1;
      cursor_x_ = rect.x + local->first;
      cursor_y_ = rect.y + local->second;
      tool_start_pixel_ = last_mouse_pixel_ =
          ImVec2(static_cast<float>(cursor_x_), static_cast<float>(cursor_y_));
      // One stroke from press to release is one undo step.
      BeginStroke();
      ApplyFocusedTool(rect, local->first, local->second, true);
    }
  }
  if (is_drawing_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    // A drag may leave the tile; clamp so the stroke keeps its endpoint.
    const auto [lx, ly] = focused_tile::ClampedLocalPixelFromScreen(
        mouse.x, mouse.y, origin.x, origin.y, cell);
    if (lx != focused_last_x_ || ly != focused_last_y_) {
      cursor_x_ = rect.x + lx;
      cursor_y_ = rect.y + ly;
      last_mouse_pixel_ =
          ImVec2(static_cast<float>(cursor_x_), static_cast<float>(cursor_y_));
      ApplyFocusedTool(rect, lx, ly, false);
    }
  }
  if (is_drawing_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    FinishGesture();
  }
}

void PixelEditorPanel::DrawFocusedTileEdit() {
  // Queued navigation lands before this frame takes any reference into the
  // source context, and only while no stroke is open.
  ApplyPendingNavigation();
  if (!FocusedTileEditActive()) {
    return;
  }
  switch (state_->current_tool) {
    case PixelTool::kPencil:
    case PixelTool::kEraser:
    case PixelTool::kFill:
    case PixelTool::kEyedropper:
      break;
    default:
      // Select, line, brush and other full-sheet tools do not exist here.
      state_->current_tool = PixelTool::kPencil;
      break;
  }
  HandleFocusedShortcuts();
  DrawFocusedHeader();
  if (!FocusedTileEditActive()) {
    return;  // header navigation changed the mode this frame
  }
  DrawFocusedNavigation();
  DrawFocusedToolStrip();
  if (!history_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s", history_error_.c_str());
  }
  const auto rect = *FocusedTileRect();
  const auto& style = ImGui::GetStyle();
  const float font = ImGui::GetFontSize();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const auto& context = *state_->source_context;
  const bool has_assembled =
      !context.pattern_cells.empty() && context.pattern_width > 0;
  // Give the map the full height. Store ratios per editor window so changing
  // tile or resizing the dock keeps the artist's preferred balance.
  const float grip = std::max(8.0f, std::ceil(font * 0.65f));
  const float width = std::max(3.0f, avail.x - grip * (has_assembled ? 2 : 1));
  const float pad = style.WindowPadding.x * 2.0f + 2.0f;
  const float min_source = std::min(width * 0.32f, 128.0f + pad);
  const float min_tile =
      has_assembled ? std::min(width * 0.2f, 112.0f + pad) : 0.0f;
  const float min_map = std::min(width * 0.36f, 208.0f + pad);
  auto* storage = ImGui::GetStateStorage();
  const auto source_id = ImGui::GetID("##SourceFraction");
  const auto tile_id = ImGui::GetID("##AssembledFraction");
  const float source_default = has_assembled ? 0.29f : 0.35f;
  const float tile_default = 0.20f;
  const float left_w = std::clamp(
      std::floor(width * storage->GetFloat(source_id, source_default)),
      min_source, width - min_map - min_tile);
  const float tile_w =
      has_assembled
          ? std::clamp(
                std::floor(width * storage->GetFloat(tile_id, tile_default)),
                min_tile, std::max(min_tile, width - left_w - min_map))
          : 0.0f;
  const float height = std::max(1.0f, avail.y);
  auto divider = [&](const char* id, ImGuiID key, float pane, float minimum,
                     float maximum, float initial) {
    ImGui::SameLine(0.0f, 0.0f);
    gui::VerticalPanelSplitterOptions options;
    options.width = grip;
    options.hit_slop = 0.0f;
    options.reset_value = width * initial;
    options.show_width_tooltip = false;
    const auto result = gui::DrawVerticalPanelSplitter(
        id, height, &pane, minimum, std::max(minimum, maximum), options);
    if (result.reset_requested) {
      storage->SetFloat(key, initial);
    } else if (result.dragging || result.cancelled) {
      storage->SetFloat(key, pane / width);
    }
    if (result.hovered && !result.active) {
      ImGui::SetTooltip("%s", tr("Drag to resize. Double-click to reset."));
    }
    ImGui::SameLine(0.0f, 0.0f);
  };

  ImGui::BeginChild("##FocusedSource", ImVec2(left_w, height),
                    ImGuiChildFlags_Borders);
  const ImVec2 source = ImGui::GetContentRegionAvail();
  const float cell = focused_tile::CellSizeFor(
      source.x, source.y - 5.0f * ImGui::GetTextLineHeightWithSpacing(), 1.0f,
      96.0f);
  ImGui::TextUnformatted(tr("Source tile (edit here)"));
  DrawFocusedTileCanvas(cell);
  {
    const auto* target = state_->SourceTarget();
    const auto local = focused_tile::LocalPixelFromScreen(
        ImGui::GetMousePos().x, ImGui::GetMousePos().y,
        ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y, cell);
    if (local && ImGui::IsItemHovered()) {
      ImGui::TextDisabled("(%d, %d) = %d", local->first, local->second,
                          static_cast<int>(FocusedReadPixel(
                              state_->current_sheet_id, rect.x + local->first,
                              rect.y + local->second)));
    } else if (target != nullptr) {
      ImGui::TextDisabled("Tile $%03X, sheet $%02X, color %d",
                          target->tile_index, state_->current_sheet_id,
                          static_cast<int>(state_->current_color_index));
    }
    if (target != nullptr && target->source_orientation_mask != 0) {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextDisabled("%s",
                          tr("Paint the unflipped source; flipped uses update "
                             "on the right."));
      ImGui::PopTextWrapPos();
    }
  }
  // Wheel over the source tile steps its Tile16 quadrant.
  HandleNavigationWheel(GraphicsNavRequest::Kind::kStepQuadrant,
                        quadrant_wheel_,
                        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows));
  ImGui::EndChild();
  divider("##ResizeSource", source_id, left_w, min_source,
          width - tile_w - min_map, source_default);
  if (has_assembled) {
    ImGui::BeginChild("##FocusedAssembled", ImVec2(tile_w, height),
                      ImGuiChildFlags_Borders);
    ImGui::TextUnformatted(tr("Live assembled tile"));
    const ImVec2 area = ImGui::GetContentRegionAvail();
    DrawFocusedAssembled(area.x, area.y);
    // Wheel over the assembled tile steps the Tile16s used on this map.
    HandleNavigationWheel(
        GraphicsNavRequest::Kind::kStepTile16, tile16_wheel_,
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows));
    ImGui::EndChild();
    divider("##ResizeAssembled", tile_id, tile_w, min_tile,
            width - left_w - min_map, tile_default);
  }
  ImGui::BeginChild("##FocusedContext", ImVec2(0, height),
                    ImGuiChildFlags_Borders);
  ImGui::TextUnformatted(tr("Live in context"));
  const auto& draw =
      focused_source_preview_ ? focused_source_preview_ : draw_source_preview_;
  if (draw) {
    draw();
  } else {
    ImGui::TextDisabled("%s", tr("No source preview available."));
  }
  // Hover the displayed map: wheel steps maps, click picks a Tile16 quadrant.
  HandleMapNavigation();
  ImGui::EndChild();
}

void PixelEditorPanel::set_zoom_level(float zoom) {
  if (!state_) {
    return;
  }
  const float safe_zoom = std::isfinite(zoom) ? zoom : 4.0f;
  state_->SetZoom(safe_zoom);
  fit_to_pane_ = false;
  fit_canvas_requested_ = false;
}

void PixelEditorPanel::set_live_preview_enabled(bool enabled) {
  if (live_preview_enabled_ == enabled) {
    return;
  }
  live_preview_enabled_ = enabled;
  if (enabled && state_) {
    if (state_->source_context && state_->source_context->render_preview) {
      show_source_preview_ = true;
    }
    if (!IsEditingScratch() && state_->on_sheet_modified &&
        state_->modified_sheets.contains(state_->current_sheet_id)) {
      state_->on_sheet_modified(state_->current_sheet_id);
    }
  }
  if (on_live_preview_changed_) {
    on_live_preview_changed_(enabled);
  }
}

const core::PaletteCatalog* PixelEditorPanel::ResolvePaletteCatalog() const {
  if (palette_catalog_provider_) {
    if (const auto* provided = palette_catalog_provider_()) {
      return provided;
    }
  }
  const project::YazeProject* proj =
      project_provider_ ? project_provider_() : nullptr;
  if (!proj || proj->filepath.empty() || proj->palette_catalog_file.empty()) {
    return nullptr;
  }
  if (cached_metadata_project_path_ != proj->filepath ||
      cached_palette_catalog_file_ != proj->palette_catalog_file) {
    cached_metadata_project_path_ = proj->filepath;
    cached_palette_catalog_file_ = proj->palette_catalog_file;
    cached_palette_catalog_.reset();
    if (auto loaded = core::PaletteCatalog::LoadForProject(
            proj->filepath, proj->palette_catalog_file);
        loaded.ok()) {
      cached_palette_catalog_ = std::move(*loaded);
    }
  }
  return cached_palette_catalog_ ? &*cached_palette_catalog_ : nullptr;
}

const core::SheetAssociations* PixelEditorPanel::ResolveSheetAssociations()
    const {
  if (sheet_associations_provider_) {
    if (const auto* provided = sheet_associations_provider_()) {
      return provided;
    }
  }
  const project::YazeProject* proj =
      project_provider_ ? project_provider_() : nullptr;
  if (!proj) {
    return nullptr;
  }
  if (cached_metadata_project_path_ != proj->filepath ||
      cached_sheet_associations_file_ !=
          proj->graphics_sheets.sheet_associations_file) {
    cached_metadata_project_path_ = proj->filepath;
    cached_sheet_associations_file_ =
        proj->graphics_sheets.sheet_associations_file;
    cached_sheet_associations_.reset();
    if (auto loaded = core::SheetAssociations::Load(*proj); loaded.ok()) {
      cached_sheet_associations_ = std::move(*loaded);
    }
  }
  return cached_sheet_associations_ ? &*cached_sheet_associations_ : nullptr;
}

void PixelEditorPanel::StepZoom(int direction) {
  if (direction == 0) {
    return;
  }
  const float current = ActiveZoom();
  float next = current;
  if (direction > 0) {
    const float ceil_val = std::ceil(current);
    next = (std::abs(ceil_val - current) < 0.01f) ? (current + 1.0f) : ceil_val;
  } else {
    const float floor_val = std::floor(current);
    next =
        (std::abs(floor_val - current) < 0.01f) ? (current - 1.0f) : floor_val;
  }
  next = std::clamp(next, 1.0f, 16.0f);
  if (rendering_popout_key_.empty()) {
    fit_to_pane_ = false;
    fit_canvas_requested_ = false;
  }
  if (last_canvas_geometry_valid_ && rendering_popout_key_.empty()) {
    const ImVec2 center(
        last_canvas_inner_min_.x + last_canvas_inner_size_.x * 0.5f,
        last_canvas_inner_min_.y + last_canvas_inner_size_.y * 0.5f);
    ApplyCenteredZoom(next, center, false);
  } else {
    SetActiveZoom(next);
  }
}

void PixelEditorPanel::ApplyCenteredZoom(float new_zoom, ImVec2 anchor_screen,
                                         bool anchor_in_canvas) {
  const float old_zoom = ActiveZoom();
  const float clamped =
      std::clamp(std::isfinite(new_zoom) ? new_zoom : 4.0f, 1.0f, 16.0f);
  if (rendering_popout_key_.empty()) {
    fit_to_pane_ = false;
    fit_canvas_requested_ = false;
  }
  SetActiveZoom(clamped);
  if (rendering_popout_key_.empty()) {
    last_seen_state_zoom_ = clamped;
  }
  if (std::abs(clamped - old_zoom) < 1e-4f) {
    return;
  }
  const int sheet_w = std::max(1, ActiveCanvasWidth());
  const int sheet_h = std::max(1, ActiveCanvasHeight());
  if (!rendering_popout_key_.empty()) {
    if (anchor_in_canvas) {
      ImGuiWindow* win = ImGui::GetCurrentWindowRead();
      if (win != nullptr) {
        const ImVec2 inner_min = win->InnerRect.Min;
        const ImVec2 inner_sz = win->InnerRect.GetSize();
        const ImVec2 origin = ActiveCanvas().zero_point();
        const float anchor_px = (anchor_screen.x - origin.x) / old_zoom;
        const float anchor_py = (anchor_screen.y - origin.y) / old_zoom;
        const float pad_x_new =
            std::max(0.0f, std::floor((inner_sz.x - sheet_w * clamped) * 0.5f));
        const float pad_y_new =
            std::max(0.0f, std::floor((inner_sz.y - sheet_h * clamped) * 0.5f));
        const float anchor_local_x = anchor_screen.x - inner_min.x;
        const float anchor_local_y = anchor_screen.y - inner_min.y;
        ImGui::SetScrollX(
            std::max(0.0f, pad_x_new + anchor_px * clamped - anchor_local_x));
        ImGui::SetScrollY(
            std::max(0.0f, pad_y_new + anchor_py * clamped - anchor_local_y));
      }
    }
    return;
  }

  if (!last_canvas_geometry_valid_) {
    return;
  }
  const ImVec2 eff_anchor =
      anchor_in_canvas
          ? anchor_screen
          : ImVec2(last_canvas_inner_min_.x + last_canvas_inner_size_.x * 0.5f,
                   last_canvas_inner_min_.y + last_canvas_inner_size_.y * 0.5f);
  const float anchor_px = (eff_anchor.x - last_canvas_origin_.x) / old_zoom;
  const float anchor_py = (eff_anchor.y - last_canvas_origin_.y) / old_zoom;
  const float pad_x_new = std::max(
      0.0f, std::floor((last_canvas_inner_size_.x - sheet_w * clamped) * 0.5f));
  const float pad_y_new = std::max(
      0.0f, std::floor((last_canvas_inner_size_.y - sheet_h * clamped) * 0.5f));
  const float anchor_local_x = eff_anchor.x - last_canvas_inner_min_.x;
  const float anchor_local_y = eff_anchor.y - last_canvas_inner_min_.y;
  const ImVec2 target_scroll(
      std::max(0.0f, pad_x_new + anchor_px * clamped - anchor_local_x),
      std::max(0.0f, pad_y_new + anchor_py * clamped - anchor_local_y));
  pending_canvas_scroll_ = target_scroll;
  last_rendered_zoom_ = clamped;
  if (anchor_in_canvas) {
    ImGui::SetScrollX(target_scroll.x);
    ImGui::SetScrollY(target_scroll.y);
  }
}

void PixelEditorPanel::Draw(bool* p_open) {
  // WindowContent interface - delegate to Update()
  Update().IgnoreError();
}

absl::Status PixelEditorPanel::Update() {
  // Drop stale active_scratch_asset_id if the asset was removed.
  if (state_->active_scratch_asset_id.has_value() && !IsEditingScratch()) {
    state_->active_scratch_asset_id.reset();
  }
  const bool external_zoom_changed =
      std::abs(state_->zoom_level - last_seen_state_zoom_) > 1e-4f;
  const auto& frame_io = ImGui::GetIO();
  if (ShouldCancelPixelStroke(is_drawing_, frame_io.WantTextInput,
                              ImGui::IsKeyPressed(ImGuiKey_Escape, false),
                              ImGui::IsMouseClicked(ImGuiMouseButton_Right),
                              frame_io.KeyShift)) {
    CancelActiveStroke();
  }
  HandleFloatingPasteKeys();
  if (FocusedTileEditActive()) {
    // Source-opened edits land on the one source tile, not the whole sheet.
    if (FocusedEntryNeeded()) {
      EnterFocusedTileEdit();
    }
    DrawFocusedTileEdit();
    FinishReleasedGesture();
    last_seen_state_zoom_ = state_->zoom_level;
    return absl::OkStatus();
  }
  HandleCanvasShortcuts(external_zoom_changed);

  // Two-tier progressive-disclosure bar above the sheet/toolbox:
  // Row 1: Context Bar (Title + Role badge, Palette/Subpalette, Zoom, Live Preview)
  DrawActiveContextBar();
  // Row 2: Primary Tool Strip (Essential tools, Grid, Undo/Redo, Save/Apply, Donor, Tools, + New)
  DrawPrimaryToolStrip();

  // Optional contextual sub-strips (zero vertical space when inactive):
  if (!IsEditingScratch() && state_->source_context &&
      state_->source_context->owner == state_->game_data) {
    DrawSourceContext();
  }
  if (donor_.open) {
    DrawDonorDrawer();
  }
  if (!IsEditingScratch()) {
    SyncAnnotationTarget();
    const bool was_active = annotation_tool_.active();
    annotation_tool_.DrawControls(/*interactive=*/!HasActiveStroke(),
                                  /*include_toggles=*/false);
    if (!was_active && annotation_tool_.active()) {
      FinishGesture();
    }
  }

  const auto& style = ImGui::GetStyle();
  const float frame_h = ImGui::GetFrameHeight();
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const bool metrics_changed =
      std::abs(last_footer_frame_height_ - frame_h) > 0.5f ||
      avail_w + 4.0f < last_footer_avail_w_;
  const float estimated_rows = (avail_w < frame_h * 14.5f) ? 3.0f : 2.0f;
  const float fallback_footer_h =
      ImGui::GetFrameHeightWithSpacing() * estimated_rows +
      style.ItemSpacing.y * 2.0f + 2.0f;
  const float footer_height = (!metrics_changed && last_footer_height_ > 1.0f)
                                  ? last_footer_height_
                                  : fallback_footer_h;

  ImGui::BeginChild("##PixelEditorContent", ImVec2(0, -footer_height),
                    ImGuiChildFlags_None);
  const ImVec2 content_avail = ImGui::GetContentRegionAvail();
  const float btn_size = frame_h;
  const float toolbox_width = btn_size * 2.0f + style.ItemSpacing.x +
                              style.WindowPadding.x * 2.0f + 2.0f;
  const float gap = style.ItemSpacing.x;

  ImGui::BeginChild("##PixelToolbox", ImVec2(toolbox_width, 0),
                    ImGuiChildFlags_Borders);
  DrawLeftToolbox();
  ImGui::EndChild();
  ImGui::SameLine();

  const float font = ImGui::GetFontSize();
  const float right_avail_w =
      std::max(1.0f, content_avail.x - toolbox_width - gap);
  const bool preview = !IsEditingScratch() && show_source_preview_ &&
                       draw_source_preview_ && state_->source_context &&
                       state_->source_context->owner == state_->game_data &&
                       state_->source_context->render_preview;
  const bool beside = preview && right_avail_w >= 48 * font;
  const float preview_width =
      std::clamp(right_avail_w * 0.30f, 14 * font, 22 * font);
  const float preview_height = std::min(content_avail.y * 0.38f, 18 * font);
  const ImVec2 canvas_size(
      beside ? std::max(1.0f, right_avail_w - preview_width - gap)
             : right_avail_w,
      preview && !beside ? std::max(1.0f, content_avail.y - preview_height -
                                              style.ItemSpacing.y)
                         : 0);
  // If zoom changed outside mouse-wheel (buttons, shortcuts, set_zoom_level),
  // compute a centered scroll target before opening ##CanvasArea.
  const bool same_target =
      last_canvas_geometry_valid_ &&
      last_rendered_sheet_ == state_->current_sheet_id &&
      last_rendered_scratch_id_ == state_->active_scratch_asset_id;
  if (same_target && !fit_canvas_requested_ && !fit_to_pane_ &&
      std::abs(state_->zoom_level - last_rendered_zoom_) > 1e-4f &&
      !pending_canvas_scroll_.has_value()) {
    const int sheet_w = std::max(1, ActiveCanvasWidth());
    const int sheet_h = std::max(1, ActiveCanvasHeight());
    const float old_z = last_rendered_zoom_;
    const float new_z = state_->zoom_level;
    const float center_x =
        last_canvas_inner_min_.x + last_canvas_inner_size_.x * 0.5f;
    const float center_y =
        last_canvas_inner_min_.y + last_canvas_inner_size_.y * 0.5f;
    const float anchor_px = (center_x - last_canvas_origin_.x) / old_z;
    const float anchor_py = (center_y - last_canvas_origin_.y) / old_z;
    const float pad_x_new = std::max(
        0.0f, std::floor((last_canvas_inner_size_.x - sheet_w * new_z) * 0.5f));
    const float pad_y_new = std::max(
        0.0f, std::floor((last_canvas_inner_size_.y - sheet_h * new_z) * 0.5f));
    pending_canvas_scroll_ =
        ImVec2(std::max(0.0f, pad_x_new + anchor_px * new_z -
                                  last_canvas_inner_size_.x * 0.5f),
               std::max(0.0f, pad_y_new + anchor_py * new_z -
                                  last_canvas_inner_size_.y * 0.5f));
  }
  if (fit_canvas_requested_) {
    pending_canvas_scroll_.reset();
    ImGui::SetNextWindowScroll(ImVec2(0, 0));
  } else if (pending_canvas_scroll_.has_value()) {
    const float new_z = state_->zoom_level;
    const float cw = std::max(1, ActiveCanvasWidth()) * new_z;
    const float ch = std::max(1, ActiveCanvasHeight()) * new_z;
    const float pad_x =
        last_canvas_geometry_valid_
            ? std::max(0.0f,
                       std::floor((last_canvas_inner_size_.x - cw) * 0.5f))
            : 0.0f;
    const float pad_y =
        last_canvas_geometry_valid_
            ? std::max(0.0f,
                       std::floor((last_canvas_inner_size_.y - ch) * 0.5f))
            : 0.0f;
    const float min_h =
        last_canvas_geometry_valid_
            ? std::max(ch + pad_y,
                       ImGui::GetFrameHeightWithSpacing() + pad_y + ch)
            : ch;
    ImGui::SetNextWindowContentSize(ImVec2(pad_x + cw, min_h));
    ImGui::SetNextWindowScroll(*pending_canvas_scroll_);
    pending_canvas_scroll_.reset();
  }
  const auto& io = ImGui::GetIO();
  const bool zoom_wheel_mod = io.KeyAlt || io.KeyCtrl || io.KeySuper ||
                              state_->current_tool == PixelTool::kHand;
  const ImGuiWindowFlags canvas_flags =
      ImGuiWindowFlags_HorizontalScrollbar |
      (zoom_wheel_mod ? ImGuiWindowFlags_NoScrollWithMouse : 0);
  ImGui::BeginChild("##CanvasArea", canvas_size, ImGuiChildFlags_None,
                    canvas_flags);
  DrawCanvas();
  ImGui::EndChild();
  if (preview) {
    if (beside) {
      ImGui::SameLine();
    }
    ImGui::BeginChild(
        "##SourceUsagePreview",
        beside ? ImVec2(preview_width, 0) : ImVec2(0, preview_height),
        ImGuiChildFlags_None);
    draw_source_preview_();
    ImGui::EndChild();
  }
  ImGui::EndChild();

  const float footer_start_y = ImGui::GetCursorPosY();
  DrawColorPicker();
  DrawStatusBar();
  const float footer_end_y = ImGui::GetCursorPosY();
  last_footer_height_ =
      std::max(fallback_footer_h * 0.5f,
               footer_end_y - footer_start_y + style.ItemSpacing.y);
  last_footer_frame_height_ = frame_h;
  last_footer_avail_w_ = avail_w;
  last_seen_state_zoom_ = state_->zoom_level;

  FinishReleasedGesture();
  DrawNewGraphicModal();
  DrawPoppedOutCanvases();

  return absl::OkStatus();
}

bool PixelEditorPanel::IsActiveCanvasPoppedOut() const {
  if (state_->active_scratch_asset_id.has_value()) {
    const uint64_t id = *state_->active_scratch_asset_id;
    return std::find(popped_out_scratch_assets_.begin(),
                     popped_out_scratch_assets_.end(),
                     id) != popped_out_scratch_assets_.end();
  }
  const uint16_t sheet_id = state_->current_sheet_id;
  return std::find(popped_out_sheets_.begin(), popped_out_sheets_.end(),
                   sheet_id) != popped_out_sheets_.end();
}

void PixelEditorPanel::PopOutActiveCanvas() {
  if (state_->active_scratch_asset_id.has_value()) {
    const uint64_t id = *state_->active_scratch_asset_id;
    if (std::find(popped_out_scratch_assets_.begin(),
                  popped_out_scratch_assets_.end(),
                  id) == popped_out_scratch_assets_.end()) {
      popped_out_scratch_assets_.push_back(id);
    }
    focus_popout_key_ =
        absl::StrFormat("scratch_%llu", static_cast<unsigned long long>(id));
    return;
  }
  const uint16_t sheet_id = state_->current_sheet_id;
  if (std::find(popped_out_sheets_.begin(), popped_out_sheets_.end(),
                sheet_id) == popped_out_sheets_.end()) {
    popped_out_sheets_.push_back(sheet_id);
  }
  focus_popout_key_ = absl::StrFormat("sheet_%02X", sheet_id);
}

void PixelEditorPanel::ClosePoppedOutCanvas(uint16_t sheet_id) {
  popped_out_sheets_.erase(std::remove(popped_out_sheets_.begin(),
                                       popped_out_sheets_.end(), sheet_id),
                           popped_out_sheets_.end());
  popout_canvases_.erase(absl::StrFormat("sheet_%02X", sheet_id));
}

void PixelEditorPanel::ClosePoppedOutScratchCanvas(uint64_t asset_id) {
  popped_out_scratch_assets_.erase(
      std::remove(popped_out_scratch_assets_.begin(),
                  popped_out_scratch_assets_.end(), asset_id),
      popped_out_scratch_assets_.end());
  popout_canvases_.erase(absl::StrFormat(
      "scratch_%llu", static_cast<unsigned long long>(asset_id)));
  if (auto it = popout_scratch_bitmaps_.find(asset_id);
      it != popout_scratch_bitmaps_.end()) {
    gfx::Arena::Get().RetireBitmap(it->second.bitmap);
    popout_scratch_bitmaps_.erase(it);
  }
}

void PixelEditorPanel::DrawActiveContextBar() {
  gui::StyleVarGuard spacing_guard(ImGuiStyleVar_ItemSpacing,
                                   ImVec2(4, ImGui::GetStyle().ItemSpacing.y));
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float btn_size = ImGui::GetFrameHeight();
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  auto place_inline = [&](float next_w) {
    if (ImGui::GetItemRectMax().x + sp + next_w <= row_right) {
      ImGui::SameLine();
    }
  };

  const GraphicsScratchAsset* scratch = ActiveScratchAsset();
  const auto* binding = (scratch != nullptr && scratch_view_ != nullptr)
                            ? scratch_view_->BindingFor(scratch->id)
                            : nullptr;
  const std::optional<zelda3::GfxSheetInventory> empty_inv;
  const auto& inventory = inventory_getter_ ? inventory_getter_() : empty_inv;
  const core::SheetAssociations* associations = ResolveSheetAssociations();
  const SheetRoleInfo role_info = ResolveActiveSheetRole(
      *state_, scratch_view_, scratch, inventory, associations);

  // 1. Active sheet/asset title + semantic role badge ("Pixel context pill").
  std::string title_text;
  if (binding != nullptr && scratch != nullptr) {
    title_text = absl::StrFormat("[%s] %s", role_info.badge,
                                 TruncateLabel(binding->asset_label, 18));
  } else if (scratch != nullptr) {
    title_text = absl::StrFormat("[%s %dbpp] %s", role_info.badge, scratch->bpp,
                                 TruncateLabel(scratch->name, 16));
  } else {
    std::string sheet_label;
    if (const project::YazeProject* proj =
            project_provider_ ? project_provider_() : nullptr) {
      sheet_label =
          core::GetGraphicsSheetLabel(*proj, state_->current_sheet_id);
    }
    if (sheet_label.empty() && associations != nullptr) {
      if (const auto* assoc = associations->Find(state_->current_sheet_id)) {
        sheet_label = assoc->label;
      }
    }
    if (!sheet_label.empty()) {
      title_text = absl::StrFormat("[%s] $%02X %s", role_info.badge,
                                   state_->current_sheet_id,
                                   TruncateLabel(sheet_label, 14));
    } else {
      title_text = absl::StrFormat("[%s] Sheet $%02X", role_info.badge,
                                   state_->current_sheet_id);
    }
  }

  {
    const bool use_primary_pill =
        (scratch != nullptr) || (state_->current_sheet_id >= 0xDF);
    const ImVec4 pill_bg = use_primary_pill
                               ? gui::GetPrimaryVec4()
                               : ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
    const ImVec4 pill_fg =
        use_primary_pill
            ? ContrastTextForFill(pill_bg)
            : (state_->current_sheet_id < 0xDF && scratch == nullptr
                   ? gui::GetWarningColor()
                   : gui::GetPrimaryVec4());
    gui::StyleColorGuard bg_guard(ImGuiCol_Button, pill_bg);
    gui::StyleColorGuard text_guard(ImGuiCol_Text, pill_fg);
    if (ImGui::SmallButton((title_text + "##PixelCtxPill").c_str())) {
      ImGui::OpenPopup("Pixel Inspector");
    }
    gui::AutoRegisterLastItem("button", "Pixel context pill");
  }
  if (ImGui::IsItemHovered()) {
    if (binding != nullptr && scratch != nullptr) {
      ImGui::SetTooltip(
          "%s (%dbpp %s)\nPage: %s (%zu/%zu)\nClick for details",
          binding->asset_label.c_str(), scratch->bpp, role_info.full_name,
          binding->page_label.empty() ? "-" : binding->page_label.c_str(),
          binding->page_index + 1, binding->page_count);
    } else if (scratch != nullptr) {
      ImGui::SetTooltip("%s (%dbpp %s)\nClick for sheet details & panels",
                        scratch->name.c_str(), scratch->bpp,
                        role_info.full_name);
    } else {
      bool high_half = false;
      if (const auto* preview_sel =
              state_->PreviewPalette(state_->current_sheet_id);
          preview_sel != nullptr && preview_sel->half_offset >= 8) {
        high_half = true;
      } else if (const auto* src = state_->SourceTarget();
                 src != nullptr && src->IsHighHalf3bpp()) {
        high_half = true;
      }
      const bool is_shared_global = state_->current_sheet_id < 0xDF;
      const bool oosg =
          !is_shared_global &&
          CanEditOosgWorldSheet(*state_, state_->current_sheet_id);
      const std::string world_line =
          oosg ? absl::StrFormat("\nEditing world: %s",
                                 OosgWorldDisplayName(state_->oosg_edit_world))
               : std::string();
      ImGui::SetTooltip(
          "Sheet $%02X · Role: %s\n%s (3BPP 0–7 -> %s half)%s\nClick for "
          "inspector & diagnostics",
          state_->current_sheet_id, role_info.full_name,
          is_shared_global ? "Shared Global $00–$DE" : "OOSG window $DF–$FE",
          high_half ? "high 8–15" : "low 0–7", world_line.c_str());
    }
  }
  if (ImGui::BeginPopup("Pixel Inspector")) {
    DrawInspectorPopupContent();
    ImGui::EndPopup();
  }

  // Per-world OOSG plane picker — matches what dungeon/overworld canvases draw.
  if (scratch == nullptr &&
      CanEditOosgWorldSheet(*state_, state_->current_sheet_id)) {
    const int world_count = OosgEditableWorldCount(*state_);
    if (world_count > 0) {
      if (static_cast<int>(state_->oosg_edit_world) >= world_count) {
        state_->oosg_edit_world = zelda3::GfxSheetWindowWorld::kDungeon;
        if (static_cast<int>(state_->oosg_edit_world) >= world_count) {
          state_->oosg_edit_world = zelda3::GfxSheetWindowWorld::kLightWorld;
        }
      }
      const float combo_w = gui::ScaledPx(88.0f);
      place_inline(combo_w);
      ImGui::SetNextItemWidth(combo_w);
      const int current = static_cast<int>(state_->oosg_edit_world);
      if (ImGui::BeginCombo("##OosgEditWorld",
                            OosgWorldDisplayName(state_->oosg_edit_world))) {
        for (int w = 0; w < world_count; ++w) {
          const auto world = static_cast<zelda3::GfxSheetWindowWorld>(w);
          const bool selected = w == current;
          if (ImGui::Selectable(OosgWorldDisplayName(world), selected) &&
              !selected) {
            FinishReleasedGesture();
            CancelActiveStroke();
            if (state_->modified_sheets.contains(state_->current_sheet_id)) {
              SyncEditorSheetToOosgWindow(*state_, state_->current_sheet_id,
                                          state_->oosg_edit_world);
            }
            state_->oosg_edit_world = world;
            LoadOosgWorldIntoEditor(*state_, state_->current_sheet_id, world)
                .IgnoreError();
          }
          if (selected) {
            ImGui::SetItemDefaultFocus();
          }
        }
        ImGui::EndCombo();
      }
      gui::AutoRegisterLastItem("combo", "OOSG edit world");
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Which OOSG window world this sheet paints.\n"
            "Dungeon rooms and overworld maps read their assigned world.");
      }
    }
  }

  // Optional custom multi-page stepper when editing a multi-page manifest asset.
  if (binding != nullptr && binding->page_count > 1 && custom_page_stepper_) {
    const bool can_prev = !HasActiveStroke() && binding->page_index > 0;
    const bool can_next =
        !HasActiveStroke() && (binding->page_index + 1) < binding->page_count;
    const std::string page_btn_text = absl::StrFormat(
        "Page %zu/%zu", binding->page_index + 1, binding->page_count);
    const float stepper_w = ImGui::CalcTextSize(page_btn_text.c_str()).x +
                            btn_size * 2.0f + sp * 3.0f;
    place_inline(stepper_w);
    {
      gui::DisabledScope prev_dis(!can_prev);
      if (gui::CenteredIconButton(ICON_MD_CHEVRON_LEFT "##PrevCustomPage",
                                  btn_size) &&
          can_prev) {
        const auto st =
            custom_page_stepper_(binding->asset_id, binding->page_index - 1);
        scratch_action_status_ = st.ok() ? "" : std::string(st.message());
        scratch_action_is_error_ = !st.ok();
        return;
      }
      gui::AutoRegisterLastItem("button", "Previous custom page");
      HOVER_HINT("Open the previous page of this custom sheet");
    }
    ImGui::SameLine();
    {
      gui::DisabledScope jump_dis(HasActiveStroke());
      const std::string page_btn = page_btn_text + "##CustomPageJump";
      if (ImGui::SmallButton(page_btn.c_str()) && custom_page_quick_picker_) {
        ImGui::OpenPopup("CustomPageQuickJump");
      }
      gui::AutoRegisterLastItem("button", "Custom page picker");
      HOVER_HINT("Pick any page in this custom asset");
    }
    if (ImGui::BeginPopup("CustomPageQuickJump")) {
      if (custom_page_quick_picker_ &&
          custom_page_quick_picker_(binding->asset_id, binding->page_index)) {
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
    ImGui::SameLine();
    {
      gui::DisabledScope next_dis(!can_next);
      if (gui::CenteredIconButton(ICON_MD_CHEVRON_RIGHT "##NextCustomPage",
                                  btn_size) &&
          can_next) {
        const auto st =
            custom_page_stepper_(binding->asset_id, binding->page_index + 1);
        scratch_action_status_ = st.ok() ? "" : std::string(st.message());
        scratch_action_is_error_ = !st.ok();
        return;
      }
      gui::AutoRegisterLastItem("button", "Next custom page");
      HOVER_HINT("Open the next page of this custom sheet");
    }
  }

  // 2. Human-readable Palette + Subpalette quick selector pill/combo.
  DrawQuickPaletteSelector();

  // 3. Compact Zoom cluster (-, %, +, Fit).
  DrawZoomCluster();

  // 4. Live Preview toggle (syncs edits live to open Overworld/Dungeon views).
  {
    const char* live_lbl = ICON_MD_PREVIEW " Live##CtxLivePreview";
    const float live_w = ImGui::CalcTextSize(ICON_MD_PREVIEW " Live").x + pad_x;
    place_inline(live_w);
    std::optional<gui::StyleColorGuard> live_bg;
    std::optional<gui::StyleColorGuard> live_fg;
    if (live_preview_enabled_) {
      const ImVec4 primary = gui::GetPrimaryVec4();
      live_bg.emplace(ImGuiCol_Button, primary);
      live_fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
    }
    if (ImGui::SmallButton(live_lbl)) {
      set_live_preview_enabled(!live_preview_enabled_);
    }
    gui::AutoRegisterLastItem("button", "Live Preview toggle");
    HOVER_HINT(live_preview_enabled_
                   ? "Live Preview ON: sync edits live to open Overworld / "
                     "Dungeon & Usage Preview views"
                   : "Live Preview OFF: defer cross-view updates until stroke "
                     "finish or re-enabled");
  }

  // 5. Assembled preview & Pop Out / Dock & Sheet Browser toggles.
  {
    const char* asm_visible = ICON_MD_GRID_VIEW " Assembled";
    const float preview_w = ImGui::CalcTextSize(asm_visible).x + pad_x;
    place_inline(preview_w);
    std::optional<gui::StyleColorGuard> btn_col;
    std::optional<gui::StyleColorGuard> txt_col;
    if (binding != nullptr) {
      const ImVec4 primary = gui::GetPrimaryVec4();
      btn_col.emplace(ImGuiCol_Button, primary);
      txt_col.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
    }
    if (ImGui::SmallButton(ICON_MD_GRID_VIEW " Assembled##PreviewAssembled")) {
      if (preview_assembled_cb_) {
        preview_assembled_cb_();
      } else if (toggle_panel_) {
        toggle_panel_("graphics.usage_preview");
      }
    }
    gui::AutoRegisterLastItem("button", "Preview Assembled");
    HOVER_HINT("Focus the Assembled / Usage Preview pane");
  }

  {
    const bool popped = IsActiveCanvasPoppedOut();
    const char* popout_label =
        popped ? (ICON_MD_TAB " Dock") : (ICON_MD_OPEN_IN_NEW " Pop Out");
    const float popout_w = ImGui::CalcTextSize(popout_label).x + pad_x;
    place_inline(popout_w);
    if (ImGui::SmallButton(popout_label)) {
      if (popped) {
        if (state_->active_scratch_asset_id.has_value()) {
          ClosePoppedOutScratchCanvas(*state_->active_scratch_asset_id);
        } else {
          ClosePoppedOutCanvas(state_->current_sheet_id);
        }
      } else {
        PopOutActiveCanvas();
      }
    }
    gui::AutoRegisterLastItem("button", "Pop Out");
    HOVER_HINT(popped
                   ? "Return this canvas back into the main editor tabs"
                   : "Pop out the active canvas into a clean floating window");
  }

  if (panel_visible_ && toggle_panel_) {
    place_inline(btn_size);
    const bool browser_open = panel_visible_("graphics.sheet_browser_v2");
    std::optional<gui::StyleColorGuard> sel;
    if (browser_open) {
      sel.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (gui::CenteredIconButton(ICON_MD_VIEW_LIST "##ToggleSheetBrowser",
                                btn_size)) {
      toggle_panel_("graphics.sheet_browser_v2");
    }
    gui::AutoRegisterLastItem("button", "Toggle Sheet Browser");
    HOVER_HINT(browser_open ? "Hide Sheet Browser" : "Show Sheet Browser");
  } else if (sheet_browser_visible_ && set_sheet_browser_visible_) {
    place_inline(btn_size);
    const bool visible = sheet_browser_visible_();
    std::optional<gui::StyleColorGuard> sel;
    if (visible) {
      sel.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (gui::CenteredIconButton(ICON_MD_VIEW_LIST "##ToggleSheetBrowser",
                                btn_size)) {
      set_sheet_browser_visible_(!visible);
    }
    gui::AutoRegisterLastItem("button", "Toggle Sheet Browser");
    HOVER_HINT(visible ? "Hide Sheet Browser to expand the canvas"
                       : "Show Sheet Browser");
  }
}

void PixelEditorPanel::DrawQuickPaletteSelector() {
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  auto place_inline = [&](float next_w) {
    if (ImGui::GetItemRectMax().x + sp + next_w <= row_right) {
      ImGui::SameLine();
    }
  };

  const GraphicsScratchAsset* scratch = ActiveScratchAsset();
  const auto* binding = (scratch != nullptr && scratch_view_ != nullptr)
                            ? scratch_view_->BindingFor(scratch->id)
                            : nullptr;
  const core::PaletteCatalog* catalog = ResolvePaletteCatalog();
  const core::SheetAssociations* associations = ResolveSheetAssociations();
  const std::optional<zelda3::GfxSheetInventory> empty_inv;
  const auto& inventory = inventory_getter_ ? inventory_getter_() : empty_inv;
  const SheetRoleInfo role_info = ResolveActiveSheetRole(
      *state_, scratch_view_, scratch, inventory, associations);

  if (scratch != nullptr) {
    std::string pal_text =
        (binding != nullptr && !binding->palette_label.empty())
            ? binding->palette_label
            : absl::StrFormat("%dbpp Pal", scratch->bpp);
    const std::string btn_label = absl::StrFormat(
        ICON_MD_PALETTE " %s##CtxQuickPalBtn", TruncateLabel(pal_text, 18));
    place_inline(ImGui::CalcTextSize(btn_label.c_str()).x + pad_x);
    if (ImGui::SmallButton(btn_label.c_str())) {
      ImGui::OpenPopup("QuickScratchPalettePopup");
    }
    gui::AutoRegisterLastItem("button", "Quick palette selector");
    HOVER_HINT(
        "Inspect or switch starter palette for this scratch/custom asset");
    if (ImGui::BeginPopup("QuickScratchPalettePopup")) {
      ImGui::TextColored(gui::GetPrimaryVec4(), "%s (%dbpp)", pal_text.c_str(),
                         scratch->bpp);
      const int max_colors = 1 << scratch->bpp;
      for (int i = 0; i < max_colors; ++i) {
        if (i > 0 && i % 8 != 0) {
          ImGui::SameLine(0.0f, 3.0f);
        }
        const uint16_t c = scratch->palette[i];
        const ImVec4 col((c & 31) / 31.0f, ((c >> 5) & 31) / 31.0f,
                         ((c >> 10) & 31) / 31.0f, i == 0 ? 0.25f : 1.0f);
        ImGui::ColorButton(absl::StrFormat("##QScratchPal%d", i).c_str(), col,
                           ImGuiColorEditFlags_NoTooltip, ImVec2(18, 18));
      }
      if (binding == nullptr &&
          (!scratch_view_ ||
           !scratch_view_->IsPreviewBridgeAsset(scratch->id))) {
        ImGui::Separator();
        ImGui::TextDisabled("Apply Starter Preset:");
        const char* presets[] = {"Overworld Main", "Dungeon Main",
                                 "Sprite Aux 1", "Link Armor", "Grayscale"};
        for (int p = 0; p < 5; ++p) {
          if (ImGui::Selectable(presets[p])) {
            if (auto* mut = ActiveScratchAsset()) {
              mut->palette = BuildPresetPalette(p, mut->bpp);
              scratch_view_->NotifyAssetPixelsMutated(mut->id);
            }
          }
        }
      }
      ImGui::EndPopup();
    }
    return;
  }

  if (const auto* target = state_->SourceTarget()) {
    const std::string src_label =
        absl::StrFormat(ICON_MD_PALETTE " Source (%s)##CtxQuickPalBtn",
                        target->IsHighHalf3bpp() ? "Hi" : "Lo");
    place_inline(ImGui::CalcTextSize(src_label.c_str()).x + pad_x);
    if (ImGui::SmallButton(src_label.c_str())) {
      ImGui::OpenPopup("Source details");
    }
    gui::AutoRegisterLastItem("button", "Quick palette selector");
    HOVER_HINT("Palette controlled by the source Overworld/Dungeon editor");
    return;
  }

  const uint16_t sheet_id = state_->current_sheet_id;
  const auto* selected = state_->PreviewPalette(sheet_id);
  const bool can_preview =
      state_->game_data != nullptr &&
      gfx::Arena::Get().gfx_sheets_owner() == state_->game_data;

  std::string summary = "Loaded Colors";
  if (selected != nullptr) {
    if (selected->group.empty()) {
      summary = !selected->label.empty() ? selected->label : "Custom .pal";
    } else {
      summary = HumanPaletteName(selected->group, selected->palette, catalog);
      if (can_preview) {
        const auto resolved =
            ResolveGraphicsPreviewPalette(*state_->game_data, *selected);
        if (resolved.ok()) {
          const auto row_layout = internal::GetPaletteRowLayout(
              selected->group, resolved->row_count > 1 ? 16 : 8);
          if (resolved->row_count > 1 || row_layout.colors_per_row >= 15) {
            absl::StrAppend(
                &summary, " · ",
                HumanSubpaletteRowName(
                    selected->group, selected->palette, selected->row,
                    resolved->row_count, selected->half_offset,
                    row_layout.colors_per_row, sheet_id, catalog));
          }
        }
      }
    }
  }

  const std::string pal_btn_text = absl::StrFormat(
      ICON_MD_PALETTE " %s##CtxQuickPalBtn", TruncateLabel(summary, 24));
  place_inline(ImGui::CalcTextSize(pal_btn_text.c_str()).x + pad_x);
  {
    std::optional<gui::StyleColorGuard> pal_bg;
    std::optional<gui::StyleColorGuard> pal_fg;
    if (selected != nullptr) {
      const ImVec4 primary = gui::GetPrimaryVec4();
      pal_bg.emplace(ImGuiCol_Button, primary);
      pal_fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
    }
    if (ImGui::SmallButton(pal_btn_text.c_str())) {
      ImGui::OpenPopup("QuickPalettePopup");
    }
    gui::AutoRegisterLastItem("button", "Quick palette selector");
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Active Palette: %s\nRole: %s\nClick to pick role-matched "
        "palettes & subpalettes",
        summary.c_str(), role_info.full_name);
  }

  ImGui::SetNextWindowSizeConstraints(
      ImVec2(gui::ScaledPx(300.0f), 0.0f),
      ImVec2(gui::ScaledPx(420.0f), ImGui::GetIO().DisplaySize.y * 0.75f));
  if (ImGui::BeginPopup("QuickPalettePopup")) {
    ImGui::TextColored(gui::GetPrimaryVec4(), "Palette & Subpalette (%s)",
                       role_info.full_name);
    if (!can_preview) {
      ImGui::TextDisabled("%s", tr("Load ROM graphics to preview palettes."));
      ImGui::EndPopup();
      return;
    }

    if (ImGui::SmallButton(tr("Reset to Loaded Colors"))) {
      SetGraphicsPreviewPalette(*state_, sheet_id, std::nullopt).IgnoreError();
    }
    ImGui::Separator();

    // 1. Project SheetAssociations / PaletteCatalog direct matches.
    bool drew_project_match = false;
    if (associations != nullptr) {
      if (const auto* assoc = associations->Find(sheet_id);
          assoc != nullptr && assoc->default_palette.has_value() &&
          !assoc->default_palette->group.empty()) {
        const auto& dp = *assoc->default_palette;
        const std::string lbl = absl::StrFormat(
            "Sheet Default: %s",
            dp.label.empty() ? HumanPaletteName(dp.group, dp.index, catalog)
                             : dp.label);
        if (ImGui::Selectable(lbl.c_str(), false)) {
          GraphicsPaletteSelection sel;
          sel.group = dp.group;
          sel.palette = dp.index;
          sel.row = dp.row;
          sel.half_offset = dp.half_offset;
          sel.label = dp.label;
          SetGraphicsPreviewPalette(*state_, sheet_id, sel).IgnoreError();
        }
        drew_project_match = true;
      }
    }
    if (catalog != nullptr) {
      const int sprite_val =
          sheet_id >= 0x73 ? static_cast<int>(sheet_id) - 0x73 : -1;
      for (const auto& entry : catalog->entries()) {
        for (const auto& usage : entry.usages) {
          const bool direct =
              std::find(usage.sheets.begin(), usage.sheets.end(),
                        static_cast<int>(sheet_id)) != usage.sheets.end();
          const bool spr =
              sprite_val >= 0 &&
              std::find(usage.sprite_sheets.begin(), usage.sprite_sheets.end(),
                        sprite_val) != usage.sprite_sheets.end();
          if (!direct && !spr) {
            continue;
          }
          const std::string match_lbl =
              absl::StrFormat("%s · %s (%s)##CatalogMatch", entry.name.c_str(),
                              usage.name.c_str(),
                              FriendlyPaletteGroupName(entry.group).c_str());
          if (ImGui::Selectable(match_lbl.c_str(), false)) {
            GraphicsPaletteSelection sel;
            sel.group = entry.group;
            sel.palette = entry.index;
            sel.row = usage.obj_row;
            sel.label = usage.name;
            SetGraphicsPreviewPalette(*state_, sheet_id, sel).IgnoreError();
          }
          drew_project_match = true;
        }
      }
    }
    if (drew_project_match) {
      ImGui::Separator();
    }

    // 2. Role-recommended groups.
    ImGui::TextDisabled("Recommended for %s:", role_info.badge);
    const auto rec_groups =
        RecommendedGroupsForRole(role_info.role, role_info.badge);
    const std::string active_group = selected ? selected->group : "";
    bool first_grp = true;
    for (const char* grp_name : rec_groups) {
      const auto* grp = state_->game_data->palette_groups.get_group(grp_name);
      if (!grp || grp->empty()) {
        continue;
      }
      if (!first_grp) {
        ImGui::SameLine();
      }
      first_grp = false;
      const bool is_sel = active_group == grp_name;
      std::optional<gui::StyleColorGuard> g_bg;
      std::optional<gui::StyleColorGuard> g_fg;
      if (is_sel) {
        const ImVec4 primary = gui::GetPrimaryVec4();
        g_bg.emplace(ImGuiCol_Button, primary);
        g_fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
      }
      if (ImGui::SmallButton(FriendlyPaletteGroupName(grp_name).c_str())) {
        GraphicsPaletteSelection sel;
        sel.group = grp_name;
        SetGraphicsPreviewPalette(*state_, sheet_id, sel).IgnoreError();
      }
    }

    // 3. Active Group's Named Palettes & Subpalette Rows / Halves.
    selected = state_->PreviewPalette(sheet_id);
    if (selected != nullptr && !selected->group.empty()) {
      auto choice = *selected;
      const auto* grp =
          state_->game_data->palette_groups.get_group(choice.group);
      const auto resolved =
          ResolveGraphicsPreviewPalette(*state_->game_data, choice);
      if (grp != nullptr && resolved.ok()) {
        ImGui::Separator();
        ImGui::TextDisabled("%s Palettes (%zu):",
                            FriendlyPaletteGroupName(choice.group).c_str(),
                            grp->size());
        ImGui::BeginChild(
            "##QuickPalList",
            ImVec2(0, std::min(180.0f, grp->size() * 24.0f + 8.0f)),
            ImGuiChildFlags_Borders);
        for (size_t idx = 0; idx < grp->size(); ++idx) {
          gui::IdScope p_scope(static_cast<int>(idx));
          const auto& pal = grp->palette_ref(idx);
          const bool is_cur = choice.palette == static_cast<int>(idx);
          const std::string pname = absl::StrFormat(
              "%02X · %s", static_cast<unsigned>(idx),
              HumanPaletteName(choice.group, static_cast<int>(idx), catalog));
          if (ImGui::Selectable(pname.c_str(), is_cur,
                                ImGuiSelectableFlags_AllowOverlap)) {
            choice.palette = static_cast<int>(idx);
            choice.row = 0;
            SetGraphicsPreviewPalette(*state_, sheet_id, choice).IgnoreError();
          }
          // Render up to 6 mini color swatches on the right side of the row.
          const int preview_sw = std::min<int>(static_cast<int>(pal.size()), 6);
          if (preview_sw > 0) {
            const ImVec2 item_max = ImGui::GetItemRectMax();
            const ImVec2 item_min = ImGui::GetItemRectMin();
            const float sw_sz =
                std::max(8.0f, (item_max.y - item_min.y) - 4.0f);
            auto* dl = ImGui::GetWindowDrawList();
            for (int c = 0; c < preview_sw; ++c) {
              const float sx =
                  item_max.x - (preview_sw - c) * (sw_sz + 2.0f) - 2.0f;
              const float sy = item_min.y + 2.0f;
              const ImVec4 rgb = gui::ConvertSnesColorToImVec4(pal[c]);
              dl->AddRectFilled(ImVec2(sx, sy), ImVec2(sx + sw_sz, sy + sw_sz),
                                ImGui::ColorConvertFloat4ToU32(rgb), 1.5f);
            }
          }
        }
        ImGui::EndChild();

        // Subpalette / Row & Half selector
        const auto& active_pal = grp->palette_ref(
            std::clamp<size_t>(choice.palette, 0, grp->size() - 1));
        const auto row_layout =
            internal::GetPaletteRowLayout(choice.group, active_pal.size());
        if (resolved->row_count > 1) {
          ImGui::Spacing();
          ImGui::TextDisabled("Subpalette / Row:");
          for (int r = 0; r < resolved->row_count; ++r) {
            gui::IdScope r_scope(r);
            const std::string row_name = HumanSubpaletteRowName(
                choice.group, choice.palette, r, resolved->row_count,
                choice.half_offset, row_layout.colors_per_row, sheet_id,
                catalog);
            if (ImGui::Selectable(row_name.c_str(), choice.row == r)) {
              choice.row = r;
              SetGraphicsPreviewPalette(*state_, sheet_id, choice)
                  .IgnoreError();
            }
          }
        }
        if (row_layout.colors_per_row >= 15) {
          ImGui::Spacing();
          ImGui::TextDisabled("3bpp CGRAM Half:");
          ImGui::SameLine();
          if (ImGui::RadioButton("Low (0–7)", choice.half_offset == 0)) {
            choice.half_offset = 0;
            SetGraphicsPreviewPalette(*state_, sheet_id, choice).IgnoreError();
          }
          ImGui::SameLine();
          if (ImGui::RadioButton("High (8–15)", choice.half_offset == 8)) {
            choice.half_offset = 8;
            SetGraphicsPreviewPalette(*state_, sheet_id, choice).IgnoreError();
          }
        }
      }
    }

    ImGui::Separator();
    if (ImGui::TreeNode("All Palette Groups")) {
      for (const char* grp_key : kAllPaletteGroupKeys) {
        const auto* grp = state_->game_data->palette_groups.get_group(grp_key);
        if (!grp || grp->empty()) {
          continue;
        }
        if (ImGui::Selectable(FriendlyPaletteGroupName(grp_key).c_str(),
                              active_group == grp_key)) {
          GraphicsPaletteSelection sel;
          sel.group = grp_key;
          SetGraphicsPreviewPalette(*state_, sheet_id, sel).IgnoreError();
        }
      }
      ImGui::TreePop();
    }
    ImGui::EndPopup();
  }
}

void PixelEditorPanel::DrawZoomCluster() {
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float btn_size = ImGui::GetFrameHeight();
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  const float fit_w = ImGui::CalcTextSize("Fit").x + pad_x;
  const float combo_w = ImGui::CalcTextSize("1600%").x + btn_size + 6.0f;
  const float cluster_w = btn_size * 2.0f + combo_w + fit_w + sp * 3.0f;
  if (ImGui::GetItemRectMax().x + sp + cluster_w <= row_right) {
    ImGui::SameLine();
  }

  if (gui::CenteredIconButton(ICON_MD_ZOOM_OUT "##CtxZoomOut", btn_size)) {
    StepZoom(-1);
  }
  gui::AutoRegisterLastItem("button", "Zoom out");
  HOVER_HINT("Zoom out (-)");

  ImGui::SameLine();
  const float zoom = ActiveZoom();
  const std::string zoom_text =
      absl::StrFormat("%d%%", static_cast<int>(std::lround(zoom * 100.0f)));
  {
    gui::ScopedTabularFont tabular_zoom;
    ImGui::SetNextItemWidth(combo_w);
    if (ImGui::BeginCombo("##CtxZoomCombo", zoom_text.c_str())) {
      for (int z : {1, 2, 3, 4, 6, 8, 12, 16}) {
        const std::string item = absl::StrFormat("%d%% (%dx)", z * 100, z);
        if (ImGui::Selectable(item.c_str(), std::abs(zoom - z) < 0.05f)) {
          fit_to_pane_ = false;
          fit_canvas_requested_ = false;
          if (last_canvas_geometry_valid_ && rendering_popout_key_.empty()) {
            const ImVec2 center(
                last_canvas_inner_min_.x + last_canvas_inner_size_.x * 0.5f,
                last_canvas_inner_min_.y + last_canvas_inner_size_.y * 0.5f);
            ApplyCenteredZoom(static_cast<float>(z), center, false);
          } else {
            SetActiveZoom(static_cast<float>(z));
          }
        }
      }
      ImGui::Separator();
      if (ImGui::MenuItem("Fit to Canvas", "0 / Cmd+0")) {
        RequestActiveFit();
      }
      if (ImGui::Checkbox(tr("Auto-fit on resize"), &fit_to_pane_)) {
        if (fit_to_pane_) {
          fit_canvas_requested_ = true;
        }
      }
      ImGui::EndCombo();
    }
  }
  if (ImGui::IsItemHovered()) {
    gui::ScopedTabularFont tabular_tip;
    ImGui::SetTooltip("Zoom %.1fx (%d%%) — Cmd/Ctrl/Alt+Wheel or +/-/0", zoom,
                      static_cast<int>(std::lround(zoom * 100.0f)));
  }

  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_ZOOM_IN "##CtxZoomIn", btn_size)) {
    StepZoom(+1);
  }
  gui::AutoRegisterLastItem("button", "Zoom in");
  HOVER_HINT("Zoom in (+)");

  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Fit"))) {
    RequestActiveFit();
  }
  gui::AutoRegisterLastItem("button", "Fit sheet");
  HOVER_HINT("Fit sheet cleanly into canvas and reset scroll (0)");
}

void PixelEditorPanel::DrawPrimaryToolStrip() {
  gui::StyleVarGuard spacing_guard(ImGuiStyleVar_ItemSpacing,
                                   ImVec2(4, ImGui::GetStyle().ItemSpacing.y));
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  auto place_inline = [&](float next_w) {
    if (ImGui::GetItemRectMax().x + sp + next_w <= row_right) {
      ImGui::SameLine();
    }
  };

  // Group 1: Essential Drawing Tools (labeled pills so left toolbox icons
  // remain unique per test invariant).
  struct StripToolDef {
    PixelTool tool;
    const char* visible;
    const char* id;
    const char* reg_label;
    const char* tip;
  };
  constexpr StripToolDef kEssentialTools[] = {
      {PixelTool::kPencil, "Pencil", "Pencil##StripPencil", "Strip Pencil",
       "Pencil (B) — Crisp pixel drawing"},
      {PixelTool::kEraser, "Eraser", "Eraser##StripEraser", "Strip Eraser",
       "Eraser (E) — Paint transparent index 0"},
      {PixelTool::kFill, "Fill", "Fill##StripFill", "Strip Fill",
       "Fill (G) — Flood-fill matching region"},
      {PixelTool::kEyedropper, "Pick", "Pick##StripEyedropper",
       "Strip Eyedropper", "Eyedropper (I) — Also Right-Click canvas"},
      {PixelTool::kSelect, "Select", "Select##StripSelect", "Strip Select",
       "Select / Marquee (M) — Select region for copy, swap, or transform"},
  };

  bool first_item = true;
  bool current_in_essential = false;
  for (const auto& t : kEssentialTools) {
    const float btn_w = ImGui::CalcTextSize(t.visible).x + pad_x;
    if (!first_item) {
      place_inline(btn_w);
    }
    first_item = false;
    const bool active = state_->current_tool == t.tool;
    current_in_essential |= active;
    std::optional<gui::StyleColorGuard> bg;
    std::optional<gui::StyleColorGuard> fg;
    if (active) {
      const ImVec4 primary = gui::GetPrimaryVec4();
      bg.emplace(ImGuiCol_Button, primary);
      fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
    }
    if (ImGui::SmallButton(t.id)) {
      state_->SetTool(t.tool);
    }
    gui::AutoRegisterLastItem("button", t.reg_label);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", t.tip);
    }
  }

  if (!current_in_essential) {
    const std::string mode_badge =
        absl::StrFormat("[%s]##StripActiveTool", state_->GetToolName());
    place_inline(ImGui::CalcTextSize(state_->GetToolName()).x + pad_x + 8.0f);
    const ImVec4 primary = gui::GetPrimaryVec4();
    gui::StyleColorGuard bg(ImGuiCol_Button, primary);
    gui::StyleColorGuard fg(ImGuiCol_Text, ContrastTextForFill(primary));
    ImGui::SmallButton(mode_badge.c_str());
    HOVER_HINT("Active tool from left toolbox");
  }

  if (state_->current_tool == PixelTool::kPencil ||
      state_->current_tool == PixelTool::kBrush ||
      state_->current_tool == PixelTool::kEraser) {
    const std::string sz_lbl =
        absl::StrFormat("%dpx##StripBrushSize", state_->brush_size);
    place_inline(ImGui::CalcTextSize("8px").x + pad_x);
    if (ImGui::SmallButton(sz_lbl.c_str())) {
      ImGui::OpenPopup("StripBrushSizePopup");
    }
    HOVER_HINT("Brush / Pencil / Eraser size ([ / ])");
    if (ImGui::BeginPopup("StripBrushSizePopup")) {
      int brush = state_->brush_size;
      ImGui::SetNextItemWidth(gui::ScaledPx(110.0f));
      if (ImGui::SliderInt("Size##StripBrushSlider", &brush, 1, 8, "%dpx")) {
        state_->brush_size = static_cast<uint8_t>(brush);
      }
      ImGui::EndPopup();
    }
  }

  // Group 2: Grid Toggle
  {
    const char* grid_vis = ICON_MD_GRID_ON " Grid";
    place_inline(ImGui::CalcTextSize(grid_vis).x + pad_x);
    std::optional<gui::StyleColorGuard> bg;
    std::optional<gui::StyleColorGuard> fg;
    if (state_->show_grid) {
      const ImVec4 primary = gui::GetPrimaryVec4();
      bg.emplace(ImGuiCol_Button, primary);
      fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
    }
    if (ImGui::SmallButton(ICON_MD_GRID_ON " Grid##StripGrid")) {
      state_->show_grid = !state_->show_grid;
    }
    gui::AutoRegisterLastItem("button", "Strip Grid");
    HOVER_HINT("Toggle 8x8 tile grid (see View options for 16x16 & 1px)");
  }

  // Group 3: Undo / Redo
  {
    const float undo_w = ImGui::CalcTextSize("Undo").x + pad_x;
    place_inline(undo_w);
    gui::DisabledScope undo_dis(HasActiveStroke() || !undo_manager_ ||
                                !undo_manager_->CanUndo());
    if (ImGui::SmallButton("Undo##StripUndo") && undo_manager_) {
      ExecuteHistoryStep(false);
    }
    gui::AutoRegisterLastItem("button", "Strip Undo");
    HOVER_HINT("Undo (Cmd/Ctrl+Z)");
  }
  {
    const float redo_w = ImGui::CalcTextSize("Redo").x + pad_x;
    place_inline(redo_w);
    gui::DisabledScope redo_dis(HasActiveStroke() || !undo_manager_ ||
                                !undo_manager_->CanRedo());
    if (ImGui::SmallButton("Redo##StripRedo") && undo_manager_) {
      ExecuteHistoryStep(true);
    }
    gui::AutoRegisterLastItem("button", "Strip Redo");
    HOVER_HINT("Redo (Cmd/Ctrl+Shift+Z)");
  }

  // Group 4: Save / Apply (or floating paste Commit/Discard when floating)
  const GraphicsScratchAsset* scratch = ActiveScratchAsset();
  const auto* binding = (scratch != nullptr && scratch_view_ != nullptr)
                            ? scratch_view_->BindingFor(scratch->id)
                            : nullptr;
  if (state_->selection.is_floating) {
    place_inline(ImGui::CalcTextSize(ICON_MD_CHECK " Apply Paste").x + pad_x);
    {
      const ImVec4 primary = gui::GetPrimaryVec4();
      gui::StyleColorGuard bg(ImGuiCol_Button, primary);
      gui::StyleColorGuard fg(ImGuiCol_Text, ContrastTextForFill(primary));
      if (ImGui::SmallButton(ICON_MD_CHECK " Apply Paste##StripCommitPaste")) {
        CommitFloatingPaste();
      }
    }
    HOVER_HINT("Write floating paste into sheet (Enter)");

    place_inline(ImGui::CalcTextSize(ICON_MD_CLOSE " Discard").x + pad_x);
    if (ImGui::SmallButton(ICON_MD_CLOSE " Discard##StripDiscardPaste")) {
      CancelFloatingPaste();
    }
    HOVER_HINT("Cancel floating paste (Esc)");

    place_inline(ImGui::GetFrameHeight() + ImGui::CalcTextSize("Skip 0").x +
                 ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::Checkbox("Skip 0##StripSkipZero", &paste_skip_color0_);
    HOVER_HINT("Leave pixels under color 0 unchanged when committing paste");
  } else if (binding != nullptr && scratch != nullptr) {
    const auto sync_snap = scratch_view_->GetSyncSnapshot();
    const bool dirty = scratch_view_->IsAssetDirty(scratch->id);
    place_inline(ImGui::CalcTextSize(ICON_MD_SYNC " Save & Sync").x + pad_x);
    {
      gui::DisabledScope dis(HasActiveStroke() || sync_snap.running);
      std::optional<gui::StyleColorGuard> bg;
      std::optional<gui::StyleColorGuard> fg;
      if (dirty) {
        const ImVec4 primary = gui::GetPrimaryVec4();
        bg.emplace(ImGuiCol_Button, primary);
        fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
      }
      if (ImGui::SmallButton(ICON_MD_SYNC " Save & Sync")) {
        const auto st = scratch_view_->SaveAndSyncAsset(scratch->id);
        scratch_action_status_ =
            st.ok() ? "Syncing to repo..." : std::string(st.message());
        scratch_action_is_error_ = !st.ok();
      }
      gui::AutoRegisterLastItem("button", "Save & Sync");
      HOVER_HINT(
          "Write this page to its .bin file and run the project's repository "
          "sync command");
    }
    if (sync_snap.running) {
      place_inline(ImGui::GetFrameHeight());
      if (gui::CenteredIconButton(ICON_MD_STOP "##CancelSync",
                                  ImGui::GetFrameHeight())) {
        scratch_view_->CancelSync();
      }
      HOVER_HINT("Cancel running sync");
    } else if (sync_snap.started && sync_snap.finished) {
      place_inline(ImGui::CalcTextSize(ICON_MD_CHECK_CIRCLE).x + 4.0f);
      if (sync_snap.status.ok() && sync_snap.exit_code == 0) {
        ImGui::TextColored(gui::GetSuccessColor(), ICON_MD_CHECK_CIRCLE);
        HOVER_HINT("Synced to repository");
      } else {
        ImGui::TextColored(gui::GetErrorColor(), ICON_MD_ERROR);
        if (ImGui::IsItemHovered() && !sync_snap.output.empty()) {
          ImGui::SetTooltip("Sync err %d: %s", sync_snap.exit_code,
                            sync_snap.output.c_str());
        }
      }
    }
  } else if (scratch != nullptr &&
             scratch_view_->IsProjectSourcePage(scratch->id)) {
    place_inline(ImGui::CalcTextSize(ICON_MD_SAVE " Save Source").x + pad_x);
    gui::DisabledScope disabled(HasActiveStroke());
    if (ImGui::SmallButton(ICON_MD_SAVE " Save Source")) {
      const auto st =
          scratch_view_->ExportAssetBin(scratch->id, scratch->source_path);
      scratch_action_status_ =
          st.ok() ? "Source saved" : std::string(st.message());
      scratch_action_is_error_ = !st.ok();
    }
    gui::AutoRegisterLastItem("button", "Save Source");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", scratch->source_path.c_str());
    }
  } else if (scratch != nullptr) {
    const bool can_apply_rom =
        !HasActiveStroke() &&
        std::all_of(scratch->pixels.begin(), scratch->pixels.end(),
                    [](uint8_t p) { return p <= 7; });
    place_inline(ImGui::CalcTextSize(ICON_MD_CHECK " Apply").x + pad_x);
    {
      gui::DisabledScope dis(!can_apply_rom);
      if (ImGui::SmallButton(ICON_MD_CHECK " Apply##StripApplyScratch")) {
        const auto st = scratch_view_->ApplyAssetToSheet(scratch->id);
        scratch_action_status_ =
            st.ok() ? absl::StrFormat("Applied to ROM sheet %02X",
                                      state_->current_sheet_id)
                    : std::string(st.message());
        scratch_action_is_error_ = !st.ok();
      }
      gui::AutoRegisterLastItem("button", "Apply to ROM");
    }
    gui::DisabledTooltip(
        can_apply_rom ? "Apply scratch pixels (0-7) to active ROM sheet"
                      : "Requires indices 0-7 to write to a 3bpp ROM sheet");
  } else {
    const bool has_dirty = state_->HasUnsavedChanges();
    const bool can_save =
        !HasActiveStroke() && static_cast<bool>(save_callback_);
    place_inline(ImGui::CalcTextSize(ICON_MD_SAVE " Save").x + pad_x);
    {
      gui::DisabledScope dis(!can_save);
      std::optional<gui::StyleColorGuard> bg;
      std::optional<gui::StyleColorGuard> fg;
      if (has_dirty && can_save) {
        const ImVec4 primary = gui::GetPrimaryVec4();
        bg.emplace(ImGuiCol_Button, primary);
        fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
      }
      if (ImGui::SmallButton(ICON_MD_SAVE " Save##StripSaveRom") &&
          save_callback_) {
        const absl::Status st = save_callback_();
        advanced_tools_status_ =
            st.ok() ? "Saved graphics changes" : std::string(st.message());
        advanced_tools_status_is_error_ = !st.ok();
      }
      gui::AutoRegisterLastItem("button", "Save graphics");
    }
    gui::DisabledTooltip(
        save_callback_ ? (has_dirty ? "Save graphics changes (Cmd/Ctrl+S)"
                                    : "Save graphics changes")
                       : "Save graphics changes via Editor Save (Cmd/Ctrl+S)");
  }

  // Group 5: Progressive Disclosure Triggers (Donor Drawer, Advanced Tools, + New)
  {
    const char* donor_vis = ICON_MD_COLLECTIONS " Donor";
    place_inline(ImGui::CalcTextSize(donor_vis).x + pad_x);
    std::optional<gui::StyleColorGuard> bg;
    std::optional<gui::StyleColorGuard> fg;
    if (donor_.open) {
      const ImVec4 primary = gui::GetPrimaryVec4();
      bg.emplace(ImGuiCol_Button, primary);
      fg.emplace(ImGuiCol_Text, ContrastTextForFill(primary));
    }
    if (ImGui::SmallButton(ICON_MD_COLLECTIONS " Donor##StripDonor")) {
      donor_.open = !donor_.open;
      if (donor_.open && donor_.sheet < 0 && !donor_.scratch &&
          !donor_.use_image) {
        donor_.sheet = state_->current_sheet_id;
        donor_.scratch = state_->active_scratch_asset_id;
      }
      if (!donor_.open && state_->current_tool == PixelTool::kStamp) {
        state_->SetTool(PixelTool::kPencil);
      }
    }
    gui::AutoRegisterLastItem("button", "Stamp from sheet");
    HOVER_HINT("Toggle Donor Transfer & Slicer drawer");
  }

  {
    const char* tools_vis = ICON_MD_BUILD " Tools";
    place_inline(ImGui::CalcTextSize(tools_vis).x + pad_x);
    if (ImGui::SmallButton(ICON_MD_BUILD " Tools##StripAdvancedTools")) {
      ImGui::OpenPopup("PixelAdvancedTools");
    }
    gui::AutoRegisterLastItem("button", "Advanced tools");
    HOVER_HINT(
        "Color-ID swap/reorder, PNG/BIN import-export, pixel diagnostics, "
        "annotations, and polyhedral panels");
    DrawAdvancedToolsPopup();
  }

  {
    const float new_w = ImGui::CalcTextSize(ICON_MD_ADD " New").x + pad_x;
    place_inline(new_w);
    const ImVec4 primary = gui::GetPrimaryVec4();
    gui::StyleColorGuard new_col(ImGuiCol_Button, primary);
    gui::StyleColorGuard new_fg(ImGuiCol_Text, ContrastTextForFill(primary));
    if (ImGui::SmallButton(ICON_MD_ADD " New##NewGraphicBtn")) {
      open_new_graphic_modal_ = true;
    }
    gui::AutoRegisterLastItem("button", "New Graphic");
    HOVER_HINT("Create a new 2/3/4bpp graphic or import PNG/BIN");
  }

  if (scratch_action_is_error_ && !scratch_action_status_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s",
                       scratch_action_status_.c_str());
  }
}

void PixelEditorPanel::DrawPngBinTransferSection() {
  const GraphicsScratchAsset* scratch = ActiveScratchAsset();
  const auto* binding = (scratch != nullptr && scratch_view_ != nullptr)
                            ? scratch_view_->BindingFor(scratch->id)
                            : nullptr;
  if (scratch != nullptr && scratch_view_ != nullptr) {
    if (binding != nullptr) {
      gui::DisabledScope dis(HasActiveStroke());
      DrawReplacePageButton(scratch->id);
      ImGui::SameLine();
    }
    {
      gui::DisabledScope dis(HasActiveStroke());
      if (ImGui::SmallButton(ICON_MD_FILE_DOWNLOAD " Export 64-Tile BIN")) {
        const auto path =
            util::FileDialogWrapper::ShowSaveFileDialog(scratch->name, "bin");
        if (!path.empty()) {
          const auto st = scratch_view_->ExportAssetBin(scratch->id, path);
          advanced_tools_status_ =
              st.ok() ? ("Exported " + path) : std::string(st.message());
          advanced_tools_status_is_error_ = !st.ok();
        }
      }
      HOVER_HINT("Export this 64-tile asset to a planar SNES .bin file");
    }
  } else {
    const auto* store = ActiveSheetStore(*state_);
    const uint16_t sheet_id = state_->current_sheet_id;
    const bool has_sheet = store != nullptr && store->HasSheet(sheet_id);
    auto current_sheet_palette = [&]() -> zelda3::SheetPalette {
      const auto pal = DisplayPalette();
      if (pal.size() < 8) {
        return zelda3::GrayscaleSheetPalette();
      }
      zelda3::SheetPalette out{};
      for (int i = 0; i < 8; ++i) {
        const ImVec4 rgb = pal[i].rgb();
        out[i] = {static_cast<uint8_t>(rgb.x), static_cast<uint8_t>(rgb.y),
                  static_cast<uint8_t>(rgb.z)};
      }
      return out;
    };
    {
      gui::DisabledScope dis(!has_sheet || HasActiveStroke());
      if (ImGui::SmallButton(ICON_MD_FILE_DOWNLOAD " Export PNG...")) {
        const auto span = store->Sheet(sheet_id);
        std::vector<uint8_t> pixels(span.begin(), span.end());
        auto png_or =
            ExportSheetPixelsPng(sheet_id, pixels, current_sheet_palette());
        if (!png_or.ok()) {
          advanced_tools_status_ = std::string(png_or.status().message());
          advanced_tools_status_is_error_ = true;
        } else {
          const auto path = util::FileDialogWrapper::ShowSaveFileDialog(
              absl::StrFormat("sheet_%02X", sheet_id), "png");
          if (!path.empty()) {
            const auto wst = WriteBinaryBytes(path, *png_or);
            advanced_tools_status_ =
                wst.ok() ? ("Exported " + path) : std::string(wst.message());
            advanced_tools_status_is_error_ = !wst.ok();
          }
        }
      }
      HOVER_HINT("Export active 3bpp ROM sheet as an indexed PNG");
    }
    ImGui::SameLine();
    {
      gui::DisabledScope dis(!has_sheet || HasActiveStroke());
      if (ImGui::SmallButton(ICON_MD_FILE_UPLOAD " Import PNG...")) {
        util::FileDialogOptions opts;
        opts.filters.push_back({"PNG image", "png"});
        const auto path = util::FileDialogWrapper::ShowOpenFileDialog(opts);
        if (!path.empty()) {
          auto bytes_or = ReadBinaryBytes(path);
          if (!bytes_or.ok()) {
            advanced_tools_status_ = std::string(bytes_or.status().message());
            advanced_tools_status_is_error_ = true;
          } else {
            const auto span = store->Sheet(sheet_id);
            std::vector<uint8_t> pixels(span.begin(), span.end());
            auto prev_or = PreviewSheetPngImport(sheet_id, pixels, *bytes_or,
                                                 current_sheet_palette(), 0);
            if (!prev_or.ok()) {
              advanced_tools_status_ = std::string(prev_or.status().message());
              advanced_tools_status_is_error_ = true;
            } else {
              const auto apply_st =
                  ApplySheetPngImport(*prev_or, *state_, undo_manager_);
              advanced_tools_status_ = apply_st.ok()
                                           ? DescribeSheetPngImport(*prev_or)
                                           : std::string(apply_st.message());
              advanced_tools_status_is_error_ = !apply_st.ok();
            }
          }
        }
      }
      HOVER_HINT("Import an indexed/palette-matched PNG into active sheet");
    }
  }

  ImGui::Separator();
  ImGui::TextDisabled("System Clipboard & Image Importer:");
  DrawClipboardControls();
  if (toggle_panel_) {
    if (ImGui::SmallButton(ICON_MD_IMAGE " Open Image Importer Panel")) {
      if (!panel_visible_ || !panel_visible_("graphics.image_import")) {
        toggle_panel_("graphics.image_import");
      }
    }
  }
}

void PixelEditorPanel::DrawPixelDiagnosticsSection() {
  const GraphicsScratchAsset* scratch = ActiveScratchAsset();
  const int w = ActiveCanvasWidth();
  const int h = ActiveCanvasHeight();
  const int max_colors = ActiveMaxColors();
  const auto* binding = (scratch != nullptr && scratch_view_ != nullptr)
                            ? scratch_view_->BindingFor(scratch->id)
                            : nullptr;
  const std::optional<zelda3::GfxSheetInventory> empty_inv;
  const auto& inventory = inventory_getter_ ? inventory_getter_() : empty_inv;
  const SheetRoleInfo role_info = ResolveActiveSheetRole(
      *state_, scratch_view_, scratch, inventory, ResolveSheetAssociations());

  if (scratch != nullptr) {
    ImGui::TextColored(gui::GetPrimaryVec4(), "%s (%dbpp · %dx%d)",
                       scratch->name.c_str(), scratch->bpp, w, h);
    if (binding != nullptr) {
      ImGui::TextDisabled("Asset ID: %s · Page %zu/%zu",
                          binding->asset_id.c_str(), binding->page_index + 1,
                          binding->page_count);
    }
  } else {
    const uint16_t sheet_id = state_->current_sheet_id;
    const auto cls =
        ClassifyGraphicsSheet(sheet_id, state_->game_data, std::nullopt);
    ImGui::Text("Sheet $%02X · Role: %s (%dx%d)", sheet_id, role_info.full_name,
                w, h);
    ImGui::TextDisabled("Provenance: %s", cls.provenance.c_str());
    if (CanEditOosgWorldSheet(*state_, sheet_id)) {
      ImGui::TextColored(gui::GetPrimaryVec4(), "OOSG World Plane: %s",
                         OosgWorldDisplayName(state_->oosg_edit_world));
    } else if (sheet_id < 0xDF) {
      ImGui::TextDisabled("Scope: Shared Global ($00–$DE)");
    }
    if (inventory.has_value() && sheet_id < inventory->sheets.size()) {
      const auto& entry = inventory->sheets[sheet_id];
      ImGui::TextDisabled("ROM PC: 0x%06X · Free 16x16: %zu/16", entry.pc,
                          entry.FreeBlocks().size());
    }
  }

  // Pixel histogram & empty-tile metrics
  std::array<int, 16> counts{};
  int out_of_depth = 0;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const uint8_t px = ReadActivePixel(x, y);
      if (px < 16) {
        ++counts[px];
      }
      if (px >= max_colors) {
        ++out_of_depth;
      }
    }
  }
  int empty_tiles = 0;
  const int tiles_x = w / 8;
  const int tiles_y = h / 8;
  for (int ty = 0; ty < tiles_y; ++ty) {
    for (int tx = 0; tx < tiles_x; ++tx) {
      bool any_nz = false;
      for (int py = 0; py < 8 && !any_nz; ++py) {
        for (int px = 0; px < 8; ++px) {
          if (ReadActivePixel(tx * 8 + px, ty * 8 + py) != 0) {
            any_nz = true;
            break;
          }
        }
      }
      if (!any_nz) {
        ++empty_tiles;
      }
    }
  }
  const int total_px = std::max(1, w * h);
  ImGui::Text("Transparent: %d (%.0f%%) · Empty 8x8 tiles: %d/%d", counts[0],
              counts[0] * 100.0f / total_px, empty_tiles, tiles_x * tiles_y);
  if (out_of_depth > 0) {
    ImGui::TextColored(gui::GetWarningColor(),
                       "Warning: %d pixel(s) exceed %dbpp max index (%d)",
                       out_of_depth, max_colors <= 4 ? 2 : 3, max_colors - 1);
  }
  std::string used_indices;
  for (int i = 0; i < 16; ++i) {
    if (counts[i] > 0) {
      absl::StrAppendFormat(&used_indices, "%X:%d ", i, counts[i]);
    }
  }
  if (!used_indices.empty()) {
    ImGui::TextWrapped("Index usage: %s", used_indices.c_str());
  }

  ImGui::Separator();
  bool details_on =
      show_pixel_tooltip_ && (!state_ || state_->show_pixel_info_tooltip);
  if (ImGui::Checkbox(tr("Hover Details (coordinate & swatch tooltip)"),
                      &details_on)) {
    show_pixel_tooltip_ = details_on;
    if (state_) {
      state_->show_pixel_info_tooltip = details_on;
    }
  }
  gui::AutoRegisterLastItem("button", "Hover Details");
  ImGui::Checkbox(tr("Auto-remap out-of-depth colors"),
                  &auto_remap_out_of_depth_);
  if (ImGui::TreeNode(tr("Sheet overview minimap"))) {
    DrawMiniMap();
    ImGui::TreePop();
  }
}

void PixelEditorPanel::DrawAdvancedToolsPopup() {
  ImGui::SetNextWindowSizeConstraints(
      ImVec2(gui::ScaledPx(320.0f), 0.0f),
      ImVec2(gui::ScaledPx(440.0f), ImGui::GetIO().DisplaySize.y * 0.80f));
  if (!ImGui::BeginPopup("PixelAdvancedTools")) {
    return;
  }
  ImGui::TextColored(gui::GetPrimaryVec4(),
                     ICON_MD_BUILD " Secondary & Advanced Tools");
  if (!advanced_tools_status_.empty()) {
    ImGui::TextColored(advanced_tools_status_is_error_ ? gui::GetErrorColor()
                                                       : gui::GetSuccessColor(),
                       "%s", advanced_tools_status_.c_str());
  }
  ImGui::Separator();

  if (ImGui::CollapsingHeader(tr("Color-ID Permutation & Swap"))) {
    DrawIndexSwapBody();
    if (state_->SourceTarget()) {
      ImGui::Separator();
      ImGui::TextDisabled(
          "Source palette reorder is also available beside the palette "
          "swatches "
          "below.");
    }
  }

  if (ImGui::CollapsingHeader(tr("PNG & BIN Import / Export"))) {
    DrawPngBinTransferSection();
  }

  if (ImGui::CollapsingHeader(tr("Annotations & Panels"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    if (!IsEditingScratch()) {
      SyncAnnotationTarget();
      const bool was_active = annotation_tool_.active();
      annotation_tool_.DrawControls(/*interactive=*/!HasActiveStroke(),
                                    /*include_toggles=*/true);
      if (!was_active && annotation_tool_.active()) {
        FinishGesture();
      }
      ImGui::Separator();
    }
    if (panel_visible_ && toggle_panel_) {
      ImGui::TextDisabled("%s", tr("Workbench Panels"));
      struct PanelEntry {
        const char* id;
        const char* label;
      };
      const PanelEntry panels[] = {
          {"graphics.sheet_browser_v2", "Sheet Browser"},
          {"graphics.project_assets", "Project Graphics Assets"},
          {"graphics.palette_controls", "Palette Controls"},
          {"graphics.paletteset_editor", "Palettesets (Dungeon & OW)"},
          {"graphics.gfx_group_editor", "Graphics Groups"},
          {"graphics.usage_preview", "Usage Preview"},
          {"graphics.scratch", "Scratch Library"},
          {"graphics.image_import", "Image Import"},
          {"graphics.link_sprite_editor", "Link & Mask Sprites"},
          {"graphics.trade_chains", "Trade Chains"},
          {"graphics.polyhedral", "Polyhedral 3D Editor"},
      };
      for (const auto& entry : panels) {
        bool open = panel_visible_(entry.id);
        if (ImGui::Checkbox(entry.label, &open)) {
          toggle_panel_(entry.id);
        }
      }
    }
  }
  ImGui::EndPopup();
}

void PixelEditorPanel::DrawInspectorPopupContent() {
  if (const auto* scratch = ActiveScratchAsset();
      scratch != nullptr && scratch_view_ != nullptr) {
    ImGui::TextColored(gui::GetPrimaryVec4(), "%s (%dbpp)",
                       scratch->name.c_str(), scratch->bpp);
    if (const auto* binding = scratch_view_->BindingFor(scratch->id)) {
      ImGui::TextDisabled("Asset ID: %s", binding->asset_id.c_str());
      if (!binding->page_label.empty()) {
        ImGui::TextDisabled("Page: %s (%zu/%zu)", binding->page_label.c_str(),
                            binding->page_index + 1, binding->page_count);
      }
    }
    {
      const bool can_apply_rom =
          !HasActiveStroke() &&
          std::all_of(scratch->pixels.begin(), scratch->pixels.end(),
                      [](uint8_t p) { return p <= 7; });
      gui::DisabledScope disabled_apply(!can_apply_rom);
      if (ImGui::Button(ICON_MD_CHECK " Apply to ROM")) {
        const auto st = scratch_view_->ApplyAssetToSheet(scratch->id);
        scratch_action_status_ =
            st.ok() ? absl::StrFormat("Applied to ROM sheet %02X",
                                      state_->current_sheet_id)
                    : std::string(st.message());
        scratch_action_is_error_ = !st.ok();
      }
      HOVER_HINT(can_apply_rom
                     ? "Apply pixels (indices 0-7) to the active ROM sheet"
                     : "Requires indices 0-7 to write to a 3bpp ROM sheet");
    }
    ImGui::SameLine();
    {
      gui::DisabledScope disabled_export(HasActiveStroke());
      if (ImGui::Button(ICON_MD_FILE_DOWNLOAD " Export BIN")) {
        const auto path =
            util::FileDialogWrapper::ShowSaveFileDialog(scratch->name, "bin");
        if (!path.empty()) {
          const auto st = scratch_view_->ExportAssetBin(scratch->id, path);
          scratch_action_status_ =
              st.ok() ? ("Exported " + path) : std::string(st.message());
          scratch_action_is_error_ = !st.ok();
        }
      }
      HOVER_HINT("Export this 64-tile asset to a planar SNES .bin file");
    }
    if (!scratch_action_status_.empty()) {
      ImGui::TextColored(scratch_action_is_error_ ? gui::GetErrorColor()
                                                  : gui::GetSuccessColor(),
                         "%s", scratch_action_status_.c_str());
    }
    ImGui::Separator();
  } else {
    ImGui::Text("ROM Sheet $%02X (3bpp)", state_->current_sheet_id);
    if (state_->modified_sheets.contains(state_->current_sheet_id)) {
      ImGui::SameLine();
      ImGui::TextColored(gui::GetWarningColor(), "(Modified)");
    }
    ImGui::Separator();
  }

  if (ImGui::CollapsingHeader(tr("Pixel Diagnostics"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    DrawPixelDiagnosticsSection();
  }
  ImGui::Separator();
  ImGui::TextDisabled(
      "%s", tr("Use Tools (top bar) for Color-ID swap, PNG/BIN, and panels."));
}

void PixelEditorPanel::DrawSwapColorsPopup() {
  if (ImGui::BeginPopup("Swap color IDs")) {
    DrawIndexSwapBody();
    ImGui::EndPopup();
  }
}

void PixelEditorPanel::DrawSymmetryPopup() {
  if (ImGui::BeginPopup("Symmetry options")) {
    ImGui::TextUnformatted(tr("Mirror mode"));
    int mode = static_cast<int>(state_->symmetry_mode);
    if (ImGui::RadioButton(tr("Off"), &mode, 0) ||
        ImGui::RadioButton(tr("Mirror X (Horizontal)"), &mode, 1) ||
        ImGui::RadioButton(tr("Mirror Y (Vertical)"), &mode, 2) ||
        ImGui::RadioButton(tr("4-Way (X + Y)"), &mode, 3)) {
      state_->symmetry_mode = static_cast<PixelSymmetryMode>(mode);
    }
    ImGui::Separator();
    ImGui::TextUnformatted(tr("Axis bounds"));
    int scope = static_cast<int>(state_->symmetry_scope);
    if (ImGui::RadioButton(tr("8x8 Tile"), &scope, 0) ||
        ImGui::RadioButton(tr("16x16 Block"), &scope, 1) ||
        ImGui::RadioButton(tr("Active Selection"), &scope, 2)) {
      state_->symmetry_scope = static_cast<PixelSymmetryScope>(scope);
    }
    ImGui::Separator();
    ImGui::Checkbox(tr("Filled Rectangle (or hold Shift)"),
                    &state_->rect_filled);
    ImGui::EndPopup();
  }
}

void PixelEditorPanel::DrawTransformPopup() {
  if (ImGui::BeginPopup("Transform pixels")) {
    ImGui::TextDisabled(state_->selection.is_floating
                            ? "Target: floating paste"
                            : (state_->selection.is_active
                                   ? "Target: selection"
                                   : "Target: active 8x8 tile"));
    if (ImGui::Button(ICON_MD_FLIP " Flip H (Shift+H)")) {
      TransformFlipHorizontal();
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_FLIP " Flip V (Shift+V)")) {
      TransformFlipVertical();
    }
    if (ImGui::Button(ICON_MD_ROTATE_RIGHT " Rotate 90° CW (Shift+R)")) {
      TransformRotate90CW();
    }
    ImGui::Separator();
    ImGui::TextUnformatted(tr("Nudge 1px (wrap)"));
    const float nudge_size = ImGui::GetFrameHeight();
    if (gui::CenteredIconButton(ICON_MD_ARROW_BACK "##NudgeL", nudge_size))
      TransformNudge(-1, 0);
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_ARROW_UPWARD "##NudgeU", nudge_size))
      TransformNudge(0, -1);
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_ARROW_DOWNWARD "##NudgeD", nudge_size))
      TransformNudge(0, 1);
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_ARROW_FORWARD "##NudgeR", nudge_size))
      TransformNudge(1, 0);
    ImGui::EndPopup();
  }
}

void PixelEditorPanel::DrawLeftToolbox() {
  const float btn_size = ImGui::GetFrameHeight();
  struct ToolDef {
    PixelTool tool;
    const char* icon;
    const char* label;
    const char* tip;
  };
  const ToolDef tools[] = {
      {PixelTool::kSelect, ICON_MD_SELECT_ALL, "Select (M)",
       "Select (M) — Marquee region for copy, swap, or transform"},
      {PixelTool::kHand, ICON_MD_PAN_TOOL, "Hand (H)",
       "Hand (H) — Pan canvas or Alt/wheel to zoom"},
      {PixelTool::kPencil, ICON_MD_DRAW, "Pencil (B)",
       "Pencil (B) — Crisp pixel-accurate drawing"},
      {PixelTool::kBrush, ICON_MD_BRUSH, "Brush (P)",
       "Brush (P) — Variable-width pixel brush"},
      {PixelTool::kEraser, ICON_MD_AUTO_FIX_HIGH, "Eraser (E)",
       "Eraser (E) — Paint transparent color 0"},
      {PixelTool::kFill, ICON_MD_FORMAT_COLOR_FILL, "Fill (G)",
       "Fill (G) — Flood-fill contiguous matching pixels"},
      {PixelTool::kLine, ICON_MD_HORIZONTAL_RULE, "Line (L)",
       "Line (L) — Straight pixel line"},
      {PixelTool::kRectangle, ICON_MD_CROP_SQUARE, "Rectangle (R)",
       "Rectangle (R) — Outline or Shift for filled box"},
      {PixelTool::kEyedropper, ICON_MD_COLORIZE, "Eyedropper (I)",
       "Eyedropper (I) — Sample pixel color (also Right-Click)"},
  };

  for (size_t i = 0; i < std::size(tools); ++i) {
    if (i % 2 == 1) {
      ImGui::SameLine();
    }
    const auto& t = tools[i];
    std::optional<gui::StyleColorGuard> selected;
    if (state_->current_tool == t.tool) {
      selected.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (gui::CenteredIconButton(t.icon, btn_size)) {
      state_->SetTool(t.tool);
    }
    gui::AutoRegisterLastItem("button", t.label);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", t.tip);
    }
  }
  // Pair slot beside Eyedropper: Brush size button ([1px..8px]).
  ImGui::SameLine();
  {
    const std::string bsz_label =
        absl::StrFormat("%d##ToolboxBrushBtn", state_->brush_size);
    if (ImGui::Button(bsz_label.c_str(), ImVec2(btn_size, btn_size))) {
      ImGui::OpenPopup("BrushSizePopup");
    }
    gui::AutoRegisterLastItem("button", "Brush size");
    HOVER_HINT("Brush / Pencil / Eraser size (1..8px, [ / ])");
    if (ImGui::BeginPopup("BrushSizePopup")) {
      int brush = state_->brush_size;
      ImGui::SetNextItemWidth(gui::ScaledPx(100.0f));
      if (ImGui::SliderInt("Size##ToolboxBrushSlider", &brush, 1, 8, "%dpx")) {
        state_->brush_size = static_cast<uint8_t>(brush);
      }
      ImGui::EndPopup();
    }
  }

  ImGui::Separator();
  {
    gui::DisabledScope undo_disabled(HasActiveStroke() || !undo_manager_ ||
                                     !undo_manager_->CanUndo());
    if (gui::CenteredIconButton(ICON_MD_UNDO "##ToolboxUndo", btn_size) &&
        undo_manager_) {
      ExecuteHistoryStep(false);
    }
    gui::AutoRegisterLastItem("button", "Undo pixels");
    HOVER_HINT("Undo (Cmd/Ctrl+Z)");
  }
  ImGui::SameLine();
  {
    gui::DisabledScope redo_disabled(HasActiveStroke() || !undo_manager_ ||
                                     !undo_manager_->CanRedo());
    if (gui::CenteredIconButton(ICON_MD_REDO "##ToolboxRedo", btn_size) &&
        undo_manager_) {
      ExecuteHistoryStep(true);
    }
    gui::AutoRegisterLastItem("button", "Redo pixels");
    HOVER_HINT("Redo (Cmd/Ctrl+Shift+Z)");
  }

  if (gui::CenteredIconButton(ICON_MD_MORE_HORIZ "##PixelEditOptions",
                              btn_size)) {
    ImGui::OpenPopup("Edit options");
  }
  gui::AutoRegisterLastItem("button", "Edit options");
  HOVER_HINT("Clipboard PNG copy/cut/paste and transform options");
  if (ImGui::BeginPopup("Edit options")) {
    DrawClipboardControls();
    ImGui::EndPopup();
  }
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_SWAP_HORIZ "##ToolboxSwapColors",
                              btn_size)) {
    ImGui::OpenPopup("Swap color IDs");
  }
  gui::AutoRegisterLastItem("button", "Swap colors");
  HOVER_HINT("Swap color IDs across selection");
  DrawSwapColorsPopup();

  ImGui::Separator();
  if (gui::CenteredIconButton(ICON_MD_FLIP "##ToolboxFlipH", btn_size)) {
    TransformFlipHorizontal();
  }
  gui::AutoRegisterLastItem("button", "Flip H");
  HOVER_HINT("Flip horizontal (Shift+H)");
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_ROTATE_90_DEGREES_CCW "##ToolboxFlipV",
                              btn_size)) {
    TransformFlipVertical();
  }
  gui::AutoRegisterLastItem("button", "Flip V");
  HOVER_HINT("Flip vertical (Shift+V)");

  if (gui::CenteredIconButton(ICON_MD_ROTATE_RIGHT "##ToolboxRotate90",
                              btn_size)) {
    TransformRotate90CW();
  }
  gui::AutoRegisterLastItem("button", "Rotate 90");
  HOVER_HINT("Rotate 90° clockwise (Shift+R)");
  ImGui::SameLine();
  {
    const bool sym_active = state_->symmetry_mode != PixelSymmetryMode::kNone;
    std::optional<gui::StyleColorGuard> sym_sel;
    if (sym_active) {
      sym_sel.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (gui::CenteredIconButton(ICON_MD_COMPARE "##SymmetryPopupBtn",
                                btn_size)) {
      ImGui::OpenPopup("Symmetry options");
    }
    gui::AutoRegisterLastItem("button", "Symmetry options");
    HOVER_HINT("Mirror X / Y / 4-Way symmetry & bounds");
    DrawSymmetryPopup();
  }

  if (gui::CenteredIconButton(ICON_MD_TRANSFORM "##TransformPopupBtn",
                              btn_size)) {
    ImGui::OpenPopup("Transform pixels");
  }
  gui::AutoRegisterLastItem("button", "Transform pixels");
  HOVER_HINT("All transforms and 1px wrap nudge");
  DrawTransformPopup();
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_TUNE "##ViewOptions", btn_size)) {
    ImGui::OpenPopup("View options");
  }
  gui::AutoRegisterLastItem("button", "View options");
  HOVER_HINT("Pixel/tile/block grids, crosshair, brush preview, transparency");
  if (ImGui::BeginPopup("View options")) {
    DrawViewControls();
    ImGui::EndPopup();
  }

  ImGui::Separator();
  {
    const bool tooltip_active =
        show_pixel_tooltip_ && state_->show_pixel_info_tooltip;
    std::optional<gui::StyleColorGuard> tip_sel;
    if (tooltip_active) {
      tip_sel.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    if (gui::CenteredIconButton(ICON_MD_INFO_OUTLINE "##PixelTooltipToggle",
                                btn_size)) {
      const bool next = !tooltip_active;
      show_pixel_tooltip_ = next;
      state_->show_pixel_info_tooltip = next;
    }
    gui::AutoRegisterLastItem("button", "Pixel info tooltip");
    HOVER_HINT("Toggle pixel coordinate & color hover tooltip");
  }
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_CENTER_FOCUS_STRONG "##ToolboxFit",
                              btn_size)) {
    fit_canvas_requested_ = true;
    fit_to_pane_ = false;
  }
  gui::AutoRegisterLastItem("button", "Toolbox fit sheet");
  HOVER_HINT("Fit sheet cleanly into canvas");
}

float PixelEditorPanel::ActiveZoom() const {
  if (!rendering_popout_key_.empty()) {
    if (auto it = popout_view_states_.find(rendering_popout_key_);
        it != popout_view_states_.end()) {
      return it->second.zoom;
    }
  }
  return state_->zoom_level;
}

void PixelEditorPanel::SetActiveZoom(float zoom) {
  const float clamped = std::clamp(zoom, 1.0f, 16.0f);
  if (!rendering_popout_key_.empty()) {
    popout_view_states_[rendering_popout_key_].zoom = clamped;
  } else {
    state_->SetZoom(clamped);
  }
}

void PixelEditorPanel::RequestActiveFit() {
  if (!rendering_popout_key_.empty()) {
    popout_view_states_[rendering_popout_key_].fit_requested = true;
  } else {
    fit_canvas_requested_ = true;
    fit_to_pane_ = false;
  }
}

bool PixelEditorPanel::IsAtFitZoom() const {
  const float current = ActiveZoom();
  if (!last_canvas_geometry_valid_ || last_canvas_inner_size_.x <= 1.0f ||
      last_canvas_inner_size_.y <= 1.0f) {
    return std::fabs(current - 4.0f) <= 1e-3f;
  }
  const float w = static_cast<float>(std::max(1, ActiveCanvasWidth()));
  const float h = static_cast<float>(std::max(1, ActiveCanvasHeight()));
  const float fit_zoom =
      std::clamp(std::floor(std::min(last_canvas_inner_size_.x / w,
                                     last_canvas_inner_size_.y / h)),
                 1.0f, 16.0f);
  return std::fabs(current - fit_zoom) <= 1e-3f;
}

void PixelEditorPanel::DrawPoppedOutCanvases() {
  if (state_->requested_popout_sheet.has_value()) {
    const uint16_t req_sheet = *state_->requested_popout_sheet;
    state_->requested_popout_sheet.reset();
    if (std::find(popped_out_sheets_.begin(), popped_out_sheets_.end(),
                  req_sheet) == popped_out_sheets_.end()) {
      popped_out_sheets_.push_back(req_sheet);
    }
    focus_popout_key_ = absl::StrFormat("sheet_%02X", req_sheet);
  }
  const uint16_t saved_sheet = state_->current_sheet_id;
  const std::optional<uint64_t> saved_scratch = state_->active_scratch_asset_id;
  const bool saved_cursor_in = cursor_in_canvas_;
  const int saved_cursor_x = cursor_x_;
  const int saved_cursor_y = cursor_y_;

  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImVec2 work_pos = vp ? vp->WorkPos : ImVec2(0.0f, 0.0f);
  int popout_window_index = 0;

  auto draw_popout_canvas_child = [&](const std::string& key,
                                      const PopoutViewState& pview,
                                      const std::string& missing_msg) {
    if (pview.fit_requested) {
      ImGui::SetNextWindowScroll(ImVec2(0, 0));
    }
    const std::string child_id = absl::StrCat("##PopoutCanvasArea_", key);
    if (ImGui::BeginChild(child_id.c_str(), ImVec2(0, 0), ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      auto& c_ptr = popout_canvases_[key];
      if (!c_ptr) {
        c_ptr = std::make_unique<gui::Canvas>(
            absl::StrCat("PopoutCanvas_", key), ImVec2(128.0f, 32.0f),
            gui::CanvasGridSize::k8x8);
        c_ptr->SetWheelZoomEnabled(false);
      }
      active_canvas_ = c_ptr.get();
      rendering_popout_key_ = key;
      auto& sheet = DisplaySheet();
      if (sheet.is_active()) {
        DrawActiveCanvasSurface(sheet);
        // If the cursor is in the child padding outside the scaled sheet rect,
        // still allow dropping a subset onto this popped-out sheet window.
        if (!ImGui::IsItemHovered(
                ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
          ImGuiWindow* child_win = ImGui::GetCurrentWindow();
          if (child_win != nullptr &&
              ImGui::BeginDragDropTargetCustom(
                  child_win->InnerRect,
                  child_win->GetID("##PopoutChildDrop"))) {
            AcceptExternalDropPayloads();
            ImGui::EndDragDropTarget();
          }
        }
      } else if (!missing_msg.empty()) {
        ImGui::TextDisabled("%s", missing_msg.c_str());
      }
      rendering_popout_key_.clear();
      active_canvas_ = &canvas_;
    }
    ImGui::EndChild();
  };

  auto place_popout_inline = [](float next_w) {
    const float row_right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const float sp = ImGui::GetStyle().ItemSpacing.x;
    if (ImGui::GetItemRectMax().x + sp + next_w <= row_right) {
      ImGui::SameLine();
    }
  };

  // Render popped-out ROM sheet canvas windows (clean canvas + minimal zoom/palette).
  std::vector<uint16_t> close_sheets;
  for (uint16_t sheet_id : popped_out_sheets_) {
    bool open = true;
    const std::string key = absl::StrFormat("sheet_%02X", sheet_id);
    const std::string title =
        absl::StrFormat("Canvas: Sheet $%02X###Popout_%s", sheet_id, key);
    if (focus_popout_key_ == key) {
      ImGui::SetNextWindowFocus();
      focus_popout_key_.clear();
    }
    const ImVec2 default_pos(
        work_pos.x + 32.0f +
            static_cast<float>(popout_window_index % 2) * 536.0f,
        work_pos.y + 48.0f +
            static_cast<float>(popout_window_index / 2) * 336.0f);
    ImGui::SetNextWindowPos(default_pos, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(520, 320), ImGuiCond_FirstUseEver);
    ++popout_window_index;
    if (ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoCollapse)) {
      gui::IdScope popout_scope(key.c_str());
      state_->active_scratch_asset_id.reset();
      state_->current_sheet_id = sheet_id;
      auto& pview =
          popout_view_states_
              .try_emplace(key, PopoutViewState{state_->zoom_level, false})
              .first->second;

      const float btn_sz = ImGui::GetFrameHeight();
      ImGui::TextColored(gui::GetInfoColor(), "$%02X", sheet_id);
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_ZOOM_OUT "##PopZoomOut", btn_sz)) {
        pview.zoom = std::clamp(pview.zoom - 1.0f, 1.0f, 16.0f);
      }
      ImGui::SameLine();
      ImGui::TextDisabled("%.0fx", pview.zoom);
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_ZOOM_IN "##PopZoomIn", btn_sz)) {
        pview.zoom = std::clamp(pview.zoom + 1.0f, 1.0f, 16.0f);
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("Fit##PopFit")) {
        pview.fit_requested = true;
      }
      const auto& pal = DisplayPalette();
      constexpr auto kSwatchFlags =
          ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder;
      const int max_colors =
          std::min(static_cast<int>(pal.size()), ActiveMaxColors());
      for (int i = 0; i < max_colors; ++i) {
        ImGui::SameLine(0.0f, 2.0f);
        gui::IdScope sw_id(i);
        ImVec4 col = gui::ConvertSnesColorToImVec4(pal[i]);
        col.w = i == 0 ? 0.0f : 1.0f;
        if (ImGui::ColorButton("##PopPal", col, kSwatchFlags,
                               ImVec2(btn_sz, btn_sz))) {
          state_->current_color_index = static_cast<uint8_t>(i);
        }
        if (state_->current_color_index == i) {
          const auto p0 = ImGui::GetItemRectMin();
          const auto p1 = ImGui::GetItemRectMax();
          ImGui::GetWindowDrawList()->AddRect(
              ImVec2(p0.x - 1, p0.y - 1), ImVec2(p1.x + 1, p1.y + 1),
              ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 1.5f);
        }
      }
      DrawPopoutSubsetControls(static_cast<int>(sheet_id),
                               max_colors > 8 ? 4 : 3, key.c_str());
      const float dock_w =
          ImGui::CalcTextSize("Dock").x + ImGui::GetStyle().FramePadding.x * 2;
      place_popout_inline(dock_w);
      if (ImGui::SmallButton("Dock##PopDock")) {
        open = false;
      }

      draw_popout_canvas_child(
          key, pview, absl::StrFormat("Sheet %02X is not active", sheet_id));
    }
    ImGui::End();
    if (!open) {
      close_sheets.push_back(sheet_id);
    }
  }
  for (uint16_t id : close_sheets) {
    popout_view_states_.erase(absl::StrFormat("sheet_%02X", id));
    ClosePoppedOutCanvas(id);
  }

  // Render popped-out scratch / custom asset canvas windows.
  std::vector<uint64_t> close_scratch;
  if (scratch_view_ != nullptr) {
    for (uint64_t asset_id : popped_out_scratch_assets_) {
      const auto* asset = scratch_view_->AssetById(asset_id);
      if (asset == nullptr) {
        close_scratch.push_back(asset_id);
        continue;
      }
      bool open = true;
      const std::string key = absl::StrFormat(
          "scratch_%llu", static_cast<unsigned long long>(asset_id));
      const std::string title = absl::StrFormat(
          "Canvas: %s (%dbpp)###Popout_%s", asset->name, asset->bpp, key);
      if (focus_popout_key_ == key) {
        ImGui::SetNextWindowFocus();
        focus_popout_key_.clear();
      }
      const ImVec2 default_pos(
          work_pos.x + 32.0f +
              static_cast<float>(popout_window_index % 2) * 536.0f,
          work_pos.y + 48.0f +
              static_cast<float>(popout_window_index / 2) * 336.0f);
      ImGui::SetNextWindowPos(default_pos, ImGuiCond_FirstUseEver);
      ImGui::SetNextWindowSize(ImVec2(520, 320), ImGuiCond_FirstUseEver);
      ++popout_window_index;
      if (ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoCollapse)) {
        gui::IdScope popout_scope(key.c_str());
        state_->active_scratch_asset_id = asset_id;
        auto& pview =
            popout_view_states_
                .try_emplace(key, PopoutViewState{state_->zoom_level, false})
                .first->second;
        const float btn_sz = ImGui::GetFrameHeight();
        ImGui::TextColored(gui::GetPrimaryVec4(), "%dbpp", asset->bpp);
        ImGui::SameLine();
        if (gui::CenteredIconButton(ICON_MD_ZOOM_OUT "##PopSZoomOut", btn_sz)) {
          pview.zoom = std::clamp(pview.zoom - 1.0f, 1.0f, 16.0f);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%.0fx", pview.zoom);
        ImGui::SameLine();
        if (gui::CenteredIconButton(ICON_MD_ZOOM_IN "##PopSZoomIn", btn_sz)) {
          pview.zoom = std::clamp(pview.zoom + 1.0f, 1.0f, 16.0f);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Fit##PopSFit")) {
          pview.fit_requested = true;
        }
        const int max_colors = 1 << asset->bpp;
        constexpr auto kSwatchFlags =
            ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder;
        for (int i = 0; i < max_colors; ++i) {
          ImGui::SameLine(0.0f, 2.0f);
          gui::IdScope sw_id(i);
          const bool allowed = IsColorAllowed(i);
          const uint16_t c = asset->palette[i];
          ImVec4 col = gui::ConvertSnesColorToImVec4(gfx::SnesColor(c));
          col.w = allowed ? (i == 0 ? 0.0f : 1.0f) : 0.35f;
          if (ImGui::ColorButton("##PopSPal", col, kSwatchFlags,
                                 ImVec2(btn_sz, btn_sz)) &&
              allowed) {
            state_->current_color_index = static_cast<uint8_t>(i);
          }
          if (state_->current_color_index == i) {
            const auto p0 = ImGui::GetItemRectMin();
            const auto p1 = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRect(
                ImVec2(p0.x - 1, p0.y - 1), ImVec2(p1.x + 1, p1.y + 1),
                ImGui::GetColorU32(gui::GetSelectedColor()), 0.0f, 1.5f);
          }
        }
        DrawPopoutSubsetControls(-1, asset->bpp, key.c_str());
        const float dock_w = ImGui::CalcTextSize("Dock").x +
                             ImGui::GetStyle().FramePadding.x * 2;
        place_popout_inline(dock_w);
        if (ImGui::SmallButton("Dock##PopSDock")) {
          open = false;
        }

        draw_popout_canvas_child(key, pview, "");
      }
      ImGui::End();
      if (!open) {
        close_scratch.push_back(asset_id);
      }
    }
  }
  for (uint64_t id : close_scratch) {
    popout_view_states_.erase(
        absl::StrFormat("scratch_%llu", static_cast<unsigned long long>(id)));
    ClosePoppedOutScratchCanvas(id);
  }

  // Always restore the main editor's active target and cursor tracking so
  // hovering or sampling inside popped-out sheets never clobbers them.
  state_->current_sheet_id = saved_sheet;
  state_->active_scratch_asset_id = saved_scratch;
  cursor_in_canvas_ = saved_cursor_in;
  cursor_x_ = saved_cursor_x;
  cursor_y_ = saved_cursor_y;
}

gfx::SnesPalette PixelEditorPanel::DisplayPalette() const {
  if (const auto* scratch = ActiveScratchAsset()) {
    const int count = 1 << scratch->bpp;
    std::vector<gfx::SnesColor> colors;
    colors.reserve(count);
    for (int i = 0; i < count; ++i) {
      colors.emplace_back(scratch->palette[i]);
      colors.back().set_transparent(i == 0);
    }
    return gfx::SnesPalette(colors);
  }
  if (const auto* target = state_->SourceTarget()) {
    return target->palette;
  }
  const auto& sheets = gfx::Arena::Get().gfx_sheets();
  if (state_->current_sheet_id >= sheets.size()) {
    return {};
  }
  const auto& sheet = sheets[state_->current_sheet_id];
  const auto* palette = platform::GetSurfacePalette(sheet.surface());
  if (!palette) {
    return {};
  }

  // Bitmap::palette() retains the full source bank. Manual row selection
  // applies a slice to the surface, inserting transparent index zero. Pixel
  // tools and PNG transfer must use those displayed three-bit indices.
  std::vector<gfx::SnesColor> colors;
  const int count = std::min(8, palette->ncolors);
  colors.reserve(count);
  for (int i = 0; i < count; ++i) {
    const auto& color = palette->colors[i];
    colors.emplace_back(color.r, color.g, color.b);
    colors.back().set_transparent(i == 0);
  }
  return gfx::SnesPalette(colors);
}

namespace {
void SyncScratchBitmap(gfx::Bitmap& bmp, const GraphicsScratchAsset& scratch,
                       bool force_update) {
  const bool needs_create = !bmp.is_active();
  if (!needs_create && !force_update) {
    return;
  }
  if (needs_create) {
    bmp.Create(128, 32, 8, scratch.pixels);
  } else {
    bmp.set_data(scratch.pixels);
  }
  std::vector<SDL_Color> colors(16);
  for (int i = 0; i < 16; ++i) {
    const uint16_t c = scratch.palette[i];
    colors[i] = {static_cast<Uint8>((c & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 5) & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 10) & 31) * 255 / 31),
                 static_cast<Uint8>(i == 0 ? 0 : 255)};
  }
  bmp.SetPalette(colors);
  bmp.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
  gfx::Arena::Get().QueueTextureCommand(
      needs_create ? gfx::Arena::TextureCommandType::CREATE
                   : gfx::Arena::TextureCommandType::UPDATE,
      &bmp);
}
}  // namespace

gfx::Bitmap& PixelEditorPanel::DisplaySheet() {
  if (const auto* scratch = ActiveScratchAsset()) {
    const uint64_t rev = scratch_view_->revision();
    if (!rendering_popout_key_.empty()) {
      auto& entry = popout_scratch_bitmaps_[scratch->id];
      const bool needs_update =
          !entry.bitmap.is_active() || entry.revision != rev;
      SyncScratchBitmap(entry.bitmap, *scratch, needs_update);
      entry.revision = rev;
      return entry.bitmap;
    }
    const bool needs_update = !scratch_display_bitmap_.is_active() ||
                              scratch_display_id_ != scratch->id ||
                              scratch_display_revision_ != rev;
    SyncScratchBitmap(scratch_display_bitmap_, *scratch, needs_update);
    scratch_display_id_ = scratch->id;
    scratch_display_revision_ = rev;
    return scratch_display_bitmap_;
  }
  auto& sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(state_->current_sheet_id);
  if (state_->SourceTarget() == nullptr || !sheet.is_active()) {
    return sheet;
  }
  bool changed = !context_sheet_.is_active();
  if (!context_sheet_.is_active()) {
    context_sheet_.Create(sheet.width(), sheet.height(), 8, sheet.vector());
  } else if (context_sheet_.vector() != sheet.vector()) {
    context_sheet_.set_data(sheet.vector());
    changed = true;
  }
  const auto& palette = DisplayPalette();
  const auto& old = context_sheet_.palette();
  bool palette_changed = old.size() != palette.size();
  for (size_t i = 0; !palette_changed && i < palette.size(); ++i) {
    palette_changed = old[i].snes() != palette[i].snes();
  }
  if (palette_changed) {
    context_sheet_.SetPaletteWithTransparent(palette, 1, 7);
  }
  if (changed || palette_changed || !context_sheet_.texture()) {
    gfx::Arena::Get().QueueTextureCommand(
        context_sheet_.texture() ? gfx::Arena::TextureCommandType::UPDATE
                                 : gfx::Arena::TextureCommandType::CREATE,
        &context_sheet_);
  }
  return context_sheet_;
}

void PixelEditorPanel::DrawSourceContext() {
  if (!state_->source_context ||
      state_->source_context->owner != state_->game_data) {
    return;
  }
  auto& context = *state_->source_context;
  bool return_to_source = false;
  {
    gui::DisabledScope disabled(!context.return_to_source);
    return_to_source = ImGui::SmallButton(tr("Return to source"));
    gui::AutoRegisterLastItem("button", "Return to source");
  }
  if (return_to_source) {
    // Copy before invoking: navigation may replace editor state.
    auto navigate = context.return_to_source;
    FinishGesture();
    navigate();
    return;
  }
  if (draw_source_preview_ && context.render_preview) {
    ImGui::SameLine();
    ImGui::Checkbox(tr("Preview"), &show_source_preview_);
    gui::AutoRegisterLastItem("checkbox", "Show source preview");
  }
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_INFO_OUTLINE "##SourceDetails",
                              ImGui::GetFrameHeight())) {
    ImGui::OpenPopup("Source details");
  }
  gui::AutoRegisterLastItem("button", "Source details");
  HOVER_HINT("Source, drawing pattern and palette details");
  if (ImGui::BeginPopup("Source details")) {
    {
      gui::TextWrapScope wrap_scope(ImGui::GetCursorPosX() +
                                    28 * ImGui::GetFontSize());
      ImGui::TextWrapped("%s", context.label.c_str());
      if (!context.drawing_description.empty()) {
        ImGui::TextWrapped(tr("Drawing: %s"),
                           context.drawing_description.c_str());
      }
      if (const auto* target = state_->SourceTarget();
          target && target->source_orientation_mask != 0) {
        ImGui::TextWrapped(tr("Pattern orientations: %s"),
                           target->SourceOrientationLabel().c_str());
        ImGui::TextWrapped("%s",
                           tr("Paint the unflipped source; all uses of this "
                              "sheet share its pixels."));
      }
      if (!context.limitation.empty()) {
        ImGui::TextWrapped("%s", context.limitation.c_str());
      }
    }
    ImGui::Separator();
    bool manual = false;
    {
      gui::DisabledScope disabled(state_->selection.is_floating);
      manual = ImGui::SmallButton(tr("Use manual palette"));
      gui::AutoRegisterLastItem("button", "Use manual palette");
    }
    if (manual)
      ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    if (manual) {
      state_->ClearSourceContext();
      return;
    }
  }
  ImGui::SameLine();
  const ImVec2 label_pos = ImGui::GetCursorScreenPos();
  const ImVec2 label_size(std::max(1.0f, ImGui::GetContentRegionAvail().x),
                          ImGui::GetFrameHeight());
  const ImVec2 text_pos(label_pos.x,
                        label_pos.y + ImGui::GetStyle().FramePadding.y);
  const bool clipped =
      ImGui::CalcTextSize(context.label.c_str()).x > label_size.x;
  const float ellipsis_width = clipped ? ImGui::CalcTextSize("...").x : 0;
  const float text_right =
      label_pos.x + std::max(0.0f, label_size.x - ellipsis_width);
  auto* draw = ImGui::GetWindowDrawList();
  draw->PushClipRect(label_pos, ImVec2(text_right, label_pos.y + label_size.y),
                     true);
  draw->AddText(text_pos, ImGui::GetColorU32(ImGuiCol_Text),
                context.label.c_str());
  draw->PopClipRect();
  if (clipped && label_size.x >= ellipsis_width) {
    draw->AddText(ImVec2(text_right, text_pos.y),
                  ImGui::GetColorU32(ImGuiCol_Text), "...");
  }
  ImGui::Dummy(label_size);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", context.label.c_str());

  if (!context.palette_error.empty()) {
    ImGui::TextWrapped(tr("Source colors could not refresh: %s"),
                       context.palette_error.c_str());
  }
  if (context.targets.empty())
    return;
  const auto& target = context.targets[context.selected_target];
  gui::DisabledScope disabled(state_->selection.is_floating);
  ImGui::SetNextItemWidth(-1);
  const bool open = ImGui::BeginCombo("##SourceTile", target.label.c_str());
  gui::AutoRegisterLastItem("combo", "Source tile");
  if (open) {
    for (size_t i = 0; i < context.targets.size(); ++i) {
      gui::IdScope target_id(static_cast<int>(i));
      if (ImGui::Selectable(context.targets[i].label.c_str(),
                            i == context.selected_target)) {
        state_->SelectSourceTarget(i);
      }
      gui::AutoRegisterLastItem("selectable",
                                absl::StrFormat("Source tile %zu", i));
    }
    ImGui::EndCombo();
  }
}

void PixelEditorPanel::DrawReplacePageButton(uint64_t id) {
  if (ImGui::SmallButton("Replace page...")) {
    const auto status = scratch_view_->PickReplacementPage(id);
    scratch_action_status_ = status.ok() ? "" : std::string(status.message());
    scratch_action_is_error_ = !status.ok();
  }
  gui::AutoRegisterLastItem("button", "Replace page");
  HOVER_HINT(
      "Import a 128 x 32 indexed PNG or 64-tile BIN into this page. Shaded "
      "tiles are reserved by the game.");
}

void PixelEditorPanel::DrawScratchContextBar() {
  const auto* scratch = ActiveScratchAsset();
  if (!scratch || !scratch_view_)
    return;
  const auto* binding = scratch_view_->BindingFor(scratch->id);
  const auto sync_snap = scratch_view_->GetSyncSnapshot();

  gui::StyleVarGuard spacing_guard(ImGuiStyleVar_ItemSpacing,
                                   ImVec2(4, ImGui::GetStyle().ItemSpacing.y));
  if (binding) {
    const std::string header_text =
        absl::StrFormat(ICON_MD_AUTO_AWESOME " %dbpp %s", scratch->bpp,
                        binding->asset_label.c_str());
    const bool has_stepper = binding->page_count > 1 && custom_page_stepper_;
    const std::string page_btn_text = absl::StrFormat(
        "Page %zu/%zu", binding->page_index + 1, binding->page_count);
    const float btn_size = ImGui::GetFrameHeight();
    const float stepper_w =
        has_stepper
            ? (btn_size * 2.0f + ImGui::CalcTextSize(page_btn_text.c_str()).x +
               ImGui::GetStyle().FramePadding.x * 2.0f +
               ImGui::GetStyle().ItemSpacing.x * 3.0f + 8.0f)
            : 0.0f;
    const float avail_x = ImGui::GetContentRegionAvail().x;
    const float title_w = std::max(60.0f, avail_x - stepper_w);
    const ImVec2 title_pos = ImGui::GetCursorScreenPos();
    const float title_h = ImGui::GetFrameHeight();
    const ImVec2 text_pos(title_pos.x,
                          title_pos.y + ImGui::GetStyle().FramePadding.y);
    const ImU32 info_col = ImGui::ColorConvertFloat4ToU32(gui::GetInfoColor());
    auto* draw = ImGui::GetWindowDrawList();
    const bool clipped = ImGui::CalcTextSize(header_text.c_str()).x > title_w;
    const float ell_w = clipped ? ImGui::CalcTextSize("...").x : 0.0f;
    const float text_right = title_pos.x + std::max(0.0f, title_w - ell_w);
    draw->PushClipRect(title_pos, ImVec2(text_right, title_pos.y + title_h),
                       true);
    draw->AddText(text_pos, info_col, header_text.c_str());
    draw->PopClipRect();
    if (clipped && title_w >= ell_w) {
      draw->AddText(ImVec2(text_right, text_pos.y), info_col, "...");
    }
    ImGui::Dummy(ImVec2(title_w, title_h));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s%s%s", binding->asset_label.c_str(),
                        binding->page_label.empty() ? "" : "\nPage: ",
                        binding->page_label.c_str());
    }

    if (has_stepper) {
      ImGui::SameLine();
      const bool can_prev = !HasActiveStroke() && binding->page_index > 0;
      const bool can_next =
          !HasActiveStroke() && (binding->page_index + 1) < binding->page_count;
      {
        gui::DisabledScope prev_dis(!can_prev);
        if (gui::CenteredIconButton(ICON_MD_CHEVRON_LEFT "##PrevCustomPage",
                                    btn_size) &&
            can_prev) {
          const auto st =
              custom_page_stepper_(binding->asset_id, binding->page_index - 1);
          scratch_action_status_ = st.ok() ? "" : std::string(st.message());
          scratch_action_is_error_ = !st.ok();
          return;
        }
        gui::AutoRegisterLastItem("button", "Previous custom page");
        HOVER_HINT("Open the previous page of this custom sheet");
      }
      ImGui::SameLine();
      {
        gui::DisabledScope jump_dis(HasActiveStroke());
        const std::string page_btn = page_btn_text + "##CustomPageJump";
        if (ImGui::SmallButton(page_btn.c_str()) && custom_page_quick_picker_) {
          ImGui::OpenPopup("CustomPageQuickJump");
        }
        gui::AutoRegisterLastItem("button", "Custom page picker");
        HOVER_HINT("Open visual thumbnail picker for all pages of this asset");
      }
      if (ImGui::BeginPopup("CustomPageQuickJump")) {
        if (custom_page_quick_picker_ &&
            custom_page_quick_picker_(binding->asset_id, binding->page_index)) {
          ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
      }
      ImGui::SameLine();
      {
        gui::DisabledScope next_dis(!can_next);
        if (gui::CenteredIconButton(ICON_MD_CHEVRON_RIGHT "##NextCustomPage",
                                    btn_size) &&
            can_next) {
          const auto st =
              custom_page_stepper_(binding->asset_id, binding->page_index + 1);
          scratch_action_status_ = st.ok() ? "" : std::string(st.message());
          scratch_action_is_error_ = !st.ok();
          return;
        }
        gui::AutoRegisterLastItem("button", "Next custom page");
        HOVER_HINT("Open the next page of this custom sheet");
      }
    }
    {
      gui::DisabledScope disabled_sync(HasActiveStroke() || sync_snap.running);
      DrawReplacePageButton(scratch->id);
      ImGui::SameLine();
      if (ImGui::SmallButton(ICON_MD_SYNC " Save & Sync")) {
        const auto st = scratch_view_->SaveAndSyncAsset(scratch->id);
        scratch_action_status_ =
            st.ok() ? "Syncing to repo..." : std::string(st.message());
        scratch_action_is_error_ = !st.ok();
      }
      HOVER_HINT(
          "Write this page to its .bin file and run the project's repository "
          "sync command");
    }
    if (sync_snap.running) {
      ImGui::SameLine();
      if (ImGui::SmallButton(ICON_MD_STOP " Cancel")) {
        scratch_view_->CancelSync();
      }
    }
  } else {
    ImGui::TextColored(gui::GetInfoColor(), ICON_MD_BRUSH " %dbpp Scratch: %s",
                       scratch->bpp, scratch->name.c_str());
  }

  ImGui::SameLine();
  {
    const bool can_apply_rom =
        !HasActiveStroke() &&
        std::all_of(scratch->pixels.begin(), scratch->pixels.end(),
                    [](uint8_t p) { return p <= 7; });
    gui::DisabledScope disabled_apply(!can_apply_rom);
    if (ImGui::SmallButton(ICON_MD_CHECK " Apply to ROM")) {
      const auto st = scratch_view_->ApplyAssetToSheet(scratch->id);
      scratch_action_status_ =
          st.ok() ? absl::StrFormat("Applied to ROM sheet %02X",
                                    state_->current_sheet_id)
                  : std::string(st.message());
      scratch_action_is_error_ = !st.ok();
    }
    HOVER_HINT(can_apply_rom
                   ? "Apply pixels (indices 0-7) to the active ROM sheet"
                   : "Requires indices 0-7 to write to a 3bpp ROM sheet");
  }
  ImGui::SameLine();
  {
    gui::DisabledScope disabled_export(HasActiveStroke());
    if (ImGui::SmallButton(ICON_MD_FILE_DOWNLOAD " BIN")) {
      const auto path =
          util::FileDialogWrapper::ShowSaveFileDialog(scratch->name, "bin");
      if (!path.empty()) {
        const auto st = scratch_view_->ExportAssetBin(scratch->id, path);
        scratch_action_status_ =
            st.ok() ? ("Exported " + path) : std::string(st.message());
        scratch_action_is_error_ = !st.ok();
      }
    }
    HOVER_HINT("Export this 64-tile asset to a planar SNES .bin file");
  }
  if (sync_snap.started) {
    ImGui::SameLine();
    if (sync_snap.running) {
      ImGui::TextColored(gui::GetInfoColor(), "Syncing...");
    } else if (sync_snap.finished && sync_snap.status.ok() &&
               sync_snap.exit_code == 0) {
      ImGui::TextColored(gui::GetSuccessColor(),
                         ICON_MD_CHECK_CIRCLE " Synced");
    } else if (sync_snap.finished) {
      ImGui::TextColored(gui::GetErrorColor(), ICON_MD_ERROR " Sync err %d",
                         sync_snap.exit_code);
      if (ImGui::IsItemHovered() && !sync_snap.output.empty()) {
        ImGui::SetTooltip("%s", sync_snap.output.c_str());
      }
    }
  } else if (!scratch_action_status_.empty()) {
    ImGui::SameLine();
    ImGui::TextColored(scratch_action_is_error_ ? gui::GetErrorColor()
                                                : gui::GetSuccessColor(),
                       "%s", scratch_action_status_.c_str());
  }
}

void PixelEditorPanel::DrawWorkbenchToggles() {
  if (!panel_visible_ || !toggle_panel_)
    return;
  struct Toggle {
    const char* id;
    const char* icon;
    const char* widget_name;
    const char* tip;
  };
  const Toggle toggles[] = {
      {"graphics.sheet_browser_v2", ICON_MD_VIEW_LIST, "Toggle Sheet Browser",
       "Sheet Browser"},
      {"graphics.palette_controls", ICON_MD_PALETTE, "Palette Rail",
       "Palette Rail"},
      {"graphics.usage_preview", ICON_MD_PREVIEW, "Live Preview",
       "Live Preview"},
      {"graphics.scratch", ICON_MD_BRUSH, "Scratch Library", "Scratch Library"},
      {"graphics.link_sprite_editor", ICON_MD_ACCESSIBILITY_NEW,
       "Link & Mask Sprites", "Link & Mask Sprites"},
      {"graphics.gfx_group_editor", ICON_MD_VIEW_MODULE, "Graphics Groups",
       "Graphics Groups"},
      {"graphics.image_import", ICON_MD_IMAGE, "Image Import", "Image Import"},
      {"graphics.trade_chains", ICON_MD_SWAP_HORIZ, "Trade Chains",
       "Trade Chains"},
  };
  const float button_size = ImGui::GetFrameHeight();
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  bool first = true;
  for (const auto& toggle : toggles) {
    if (!first) {
      if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
              button_size <=
          row_right) {
        ImGui::SameLine();
      }
    }
    first = false;
    const bool open = panel_visible_(toggle.id);
    std::optional<gui::StyleColorGuard> selected;
    if (open)
      selected.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    gui::IdScope toggle_scope(toggle.id);
    if (gui::CenteredIconButton(toggle.icon, button_size))
      toggle_panel_(toggle.id);
    gui::AutoRegisterLastItem("button", toggle.widget_name);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", toggle.tip);
  }
  const float new_btn_w = ImGui::CalcTextSize(ICON_MD_ADD " New").x +
                          ImGui::GetStyle().FramePadding.x * 2.0f;
  if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + new_btn_w <=
      row_right) {
    ImGui::SameLine();
  }
  {
    gui::StyleColorGuard new_btn_col(ImGuiCol_Button, gui::GetPrimaryVec4());
    if (ImGui::Button(ICON_MD_ADD " New##NewGraphicBtn")) {
      open_new_graphic_modal_ = true;
    }
    gui::AutoRegisterLastItem("button", "New Graphic");
    HOVER_HINT(
        "Create a new 2/3/4bpp graphic, jump to a free ROM slot, or import a "
        "PNG");
  }
}

void PixelEditorPanel::DrawToolbar() {
  struct Tool {
    PixelTool tool;
    const char* icon;
    const char* label;
  };
  const Tool tools[] = {
      {PixelTool::kSelect, ICON_MD_SELECT_ALL, "Select (M)"},
      {PixelTool::kHand, ICON_MD_PAN_TOOL, "Hand (H)"},
      {PixelTool::kPencil, ICON_MD_DRAW, "Pencil (B)"},
      {PixelTool::kBrush, ICON_MD_BRUSH, "Brush (P)"},
      {PixelTool::kEraser, ICON_MD_AUTO_FIX_HIGH, "Eraser (E)"},
      {PixelTool::kFill, ICON_MD_FORMAT_COLOR_FILL, "Fill (G)"},
      {PixelTool::kLine, ICON_MD_HORIZONTAL_RULE, "Line (L)"},
      {PixelTool::kRectangle, ICON_MD_CROP_SQUARE, "Rectangle (R)"},
      {PixelTool::kEyedropper, ICON_MD_COLORIZE, "Eyedropper (I)"},
  };
  const float button_size = ImGui::GetFrameHeight();
  const bool uses_brush = state_->current_tool == PixelTool::kPencil ||
                          state_->current_tool == PixelTool::kBrush ||
                          state_->current_tool == PixelTool::kEraser;
  // Nine tools, Undo/Redo, Symmetry, Transform, View, Edit, and Tooltip toggle.
  const float toolbar_width =
      16 * button_size + 15 * ImGui::GetStyle().ItemSpacing.x +
      (uses_brush ? 60 + ImGui::GetStyle().ItemSpacing.x : 0);
  if (ImGui::GetContentRegionAvail().x < toolbar_width) {
    ImGui::SetNextItemWidth(gui::ScaledPx(110));
    if (ImGui::BeginCombo("##PixelTool", state_->GetToolName())) {
      for (const auto& tool : tools) {
        if (ImGui::Selectable(tool.label, state_->current_tool == tool.tool)) {
          state_->SetTool(tool.tool);
        }
      }
      ImGui::EndCombo();
    }
  } else {
    for (const auto& tool : tools) {
      std::optional<gui::StyleColorGuard> selected;
      if (state_->current_tool == tool.tool) {
        selected.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
      }
      if (gui::CenteredIconButton(tool.icon, button_size)) {
        state_->SetTool(tool.tool);
      }
      gui::AutoRegisterLastItem("button", tool.label);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tool.label);
      if (&tool != &tools[8])
        ImGui::SameLine();
    }
  }
  ImGui::SameLine();

  // Brush size for pencil/brush/eraser
  if (uses_brush) {
    ImGui::SetNextItemWidth(gui::ScaledPx(52));
    int brush = state_->brush_size;
    if (ImGui::SliderInt("##BrushSize", &brush, 1, 8, "%dpx")) {
      state_->brush_size = static_cast<uint8_t>(brush);
    }
    HOVER_HINT("Brush size ([ / ])");
    ImGui::SameLine();
  }

  // Undo/Redo buttons
  {
    gui::DisabledScope undo_disabled(HasActiveStroke() || !undo_manager_ ||
                                     !undo_manager_->CanUndo());
    if (gui::CenteredIconButton(ICON_MD_UNDO, button_size) && undo_manager_) {
      ExecuteHistoryStep(false);
    }
    gui::AutoRegisterLastItem("button", "Undo pixels");
    HOVER_HINT("Undo (Cmd/Ctrl+Z)");
  }

  ImGui::SameLine();

  {
    gui::DisabledScope redo_disabled(HasActiveStroke() || !undo_manager_ ||
                                     !undo_manager_->CanRedo());
    if (gui::CenteredIconButton(ICON_MD_REDO, button_size) && undo_manager_) {
      ExecuteHistoryStep(true);
    }
    gui::AutoRegisterLastItem("button", "Redo pixels");
    HOVER_HINT("Redo (Cmd/Ctrl+Shift+Z)");
  }

  ImGui::SameLine();
  // Symmetry mode toggle/popup
  {
    const bool sym_active = state_->symmetry_mode != PixelSymmetryMode::kNone;
    std::optional<gui::StyleColorGuard> sym_sel;
    if (sym_active)
      sym_sel.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    if (gui::CenteredIconButton(ICON_MD_COMPARE "##SymmetryPopupBtn",
                                button_size)) {
      ImGui::OpenPopup("Symmetry options");
    }
    gui::AutoRegisterLastItem("button", "Symmetry options");
    HOVER_HINT(
        "Mirror drawing across X / Y / 4-way within tile, 16x16, or selection");
    if (ImGui::BeginPopup("Symmetry options")) {
      ImGui::TextUnformatted(tr("Mirror mode"));
      int mode = static_cast<int>(state_->symmetry_mode);
      if (ImGui::RadioButton(tr("Off"), &mode, 0) ||
          ImGui::RadioButton(tr("Mirror X (Horizontal)"), &mode, 1) ||
          ImGui::RadioButton(tr("Mirror Y (Vertical)"), &mode, 2) ||
          ImGui::RadioButton(tr("4-Way (X + Y)"), &mode, 3)) {
        state_->symmetry_mode = static_cast<PixelSymmetryMode>(mode);
      }
      ImGui::Separator();
      ImGui::TextUnformatted(tr("Axis bounds"));
      int scope = static_cast<int>(state_->symmetry_scope);
      if (ImGui::RadioButton(tr("8x8 Tile"), &scope, 0) ||
          ImGui::RadioButton(tr("16x16 Block"), &scope, 1) ||
          ImGui::RadioButton(tr("Active Selection"), &scope, 2)) {
        state_->symmetry_scope = static_cast<PixelSymmetryScope>(scope);
      }
      ImGui::Separator();
      ImGui::Checkbox(tr("Filled Rectangle (or hold Shift)"),
                      &state_->rect_filled);
      ImGui::EndPopup();
    }
  }

  ImGui::SameLine();
  // Pixel / Tile Transform popup (Flip H, Flip V, Rotate 90, Nudge)
  {
    if (gui::CenteredIconButton(ICON_MD_TRANSFORM "##TransformPopupBtn",
                                button_size)) {
      ImGui::OpenPopup("Transform pixels");
    }
    gui::AutoRegisterLastItem("button", "Transform pixels");
    HOVER_HINT("Flip, rotate 90°, or nudge selection / active 8x8 tile");
    if (ImGui::BeginPopup("Transform pixels")) {
      ImGui::TextDisabled(state_->selection.is_floating
                              ? "Target: floating paste"
                              : (state_->selection.is_active
                                     ? "Target: selection"
                                     : "Target: active 8x8 tile"));
      if (ImGui::Button(ICON_MD_FLIP " Flip H (Shift+H)")) {
        TransformFlipHorizontal();
      }
      ImGui::SameLine();
      if (ImGui::Button(ICON_MD_FLIP " Flip V (Shift+V)")) {
        TransformFlipVertical();
      }
      if (ImGui::Button(ICON_MD_ROTATE_RIGHT " Rotate 90° CW (Shift+R)")) {
        TransformRotate90CW();
      }
      ImGui::Separator();
      ImGui::TextUnformatted(tr("Nudge 1px (wrap)"));
      const float nudge_size = ImGui::GetFrameHeight();
      if (gui::CenteredIconButton(ICON_MD_ARROW_BACK "##NudgeL", nudge_size))
        TransformNudge(-1, 0);
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_ARROW_UPWARD "##NudgeU", nudge_size))
        TransformNudge(0, -1);
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_ARROW_DOWNWARD "##NudgeD",
                                  nudge_size))
        TransformNudge(0, 1);
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_ARROW_FORWARD "##NudgeR", nudge_size))
        TransformNudge(1, 0);
      ImGui::EndPopup();
    }
  }
}

void PixelEditorPanel::DrawViewControls() {
  ImGui::Checkbox(tr("Pixel grid (6x zoom)"), &state_->show_pixel_grid);
  ImGui::Checkbox(tr("8x8 tile grid"), &state_->show_grid);
  ImGui::Checkbox(tr("16x16 block grid"), &state_->show_tile_boundaries);
  ImGui::Checkbox(tr("Cursor crosshair"), &state_->show_cursor_crosshair);
  ImGui::Checkbox(tr("Brush preview"), &state_->show_brush_preview);
  DrawActualSizePreviewControls(&state_->show_actual_size_preview,
                                &state_->actual_size_preview_scale);
  ImGui::Checkbox(tr("Transparency grid"), &state_->show_transparency_grid);
  if (ImGui::Checkbox(tr("Fit to pane"), &fit_to_pane_)) {
    if (fit_to_pane_) {
      fit_canvas_requested_ = true;
    }
  }
  bool tooltip_enabled = show_pixel_tooltip_ && state_->show_pixel_info_tooltip;
  if (ImGui::Checkbox(tr("Pixel info tooltip"), &tooltip_enabled)) {
    show_pixel_tooltip_ = tooltip_enabled;
    state_->show_pixel_info_tooltip = tooltip_enabled;
  }
  ImGui::Checkbox(tr("Auto-remap out-of-depth colors"),
                  &auto_remap_out_of_depth_);
  if (ImGui::CollapsingHeader(tr("Sheet overview"))) {
    DrawMiniMap();
  }
}

void PixelEditorPanel::DrawActiveCanvasSurface(gfx::Bitmap& sheet) {
  const ImVec2 scroll(ImGui::GetScrollX(), ImGui::GetScrollY());
  const ImVec2 entry_screen = ImGui::GetCursorScreenPos();
  const ImVec2 raw_avail = ImGui::GetContentRegionAvail();
  const ImVec2 available(std::max(1.0f, raw_avail.x - scroll.x),
                         std::max(1.0f, raw_avail.y - scroll.y));

  if (!rendering_popout_key_.empty()) {
    auto& pview = popout_view_states_[rendering_popout_key_];
    if (pview.fit_requested) {
      pview.zoom =
          std::clamp(std::floor(std::min(available.x / sheet.width(),
                                         available.y / sheet.height())),
                     1.0f, 16.0f);
      pview.fit_requested = false;
    }
  } else if (fit_canvas_requested_ || fit_to_pane_) {
    // Fit once after the sheet tabs establish the actual canvas space, or keep
    // refitting while Fit pane is enabled. Ordinary resizes without the toggle
    // leave the artist's zoom alone.
    state_->SetZoom(std::floor(
        std::min(available.x / sheet.width(), available.y / sheet.height())));
    fit_canvas_requested_ = false;
  }

  // Calculate canvas size based on zoom
  const float zoom = ActiveZoom();
  const float canvas_width = sheet.width() * zoom;
  const float canvas_height = sheet.height() * zoom;

  // Center small sheets cleanly in the viewport; preserve zero origin margin
  // when scrollable.
  const float pad_x =
      std::max(0.0f, std::floor((available.x - canvas_width) * 0.5f));
  const float pad_y =
      std::max(0.0f, std::floor((available.y - canvas_height) * 0.5f));
  if (pad_x > 0.0f || pad_y > 0.0f) {
    const ImVec2 cursor = ImGui::GetCursorPos();
    ImGui::SetCursorPos(ImVec2(cursor.x + pad_x, cursor.y + pad_y));
  }

  // Draw canvas background
  ActiveCanvas().DrawBackground(ImVec2(canvas_width, canvas_height));
  if (rendering_popout_key_.empty()) {
    last_canvas_inner_min_ =
        ImVec2(entry_screen.x + scroll.x, entry_screen.y + scroll.y);
    last_canvas_inner_size_ = available;
    last_canvas_origin_ = ActiveCanvas().zero_point();
    last_rendered_zoom_ = zoom;
    last_rendered_sheet_ = state_->current_sheet_id;
    last_rendered_scratch_id_ = state_->active_scratch_asset_id;
    last_canvas_geometry_valid_ = true;
  }
  cursor_in_canvas_ = false;
  if (ImGui::IsItemHovered() &&
      (IsEditingScratch() || !annotation_tool_.active())) {
    cursor_in_canvas_ = true;
    const ImVec2 pixel_pos = ScreenToPixel(ImGui::GetMousePos());
    cursor_x_ = std::clamp(static_cast<int>(pixel_pos.x), 0,
                           std::max(0, sheet.width() - 1));
    cursor_y_ = std::clamp(static_cast<int>(pixel_pos.y), 0,
                           std::max(0, sheet.height() - 1));
  }

  // Draw transparency checkerboard background if enabled
  if (state_->show_transparency_grid) {
    DrawTransparencyGrid(canvas_width, canvas_height);
  }

  // Draw the sheet texture
  if (sheet.texture()) {
    ActiveCanvas().draw_list()->AddImage(
        (ImTextureID)(intptr_t)sheet.texture(), ActiveCanvas().zero_point(),
        ImVec2(ActiveCanvas().zero_point().x + canvas_width,
               ActiveCanvas().zero_point().y + canvas_height),
        ImVec2(0, 0), ImVec2(1, 1), ImGui::GetColorU32(IM_COL32_WHITE));
  }

  // The final page can end part way through a row. Mark the missing tiles
  // so the non-editable portion of the fixed scratch canvas is visible.
  if (const auto* asset = ActiveScratchAsset();
      asset && asset->TileCount() < 64) {
    for (int tile = asset->TileCount(); tile < 64; ++tile) {
      const auto lo = PixelToScreen((tile % 16) * 8, (tile / 16) * 8);
      const auto hi = PixelToScreen((tile % 16 + 1) * 8, (tile / 16 + 1) * 8);
      ActiveCanvas().draw_list()->AddRectFilled(
          lo, hi, ImGui::GetColorU32(ImGuiCol_FrameBg));
      ActiveCanvas().draw_list()->AddLine(lo, hi,
                                          ImGui::GetColorU32(ImGuiCol_Border));
    }
  }
  // Draw grid if enabled
  if (state_->show_grid) {
    ActiveCanvas().DrawGrid(8.0f * zoom);
  }
  if (const auto* scratch = ActiveScratchAsset())
    scratch_view_->DrawReservedTiles(scratch->id, ActiveCanvas().draw_list(),
                                     ActiveCanvas().zero_point(), zoom);
  DrawPixelGrids(canvas_width, canvas_height);

  // Draw transient tile highlight (e.g., from "Edit Graphics" jump)
  if (!IsEditingScratch()) {
    DrawTileHighlight(sheet);
  }

  // Draw selection rectangle if active
  if (state_->selection.is_active) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    const ImVec2 sel_min =
        PixelToScreen(state_->selection.x, state_->selection.y);
    const ImVec2 sel_max =
        PixelToScreen(state_->selection.x + state_->selection.width,
                      state_->selection.y + state_->selection.height);
    ActiveCanvas().draw_list()->AddRect(
        sel_min, sel_max,
        ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.selection_primary)),
        0.0f, 2.0f);
    ActiveCanvas().draw_list()->AddRect(
        sel_min, sel_max,
        ImGui::GetColorU32(
            gui::ConvertColorToImVec4(theme.border_shadow.WithAlpha(0.5f))),
        0.0f, 1.0f);
  }

  DrawFloatingPaste();
  SyncHistoryPingObserver(sheet);
  DrawPixelChangePing(ActiveCanvas().draw_list(), ActiveCanvas().zero_point(),
                      zoom, &change_ping_, state_->current_sheet_id,
                      state_->active_scratch_asset_id, ImGui::GetTime(),
                      gui::GetAnimator().reduced_motion());

  // Draw symmetry axis guide when mirroring is active
  if (state_->symmetry_mode != PixelSymmetryMode::kNone && cursor_in_canvas_) {
    DrawSymmetryGuide(sheet.width(), sheet.height());
  }

  // Draw tool preview (line/rectangle)
  if (show_tool_preview_ && is_drawing_) {
    DrawPixelShapeDragPreview(
        ActiveCanvas().draw_list(),
        PixelToScreen(static_cast<int>(tool_start_pixel_.x),
                      static_cast<int>(tool_start_pixel_.y)),
        PixelToScreen(static_cast<int>(preview_end_.x),
                      static_cast<int>(preview_end_.y)),
        state_->current_tool);
  }

  // Draw cursor crosshair overlay if enabled and cursor in canvas
  if (state_->show_cursor_crosshair && cursor_in_canvas_) {
    DrawCursorCrosshair();
  }

  // Draw brush + symmetry mirror preview for pencil/brush/eraser tools
  if (state_->show_brush_preview && cursor_in_canvas_ &&
      (state_->current_tool == PixelTool::kPencil ||
       state_->current_tool == PixelTool::kBrush ||
       state_->current_tool == PixelTool::kEraser)) {
    DrawBrushPreview();
  }

  if (state_->show_actual_size_preview && zoom >= 4.0f) {
    DrawActualSizeTilePreviewOverlay(
        ImGui::GetWindowDrawList(),
        ImVec2(entry_screen.x + scroll.x, entry_screen.y + scroll.y), available,
        sheet, cursor_x_, cursor_y_, state_->actual_size_preview_scale);
  }

  ActiveCanvas().DrawOverlay();
  AcceptDonorStamp();
  AcceptCanvasExternalDrops();

  // While the Annotate tool is on it has the pointer and no pixel tool runs.
  // Otherwise the pixel tools read the canvas item first and the marks draw on
  // top without input.
  if (!IsEditingScratch()) {
    SyncAnnotationTarget();
    if (annotation_tool_.active()) {
      const bool canvas_hovered = ImGui::IsItemHovered();
      cursor_in_canvas_ = false;
      if (!DrawAnnotationLayer(canvas_width, canvas_height, canvas_hovered)) {
        HandleCanvasInput();
      }
    } else {
      HandleCanvasInput();
      DrawAnnotationLayer(canvas_width, canvas_height, false);
    }
  } else {
    HandleCanvasInput();
  }

  // Smooth cursor-anchored mouse-wheel zoom (Alt/Ctrl/Cmd + wheel, or wheel in
  // Hand tool) without leaving the canvas or stealing wheel from inputs/popups.
  const auto& wheel_io = ImGui::GetIO();
  if (ImGui::IsWindowHovered() && !wheel_io.WantTextInput &&
      !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
      wheel_io.MouseWheel != 0.0f &&
      (wheel_io.KeyAlt || wheel_io.KeyCtrl || wheel_io.KeySuper ||
       state_->current_tool == PixelTool::kHand)) {
    const float factor = std::pow(1.18f, wheel_io.MouseWheel);
    const float target_zoom = std::clamp(ActiveZoom() * factor, 1.0f, 16.0f);
    ApplyCenteredZoom(target_zoom, wheel_io.MousePos, true);
  }
  DrawCanvasContextMenu();

  if (!IsEditingScratch() && !is_drawing_ &&
      state_->current_tool != PixelTool::kStamp &&
      !state_->selection.is_floating) {
    if (state_->selection.is_active) {
      const int tile =
          (state_->selection.y / 8) * 16 + (state_->selection.x / 8);
      gui::BeginGfxTileDragSource(state_->current_sheet_id,
                                  static_cast<uint16_t>(tile));
    } else if (cursor_in_canvas_) {
      gui::BeginGfxSheetDragSource(state_->current_sheet_id, state_->game_data);
    }
  }

  // Show pixel info tooltip after hover-intent dwell (~250ms on the same
  // pixel) when enabled, or immediately when Alt is held to peek.
  const bool suppress_hover_tooltip =
      is_drawing_ || dragging_paste_ ||
      ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
  if (ShouldShowHoverDetails() && cursor_in_canvas_ &&
      !suppress_hover_tooltip) {
    if (pixel_hover_intent_.Update(cursor_in_canvas_, cursor_x_, cursor_y_,
                                   ImGui::GetTime(), ImGui::GetIO().KeyAlt)) {
      DrawPixelInfoTooltip(sheet);
    }
  } else {
    pixel_hover_intent_.Reset();
  }
}

void PixelEditorPanel::ApplyCatalogArtDropAtCursor(
    const CatalogAssetPreview& asset, const gui::CatalogArtDragPayload& drop) {
  if (drop.x < 0 || drop.y < 0 || drop.width <= 0 || drop.height <= 0 ||
      drop.x + drop.width > asset.width ||
      drop.y + drop.height > asset.height ||
      asset.indexed_pixels.size() !=
          static_cast<size_t>(asset.width) * asset.height) {
    clipboard_status_ = "Dropped catalog crop is out of bounds.";
    clipboard_status_is_error_ = true;
    return;
  }

  const int canvas_w = ActiveCanvasWidth();
  const int canvas_h = ActiveCanvasHeight();
  const ImVec2 at = ScreenToPixel(ImGui::GetMousePos());
  int drop_x = ImGui::GetIO().KeyAlt
                   ? static_cast<int>(std::floor(at.x))
                   : static_cast<int>(std::floor(at.x / 8.0f)) * 8;
  int drop_y = ImGui::GetIO().KeyAlt
                   ? static_cast<int>(std::floor(at.y))
                   : static_cast<int>(std::floor(at.y / 8.0f)) * 8;
  drop_x = std::clamp(drop_x, 0, std::max(0, canvas_w - 1));
  drop_y = std::clamp(drop_y, 0, std::max(0, canvas_h - 1));

  const int copy_w = std::min(drop.width, canvas_w - drop_x);
  const int copy_h = std::min(drop.height, canvas_h - drop_y);
  if (copy_w <= 0 || copy_h <= 0) {
    return;
  }

  const int max_color = std::max(0, ActiveMaxColors() - 1);
  for (int y = 0; y < copy_h; ++y) {
    for (int x = 0; x < copy_w; ++x) {
      const uint8_t px =
          asset.indexed_pixels[static_cast<size_t>(drop.y + y) * asset.width +
                               (drop.x + x)];
      if (px > max_color) {
        clipboard_status_ = absl::StrFormat(
            "Catalog art uses index %u, exceeding active %dbpp range (0-%d).",
            px, max_color <= 7 ? 3 : 4, max_color);
        clipboard_status_is_error_ = true;
        return;
      }
    }
  }

  if (IsEditingScratch()) {
    BeginStroke();
    for (int y = 0; y < copy_h; ++y) {
      for (int x = 0; x < copy_w; ++x) {
        const uint8_t px =
            asset.indexed_pixels[static_cast<size_t>(drop.y + y) * asset.width +
                                 (drop.x + x)];
        WriteActivePixel(drop_x + x, drop_y + y, px);
      }
    }
    EndStroke();
    clipboard_status_ = absl::StrFormat(
        "Stamped %dx%d catalog art onto scratch canvas at (%d,%d).", copy_w,
        copy_h, drop_x, drop_y);
    clipboard_status_is_error_ = false;
    return;
  }

  const auto* store = ActiveSheetStore(*state_);
  const uint16_t sheet_id = state_->current_sheet_id;
  if (!store || !store->HasSheet(sheet_id)) {
    clipboard_status_ = "Active sheet store unavailable for catalog drop.";
    clipboard_status_is_error_ = true;
    return;
  }

  const auto existing = store->Sheet(sheet_id);
  std::vector<uint8_t> after_pixels(existing.begin(), existing.end());
  std::map<uint16_t, uint64_t> tile_masks;
  for (int y = 0; y < copy_h; ++y) {
    for (int x = 0; x < copy_w; ++x) {
      const int dst_x = drop_x + x;
      const int dst_y = drop_y + y;
      const uint8_t px =
          asset.indexed_pixels[static_cast<size_t>(drop.y + y) * asset.width +
                               (drop.x + x)];
      after_pixels[static_cast<size_t>(dst_y) * canvas_w + dst_x] = px;
      const uint16_t tile_idx =
          static_cast<uint16_t>((dst_y / 8) * 16 + (dst_x / 8));
      const int lx = dst_x % 8;
      const int ly = dst_y % 8;
      tile_masks[tile_idx] |= (uint64_t{1} << (ly * 8 + lx));
    }
  }

  std::vector<PixelIndexTarget> targets;
  targets.reserve(tile_masks.size());
  for (const auto& [tile_idx, mask] : tile_masks) {
    targets.push_back(PixelIndexTarget{
        .sheet_id = sheet_id,
        .tile_index = tile_idx,
        .pixel_mask = mask,
        .hflip = false,
        .vflip = false,
    });
  }
  std::map<uint16_t, std::vector<uint8_t>> after_sheets;
  after_sheets.emplace(sheet_id, std::move(after_pixels));
  auto plan_or = PlanPixelIndexReplacement(*state_, targets, after_sheets,
                                           "Stamp catalog art onto sheet",
                                           static_cast<uint8_t>(max_color));
  if (!plan_or.ok()) {
    clipboard_status_ = std::string(plan_or.status().message());
    clipboard_status_is_error_ = true;
    return;
  }
  const absl::Status apply_status =
      undo_manager_ != nullptr
          ? ApplyPixelIndexPlan(*state_, *undo_manager_, *plan_or)
          : ExecutePixelIndexPlan(*state_, *plan_or,
                                  PixelIndexExecution::kApply);
  if (!apply_status.ok()) {
    clipboard_status_ = std::string(apply_status.message());
    clipboard_status_is_error_ = true;
    return;
  }
  clipboard_status_ =
      absl::StrFormat("Stamped %dx%d catalog art onto Sheet $%02X at (%d,%d).",
                      copy_w, copy_h, sheet_id, drop_x, drop_y);
  clipboard_status_is_error_ = false;
}

bool PixelEditorPanel::AcceptExternalDropPayloads() {
  if (const ImGuiPayload* sheet_payload =
          ImGui::AcceptDragDropPayload(gui::kDragPayloadGfxSheet);
      sheet_payload &&
      sheet_payload->DataSize == sizeof(gui::GfxSheetDragPayload)) {
    const auto drop =
        *static_cast<const gui::GfxSheetDragPayload*>(sheet_payload->Data);
    if (drop.owner == nullptr || drop.owner == state_->game_data) {
      FinishGesture();
      state_->SelectSheet(drop.sheet_id);
      clipboard_status_ =
          absl::StrFormat("Opened Sheet $%02X in Pixel Editor.", drop.sheet_id);
      clipboard_status_is_error_ = false;
      return true;
    }
  } else if (const ImGuiPayload* art_payload =
                 ImGui::AcceptDragDropPayload(gui::kDragPayloadCatalogArt);
             art_payload &&
             art_payload->DataSize == sizeof(gui::CatalogArtDragPayload)) {
    const auto drop =
        *static_cast<const gui::CatalogArtDragPayload*>(art_payload->Data);
    auto asset_or = ResolveCatalogArtPayload(drop);
    if (!asset_or.ok()) {
      clipboard_status_ = std::string(asset_or.status().message());
      clipboard_status_is_error_ = true;
    } else {
      ApplyCatalogArtDropAtCursor(*asset_or, drop);
    }
    return true;
  } else if (gui::GfxSubsetDragPayload subset_drop;
             gui::AcceptGfxSubsetDrop(&subset_drop)) {
    ApplyGfxSubsetDropAtCursor(subset_drop);
    return true;
  }
  return false;
}

void PixelEditorPanel::AcceptCanvasExternalDrops() {
  if (!ImGui::BeginDragDropTarget()) {
    return;
  }
  AcceptExternalDropPayloads();
  ImGui::EndDragDropTarget();
}

void PixelEditorPanel::DrawSymmetryGuide(int sheet_w, int sheet_h) {
  const auto bounds = ComputePixelSymmetryBounds(
      cursor_x_, cursor_y_, state_->symmetry_scope, state_->selection.is_active,
      state_->selection.x, state_->selection.y, state_->selection.width,
      state_->selection.height, sheet_w, sheet_h);
  DrawPixelSymmetryAxisGuide(ActiveCanvas().draw_list(),
                             ActiveCanvas().zero_point(), ActiveZoom(),
                             state_->symmetry_mode, bounds);
}

void PixelEditorPanel::SyncAnnotationTarget() {
  const gfx::Bitmap& sheet = DisplaySheet();
  const bool usable = sheet.is_active() && sheet.width() > 0 &&
                      sheet.height() > 0 &&
                      state_->current_sheet_id <= core::kAnnotationMaxSheetId;
  annotation_tool_.Sync(
      usable && project_provider_ ? project_provider_() : nullptr,
      {core::AnnotationTargetKind::kSheet,
       static_cast<int>(state_->current_sheet_id)},
      usable ? sheet.width() : 0, usable ? sheet.height() : 0);
}

void PixelEditorPanel::DrawAnnotationControls() {
  SyncAnnotationTarget();
  const bool was_active = annotation_tool_.active();
  annotation_tool_.DrawControls(/*interactive=*/!HasActiveStroke());
  if (!was_active && annotation_tool_.active()) {
    // Entering the tool ends the pixel gesture: its pointer now belongs to
    // the annotation.
    FinishGesture();
  }
}

bool PixelEditorPanel::DrawAnnotationLayer(float canvas_width,
                                           float canvas_height,
                                           bool canvas_hovered) {
  AnnotationCanvasFrame frame;
  frame.draw_list = ActiveCanvas().draw_list();
  // Clip to the visible canvas area, not the sheet: a label beside a mark at
  // the sheet edge stays readable.
  const ImVec2 window_pos = ImGui::GetWindowPos();
  const ImVec2 window_size = ImGui::GetWindowSize();
  frame.clip_min = window_pos;
  frame.clip_max =
      ImVec2(window_pos.x + window_size.x, window_pos.y + window_size.y);
  frame.origin = ActiveCanvas().zero_point();
  frame.pixels_per_unit = ActiveZoom();
  frame.hovered = canvas_hovered;
  frame.shortcut_focus =
      canvas_hovered ||
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  (void)canvas_width;
  (void)canvas_height;
  return annotation_tool_.DrawCanvas(frame, /*interactive=*/true);
}

void PixelEditorPanel::DrawCanvas() {
  // Prune any open scratch tabs whose assets were deleted.
  if (scratch_view_) {
    for (auto it = state_->open_scratch_assets.begin();
         it != state_->open_scratch_assets.end();) {
      if (scratch_view_->AssetById(*it) == nullptr) {
        if (state_->active_scratch_asset_id == *it)
          state_->active_scratch_asset_id.reset();
        it = state_->open_scratch_assets.erase(it);
      } else {
        ++it;
      }
    }
  } else {
    state_->open_scratch_assets.clear();
    state_->active_scratch_asset_id.reset();
  }

  // Show the sheet the browser has selected rather than an empty editor.
  if (state_->open_sheets.empty() && state_->open_scratch_assets.empty() &&
      gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id].is_active()) {
    state_->open_sheets.insert(state_->current_sheet_id);
  }
  if (state_->open_sheets.empty() && state_->open_scratch_assets.empty()) {
    ImGui::TextDisabled(tr(
        "No sheet selected. Select a sheet from the browser or click + New."));
    return;
  }

  // Tab bar for open ROM sheets and 2/3/4bpp Scratch / Custom Manifest assets.
  if (gui::BeginThemedTabBar("##SheetTabs",
                             ImGuiTabBarFlags_AutoSelectNewTabs |
                                 ImGuiTabBarFlags_Reorderable |
                                 ImGuiTabBarFlags_TabListPopupButton)) {
    std::vector<uint16_t> sheets_to_close;
    std::vector<uint64_t> scratch_to_close;

    for (uint16_t sheet_id : state_->open_sheets) {
      bool open = true;
      std::string tab_label = absl::StrFormat("%02X", sheet_id);
      if (state_->modified_sheets.count(sheet_id) > 0) {
        tab_label += "*";
      }

      const bool requested = state_->requested_sheet_tab == sheet_id;
      const bool selected =
          ImGui::BeginTabItem(tab_label.c_str(), &open,
                              requested ? ImGuiTabItemFlags_SetSelected : 0);
      if (ImGui::BeginPopupContextItem()) {
        const bool is_popped =
            std::find(popped_out_sheets_.begin(), popped_out_sheets_.end(),
                      sheet_id) != popped_out_sheets_.end();
        if (!is_popped) {
          if (ImGui::MenuItem(ICON_MD_OPEN_IN_NEW " Pop Out Canvas")) {
            state_->active_scratch_asset_id.reset();
            state_->current_sheet_id = sheet_id;
            PopOutActiveCanvas();
          }
        } else {
          if (ImGui::MenuItem(ICON_MD_TAB " Dock Back")) {
            ClosePoppedOutCanvas(sheet_id);
          }
        }
        if (ImGui::MenuItem(ICON_MD_CLOSE " Close Tab")) {
          open = false;
        }
        ImGui::EndPopup();
      }
      if (selected) {
        const bool sheet_changed = state_->current_sheet_id != sheet_id ||
                                   state_->active_scratch_asset_id.has_value();
        if (sheet_changed) {
          FinishGesture();
        }
        state_->active_scratch_asset_id.reset();
        state_->current_sheet_id = sheet_id;
        if (requested) {
          state_->requested_sheet_tab.reset();
        }
        if (sheet_changed && state_->on_sheet_selected) {
          state_->on_sheet_selected(sheet_id);
        }

        const bool is_popped =
            std::find(popped_out_sheets_.begin(), popped_out_sheets_.end(),
                      sheet_id) != popped_out_sheets_.end();
        if (is_popped) {
          ImGui::TextDisabled(
              "Sheet $%02X is open in a floating canvas window.", sheet_id);
          if (ImGui::Button(ICON_MD_OPEN_IN_NEW " Focus Floating Canvas")) {
            focus_popout_key_ = absl::StrFormat("sheet_%02X", sheet_id);
          }
          ImGui::SameLine();
          if (ImGui::Button(ICON_MD_TAB " Dock Back Here")) {
            ClosePoppedOutCanvas(sheet_id);
          }
        } else {
          auto& sheet = DisplaySheet();
          if (!sheet.is_active()) {
            ImGui::TextDisabled(tr("Sheet %02X is not active"), sheet_id);
            ImGui::EndTabItem();
            continue;
          }
          DrawActiveCanvasSurface(sheet);
        }
        ImGui::EndTabItem();
      }

      if (!open) {
        sheets_to_close.push_back(sheet_id);
      }
    }

    if (scratch_view_) {
      for (uint64_t asset_id : state_->open_scratch_assets) {
        const auto* asset = scratch_view_->AssetById(asset_id);
        if (!asset)
          continue;
        bool open = true;
        std::string short_name = asset->name;
        if (short_name.size() > 24) {
          short_name.resize(21);
          short_name += "...";
        }
        std::string tab_label = absl::StrFormat(
            "[%dbpp] %s%s###ScratchTab_%llu", asset->bpp, short_name,
            scratch_view_->IsAssetDirty(asset_id) ? "*" : "",
            static_cast<unsigned long long>(asset_id));
        const bool requested = state_->requested_scratch_tab == asset_id;
        const bool selected =
            ImGui::BeginTabItem(tab_label.c_str(), &open,
                                requested ? ImGuiTabItemFlags_SetSelected : 0);
        if (ImGui::BeginPopupContextItem()) {
          const bool is_popped =
              std::find(popped_out_scratch_assets_.begin(),
                        popped_out_scratch_assets_.end(),
                        asset_id) != popped_out_scratch_assets_.end();
          if (!is_popped) {
            if (ImGui::MenuItem(ICON_MD_OPEN_IN_NEW " Pop Out Canvas")) {
              state_->active_scratch_asset_id = asset_id;
              scratch_view_->SelectAsset(asset_id);
              PopOutActiveCanvas();
            }
          } else {
            if (ImGui::MenuItem(ICON_MD_TAB " Dock Back")) {
              ClosePoppedOutScratchCanvas(asset_id);
            }
          }
          if (ImGui::MenuItem(ICON_MD_CLOSE " Close Tab")) {
            open = false;
          }
          ImGui::EndPopup();
        }
        if (selected) {
          if (state_->active_scratch_asset_id != asset_id) {
            FinishGesture();
            state_->active_scratch_asset_id = asset_id;
            scratch_view_->SelectAsset(asset_id);
            if (!IsColorAllowed(state_->current_color_index)) {
              for (int i = 1; i < ActiveMaxColors(); ++i) {
                if (IsColorAllowed(i)) {
                  state_->current_color_index = static_cast<uint8_t>(i);
                  break;
                }
              }
            }
          }
          if (requested) {
            state_->requested_scratch_tab.reset();
          }
          const bool is_popped =
              std::find(popped_out_scratch_assets_.begin(),
                        popped_out_scratch_assets_.end(),
                        asset_id) != popped_out_scratch_assets_.end();
          if (is_popped) {
            ImGui::TextDisabled(
                "%s (%dbpp) is open in a floating canvas window.",
                asset->name.c_str(), asset->bpp);
            if (ImGui::Button(ICON_MD_OPEN_IN_NEW " Focus Floating Canvas")) {
              focus_popout_key_ = absl::StrFormat(
                  "scratch_%llu", static_cast<unsigned long long>(asset_id));
            }
            ImGui::SameLine();
            if (ImGui::Button(ICON_MD_TAB " Dock Back Here")) {
              ClosePoppedOutScratchCanvas(asset_id);
            }
          } else {
            auto& sheet = DisplaySheet();
            if (sheet.is_active()) {
              DrawActiveCanvasSurface(sheet);
            }
          }
          ImGui::EndTabItem();
        }
        if (!open) {
          scratch_to_close.push_back(asset_id);
        }
      }
    }

    for (uint16_t sheet_id : sheets_to_close) {
      state_->CloseSheet(sheet_id);
    }
    for (uint64_t asset_id : scratch_to_close) {
      state_->CloseScratchAssetInPixelEditor(asset_id);
    }

    gui::EndThemedTabBar();
  }
}

void PixelEditorPanel::DrawTransparencyGrid(float canvas_width,
                                            float canvas_height) {
  DrawPixelTransparencyGrid(ActiveCanvas().draw_list(),
                            ActiveCanvas().zero_point(), canvas_width,
                            canvas_height);
}

void PixelEditorPanel::DrawCursorCrosshair() {
  DrawPixelCursorCrosshair(ActiveCanvas().draw_list(),
                           ActiveCanvas().zero_point(),
                           ActiveCanvas().canvas_size(),
                           PixelToScreen(cursor_x_, cursor_y_), ActiveZoom());
}

void PixelEditorPanel::DrawBrushPreview() {
  const int w = ActiveCanvasWidth();
  const int h = ActiveCanvasHeight();
  const auto bounds = ComputePixelSymmetryBounds(
      cursor_x_, cursor_y_, state_->symmetry_scope, state_->selection.is_active,
      state_->selection.x, state_->selection.y, state_->selection.width,
      state_->selection.height, w, h);
  DrawPixelBrushAndSymmetryPreview(
      ActiveCanvas().draw_list(), ActiveCanvas().zero_point(), ActiveZoom(),
      cursor_x_, cursor_y_, w, h, state_->current_tool, state_->brush_size,
      state_->symmetry_mode, bounds);
}

bool PixelEditorPanel::ShouldShowHoverDetails() const {
  const bool enabled =
      show_pixel_tooltip_ && (!state_ || state_->show_pixel_info_tooltip);
  return gui::TileSelectorWidget::ShouldShowHoverTooltip(enabled,
                                                         ImGui::GetIO().KeyAlt);
}

void PixelEditorPanel::DrawPixelInfoTooltip(const gfx::Bitmap& sheet) {
  if (cursor_x_ < 0 || cursor_x_ >= sheet.width() || cursor_y_ < 0 ||
      cursor_y_ >= sheet.height()) {
    return;
  }

  uint8_t color_index = sheet.GetPixel(cursor_x_, cursor_y_);
  const auto& palette = DisplayPalette();

  ImGui::BeginTooltip();
  {
    gui::ScopedTabularFont tabular_tip;
    ImGui::Text(tr("Pos: %d, %d"), cursor_x_, cursor_y_);
    ImGui::Text(tr("Tile: %d, %d"), cursor_x_ / 8, cursor_y_ / 8);
    ImGui::Text(tr("Index: %d"), color_index);
    if (color_index < palette.size()) {
      ImGui::Text(tr("SNES: $%04X"), palette[color_index].snes());
    }
  }
  if (color_index < palette.size()) {
    ImVec4 color = gui::ConvertSnesColorToImVec4(palette[color_index]);
    color.w = 1.0f;
    ImGui::ColorButton("##ColorPreview", color, ImGuiColorEditFlags_NoTooltip,
                       ImVec2(24, 24));
    if (color_index == 0) {
      ImGui::SameLine();
      ImGui::TextDisabled(tr("(Transparent)"));
    }
  }
  ImGui::EndTooltip();
}

void PixelEditorPanel::DrawTileHighlight(const gfx::Bitmap& sheet) {
  DrawPixelTileHighlight(ActiveCanvas().draw_list(),
                         ActiveCanvas().zero_point(), ActiveZoom(), sheet,
                         &state_->tile_highlight, state_->current_sheet_id,
                         ImGui::GetTime(), gui::GetAnimator().reduced_motion(),
                         ShouldShowHoverDetails());
}

void PixelEditorPanel::DrawColorPicker() {
  if (const auto* scratch = ActiveScratchAsset()) {
    gui::StyleVarGuard spacing_guard(
        ImGuiStyleVar_ItemSpacing, ImVec2(3, ImGui::GetStyle().ItemSpacing.y));
    const int max_colors = 1 << scratch->bpp;
    const auto* binding =
        scratch_view_ ? scratch_view_->BindingFor(scratch->id) : nullptr;
    const uint16_t depth_mask = core::CustomGfxFullIndexMask(scratch->bpp);

    const auto* src = state_->SourceTarget();
    const bool is_4bpp_preview =
        (src != nullptr && src->is_4bpp_preview) ||
        (scratch_view_ != nullptr &&
         scratch_view_->IsPreviewBridgeAsset(scratch->id));
    const char* fmt_badge =
        is_4bpp_preview     ? "[4BPP · 0-15 · Project Preview]"
        : scratch->bpp == 4 ? "[4BPP · 0–15 · Full 16-Color]"
        : scratch->bpp == 3 ? "[3BPP · 0–7 · Low Half (0–7)]"
                            : "[2BPP · 0–3 · 4-Color]";
    ImGui::TextColored(
        scratch->bpp == 4 ? gui::GetInfoColor() : gui::GetWarningColor(), "%s",
        fmt_badge);
    if (binding && (binding->allowed_index_mask & depth_mask) != depth_mask) {
      ImGui::SameLine();
      const std::string allowed_summary = core::FormatAllowedIndexSummary(
          binding->allowed_index_mask, scratch->bpp);
      ImGui::TextColored(gui::GetWarningColor(), ICON_MD_LOCK " Allowed: %s",
                         allowed_summary.c_str());
    }

    const float swatch_size = ImGui::GetFrameHeight();
    const float row_right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const int shown_swatches = scratch->bpp <= 3 ? 16 : max_colors;
    for (int i = 0; i < shown_swatches; ++i) {
      if (i > 0 &&
          !(scratch->bpp == 3 && i == 8 &&
            ImGui::GetItemRectMax().x + 3.0f + swatch_size > row_right) &&
          ImGui::GetItemRectMax().x + 3.0f + swatch_size <= row_right) {
        ImGui::SameLine();
      }
      const bool locked_upper = (i >= max_colors);
      const bool allowed = !locked_upper && IsColorAllowed(i);
      const uint16_t c = scratch->palette[i];
      const float r = static_cast<float>(c & 31) / 31.0f;
      const float g = static_cast<float>((c >> 5) & 31) / 31.0f;
      const float b = static_cast<float>((c >> 10) & 31) / 31.0f;
      const ImVec4 swatch_col(r, g, b, allowed ? 1.0f : 0.30f);

      gui::IdScope swatch_scope(i);
      const ImVec2 pos = ImGui::GetCursorScreenPos();
      const bool clicked = ImGui::InvisibleButton(
          "##ScratchColorSwatch", ImVec2(swatch_size, swatch_size));
      gui::AutoRegisterLastItem("color",
                                absl::StrFormat("Palette index %d", i));
      auto* dl = ImGui::GetWindowDrawList();
      const ImVec2 end(pos.x + swatch_size, pos.y + swatch_size);
      dl->AddRectFilled(pos, end, ImGui::ColorConvertFloat4ToU32(swatch_col),
                        2.0f);
      if (!allowed) {
        dl->AddLine(pos, end, ImGui::GetColorU32(gui::GetErrorVec4()), 2.0f);
        dl->AddRect(pos, end, ImGui::GetColorU32(gui::GetErrorVec4()), 2.0f);
      } else if (state_->current_color_index == i) {
        dl->AddRect(ImVec2(pos.x - 1, pos.y - 1), ImVec2(end.x + 1, end.y + 1),
                    ImGui::GetColorU32(gui::GetSelectedColor()), 2.0f, 2.0f);
      } else if (state_->secondary_color_index == i) {
        dl->AddRect(ImVec2(pos.x - 1, pos.y - 1), ImVec2(end.x + 1, end.y + 1),
                    ImGui::GetColorU32(gui::GetInfoColor()), 2.0f, 1.5f);
      } else {
        dl->AddRect(pos, end, ImGui::GetColorU32(ImGuiCol_Border), 2.0f, 1.0f);
      }
      const std::string idx_text = absl::StrFormat("%X", i);
      const ImVec2 tsz = ImGui::CalcTextSize(idx_text.c_str());
      dl->AddText(ImVec2(pos.x + (swatch_size - tsz.x) * 0.5f,
                         pos.y + (swatch_size - tsz.y) * 0.5f),
                  ImGui::GetColorU32(ContrastTextForFill(swatch_col)),
                  idx_text.c_str());
      if (clicked && allowed) {
        state_->current_color_index = static_cast<uint8_t>(i);
      }
      if (allowed && ImGui::IsItemHovered() &&
          ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        state_->secondary_color_index = static_cast<uint8_t>(i);
      }
      if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
        {
          gui::ScopedTabularFont tabular_swatch;
          ImGui::Text(tr("Index: %d (0x%X)"), i, i);
          ImGui::Text(tr("SNES: $%04X"), c);
        }
        if (i == 0)
          ImGui::TextDisabled(tr("(Transparent)"));
        if (allowed) {
          ImGui::TextDisabled(
              "%s",
              tr("Left-click: primary · Right-click: secondary (X swap)"));
        }
        if (locked_upper) {
          ImGui::TextColored(gui::GetWarningColor(),
                             "Locked in 3BPP (hardware 3bpp stores 0–7)");
        } else if (!allowed) {
          ImGui::TextColored(gui::GetErrorColor(),
                             "Locked by custom sheet palette guardrail");
        }
        ImGui::EndTooltip();
      }
    }
    return;
  }

  {
    gui::StyleVarGuard spacing_guard(
        ImGuiStyleVar_ItemSpacing, ImVec2(4, ImGui::GetStyle().ItemSpacing.y));
    const float right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    ImGui::BeginGroup();
    DrawPaletteRowPicker();
    ImGui::EndGroup();
    const float swatch_size = ImGui::GetFrameHeight();
    const float swatch_width =
        9 * swatch_size + 9 * ImGui::GetStyle().ItemSpacing.x;
    if (ImGui::GetItemRectMax().x + swatch_width +
            ImGui::GetStyle().ItemSpacing.x <=
        right) {
      ImGui::SameLine();
    }
    ImGui::BeginGroup();
    if (state_->open_sheets.empty()) {
      ImGui::TextDisabled(tr("No sheet"));
      ImGui::EndGroup();
      return;
    }

    const auto& palette = DisplayPalette();
    bool high_half = false;
    if (const auto* preview_sel =
            state_->PreviewPalette(state_->current_sheet_id);
        preview_sel != nullptr && preview_sel->half_offset >= 8) {
      high_half = true;
    } else if (const auto* src = state_->SourceTarget();
               src != nullptr && src->writable_palette.has_value() &&
               src->writable_palette->half_offset >= 8) {
      high_half = true;
    }

    // Selection is an index, not a cached RGB value. Resolve it again when the
    // sheet, palette row, or source context changes. Index zero stays
    // transparent.
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    const ImVec4 locked_bg =
        gui::ConvertColorToImVec4(theme.surface.WithAlpha(0.28f));
    const ImU32 locked_x = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.error.WithAlpha(0.86f)));
    const ImU32 locked_border = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.error.WithAlpha(0.70f)));
    const auto display_color = [&palette, &locked_bg](int index) {
      if (index < 0 || index >= static_cast<int>(palette.size())) {
        return locked_bg;
      }
      ImVec4 color = gui::ConvertSnesColorToImVec4(palette[index]);
      color.w = index == 0 ? 0.0f : 1.0f;
      return color;
    };
    constexpr auto kSwatchFlags =
        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder;

    // 3BPP ROM sheets store indices 0..7; render them on one compact row with
    // clear lock indicators when fewer colors are mapped.
    auto* dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < 8; i++) {
      if (i > 0) {
        ImGui::SameLine();
      }
      const bool locked = (i >= static_cast<int>(palette.size()));
      std::string id = absl::StrFormat("##Color%d", i);
      const ImVec2 pos = ImGui::GetCursorScreenPos();
      const ImVec2 end(pos.x + swatch_size, pos.y + swatch_size);
      const ImVec4 sw_col = locked ? locked_bg : display_color(i);
      const bool clicked = ImGui::ColorButton(id.c_str(), sw_col, kSwatchFlags,
                                              ImVec2(swatch_size, swatch_size));
      if (!locked && clicked) {
        state_->current_color_index = static_cast<uint8_t>(i);
      }
      if (!locked && ImGui::IsItemHovered() &&
          ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        state_->secondary_color_index = static_cast<uint8_t>(i);
      }
      gui::AutoRegisterLastItem("color",
                                absl::StrFormat("Palette index %d", i));

      if (locked) {
        dl->AddLine(pos, end, locked_x, 1.5f);
        dl->AddRect(pos, end, locked_border, ImGui::GetStyle().FrameRounding);
      } else if (state_->current_color_index == i) {
        dl->AddRect(ImVec2(pos.x - 1, pos.y - 1), ImVec2(end.x + 1, end.y + 1),
                    ImGui::GetColorU32(gui::GetSelectedColor()),
                    ImGui::GetStyle().FrameRounding, 1.5f);
      } else if (state_->secondary_color_index == i) {
        dl->AddRect(ImVec2(pos.x - 1, pos.y - 1), ImVec2(end.x + 1, end.y + 1),
                    ImGui::GetColorU32(gui::GetInfoColor()),
                    ImGui::GetStyle().FrameRounding, 1.5f);
      }

      if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
        if (locked) {
          gui::ScopedTabularFont tabular_locked;
          ImGui::Text(tr("Index: %d (unavailable)"), i);
          ImGui::TextDisabled("%s",
                              tr("3BPP ROM sheets store indices 0–7; "
                                 "half-offset selects 8–15 at render time."));
        } else {
          gui::ScopedTabularFont tabular_swatch;
          ImGui::Text(tr("Index: %d (3BPP %s)"), i,
                      high_half ? tr("Hi 8–15") : tr("Lo 0–7"));
          ImGui::Text(tr("SNES: $%04X"), palette[i].snes());
          ImGui::Text(tr("RGB: %d, %d, %d"),
                      static_cast<int>(palette[i].rgb().x),
                      static_cast<int>(palette[i].rgb().y),
                      static_cast<int>(palette[i].rgb().z));
          if (i == 0) {
            ImGui::Text(tr("(Transparent)"));
          }
        }
        ImGui::EndTooltip();
      }
    }

    // Keep the foreground swatch adjacent to the indexed colors.
    ImGui::SameLine(0, ImGui::GetStyle().ItemSpacing.x * 2);
    const int index = state_->current_color_index;
    if (index >= 8 || index >= static_cast<int>(palette.size())) {
      ImGui::TextDisabled("?");
      HOVER_HINT("Selected palette index is unavailable");
      ImGui::EndGroup();
      return;
    }
    if (ImGui::ColorButton("##CurrentColor", display_color(index), kSwatchFlags,
                           ImVec2(swatch_size, swatch_size))) {
      SwapForegroundSecondaryColor();
    }
    gui::AutoRegisterLastItem("color", "Current color");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Primary color: %d%s (Click or press X to swap)"),
                        index, index == 0 ? tr(" (transparent)") : "");
    }
    const int sec_index = state_->secondary_color_index < palette.size()
                              ? state_->secondary_color_index
                              : 0;
    ImGui::SameLine(0, 3.0f);
    const float sec_size = std::max(10.0f, swatch_size * 0.78f);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                         (swatch_size - sec_size) * 0.5f);
    if (ImGui::ColorButton("##SecondaryColor", display_color(sec_index),
                           kSwatchFlags, ImVec2(sec_size, sec_size))) {
      SwapForegroundSecondaryColor();
    }
    gui::AutoRegisterLastItem("color", "Secondary color");
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Secondary color: %d%s (Right-click swatch to set, click or X to "
             "swap)"),
          sec_index, sec_index == 0 ? tr(" (transparent)") : "");
    }
    ImGui::EndGroup();
  }
  palette_reorder_.Draw(*state_, apply_palette_reorder_, HasActiveStroke());
}

void PixelEditorPanel::DrawIndexSwapControls() {
  const bool show_swap = ImGui::CollapsingHeader(tr("Swap color IDs"));
  gui::AutoRegisterLastItem("header", "Swap color IDs");
  if (!show_swap)
    return;
  DrawIndexSwapBody();
}

void PixelEditorPanel::DrawIndexSwapBody() {
  ImGui::TextWrapped("%s",
                     tr("Swap matching pixels across the selection. "
                        "Palette colors stay fixed; ID 0 stays transparent."));
  ImGui::Combo(tr("Swap scope"), &swap_scope_,
               "Selected pixels\0Object source tiles\0");
  gui::AutoRegisterLastItem("combo", "Swap scope");
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
  ImGui::InputInt(tr("From ID"), &swap_from_id_, 0, 0);
  gui::AutoRegisterLastItem("input", "Swap from color ID");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
  ImGui::InputInt(tr("To ID"), &swap_to_id_, 0, 0);
  gui::AutoRegisterLastItem("input", "Swap to color ID");
  swap_from_id_ = std::clamp(swap_from_id_, 1, 7);
  swap_to_id_ = std::clamp(swap_to_id_, 1, 7);
  const bool has_selection = state_->selection.is_active &&
                             state_->selection.width > 0 &&
                             state_->selection.height > 0;
  const bool has_source =
      state_->source_context && !state_->source_context->targets.empty();
  const bool ready = undo_manager_ && !state_->selection.is_floating &&
                     !HasActiveStroke() && swap_from_id_ != swap_to_id_ &&
                     (swap_scope_ == 0 ? has_selection : has_source);
  {
    gui::DisabledScope swap_disabled(!ready);
    if (ImGui::Button(tr("Swap selected color IDs"))) {
      std::vector<PixelIndexTarget> targets;
      absl::Status status;
      if (swap_scope_ == 0) {
        const auto& selection = state_->selection;
        auto selected = MakePixelIndexRectangleSelection(
            state_->current_sheet_id, selection.x, selection.y, selection.width,
            selection.height);
        if (selected.ok())
          targets = std::move(*selected);
        else
          status = selected.status();
      } else {
        for (const auto& target : state_->source_context->targets) {
          targets.push_back({target.sheet_id, target.tile_index});
        }
      }
      if (status.ok()) {
        PixelIndexPermutation permutation{0, 1, 2, 3, 4, 5, 6, 7};
        std::swap(permutation[swap_from_id_], permutation[swap_to_id_]);
        status = ApplyPixelIndexPermutation(*state_, *undo_manager_, targets,
                                            permutation);
      }
      index_swap_status_ =
          status.ok() ? tr("Color IDs swapped. Undo restores the pixels.")
                      : std::string(status.message());
    }
    gui::AutoRegisterLastItem("button", "Swap selected color IDs");
  }
  ImGui::TextWrapped("%s", tr("These are shared sheet pixels. Other objects "
                              "using the same tiles also use the edited art."));
  if (!index_swap_status_.empty())
    ImGui::TextWrapped("%s", index_swap_status_.c_str());
}

void PixelEditorPanel::DrawMiniMap() {
  if (state_->open_sheets.empty()) {
    ImGui::TextDisabled(tr("No sheet"));
    return;
  }

  auto& sheet = DisplaySheet();
  if (!sheet.texture())
    return;

  // Draw mini version of the sheet
  float mini_scale = 0.5f;
  float mini_width = sheet.width() * mini_scale;
  float mini_height = sheet.height() * mini_scale;

  ImVec2 pos = ImGui::GetCursorScreenPos();

  ImGui::GetWindowDrawList()->AddImage(
      (ImTextureID)(intptr_t)sheet.texture(), pos,
      ImVec2(pos.x + mini_width, pos.y + mini_height), ImVec2(0, 0),
      ImVec2(1, 1), IM_COL32_WHITE);

  // Draw viewport rectangle
  // TODO: Calculate actual viewport bounds based on scroll position

  ImGui::Dummy(ImVec2(mini_width, mini_height));
}

void PixelEditorPanel::DrawStatusBar() {
  ImGui::Separator();
  const float status_h = ImGui::GetFrameHeight();

  std::string status;
  if (const auto* scratch = ActiveScratchAsset()) {
    status = absl::StrFormat("%s | %dbpp %s | %s %X", state_->GetToolName(),
                             scratch->bpp, scratch->name, tr("Color"),
                             state_->current_color_index);
  } else {
    status = absl::StrFormat("%s | %02X | %s %d", state_->GetToolName(),
                             state_->current_sheet_id, tr("Color"),
                             state_->current_color_index);
  }
  if (state_->symmetry_mode != PixelSymmetryMode::kNone) {
    const char* sym_lbl =
        state_->symmetry_mode == PixelSymmetryMode::kMirrorX   ? "Mirror X"
        : state_->symmetry_mode == PixelSymmetryMode::kMirrorY ? "Mirror Y"
                                                               : "Mirror 4-Way";
    absl::StrAppendFormat(&status, " | %s", sym_lbl);
  }
  if (cursor_in_canvas_) {
    absl::StrAppendFormat(&status, " | %d,%d | %s %d", cursor_x_, cursor_y_,
                          tr("Tile"), cursor_y_ / 8 * 16 + cursor_x_ / 8);
  }
  if (!IsEditingScratch()) {
    if (state_->tile_highlight.active &&
        state_->tile_highlight.sheet_id == state_->current_sheet_id) {
      absl::StrAppendFormat(&status, " | %s %d", tr("Focus"),
                            state_->tile_highlight.tile_index);
    }
    if (state_->game_data && state_->game_data->gfx_sheet_source) {
      const auto& src_sheets = state_->game_data->gfx_sheet_source->sheets();
      if (auto it = src_sheets.find(state_->current_sheet_id);
          it != src_sheets.end()) {
        const std::string name =
            std::filesystem::path(it->second.path).filename().string();
        absl::StrAppendFormat(&status, " | %s: %s", tr("Source"),
                              name.empty() ? it->second.path : name);
      } else {
        absl::StrAppendFormat(&status, " | %s", tr("ROM"));
      }
    }
    if (state_->modified_sheets.contains(state_->current_sheet_id)) {
      status += tr(" | Modified");
    }
  } else if (scratch_view_ && state_->active_scratch_asset_id.has_value()) {
    if (const auto* src = state_->SourceTarget(); src != nullptr) {
      absl::StrAppend(&status, " | ", src->FormatBadge());
    }
    if (scratch_view_->IsAssetDirty(*state_->active_scratch_asset_id)) {
      status += tr(" | Modified");
    }
  }
  if (!history_error_.empty())
    status += " | " + history_error_;
  // Long cursor/source metadata must not push view controls off a small panel.
  ImGui::BeginChild(
      "##PixelStatus", ImVec2(0, status_h), ImGuiChildFlags_None,
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::AlignTextToFramePadding();
  {
    gui::ScopedTabularFont tabular_status;
    ImGui::TextUnformatted(status.c_str());
  }
  if (ImGui::IsWindowHovered()) {
    gui::ScopedTabularFont tabular_status_tip;
    ImGui::SetTooltip("%s", status.c_str());
  }
  ImGui::EndChild();
}

void PixelEditorPanel::HandleCanvasInput() {
  if (!ImGui::IsItemHovered()) {
    if (rendering_popout_key_ == active_stroke_popout_key_) {
      cursor_in_canvas_ = false;
    }
    return;
  }

  cursor_in_canvas_ = true;
  ImVec2 mouse_pos = ImGui::GetMousePos();
  ImVec2 pixel_pos = ScreenToPixel(mouse_pos);

  cursor_x_ = static_cast<int>(pixel_pos.x);
  cursor_y_ = static_cast<int>(pixel_pos.y);

  const int canvas_w = ActiveCanvasWidth();
  const int canvas_h = ActiveCanvasHeight();

  // Clamp to sheet bounds
  cursor_x_ = std::clamp(cursor_x_, 0, canvas_w - 1);
  cursor_y_ = std::clamp(cursor_y_, 0, canvas_h - 1);

  if (ImGui::GetDragDropPayload() || HandlePanInput() ||
      HandleFloatingPasteInput()) {
    return;
  }

  // Right-Click cancels an active drag/stroke cleanly; otherwise Shift+Right
  // opens the canvas context menu and plain Right-Click acts as an eyedropper.
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    if (is_drawing_ && !ImGui::GetIO().KeyShift) {
      CancelActiveStroke();
    } else if (ImGui::GetIO().KeyShift) {
      ImGui::OpenPopup("##PixelCanvasContextMenu");
    } else {
      ApplyEyedropper(cursor_x_, cursor_y_);
    }
    return;
  }

  // Mouse button handling
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    active_stroke_popout_key_ = rendering_popout_key_;
    is_drawing_ = true;
    gesture_tool_ = state_->current_tool;
    tool_start_pixel_ =
        ImVec2(static_cast<float>(cursor_x_), static_cast<float>(cursor_y_));
    last_mouse_pixel_ = tool_start_pixel_;

    // Pixel writes until mouse-up form one stroke (one undo step).
    BeginStroke();

    // Handle tools that need start position
    switch (state_->current_tool) {
      case PixelTool::kStamp:
        PaintDonorStamp(cursor_x_, cursor_y_);
        break;
      case PixelTool::kPencil:
        ApplyPencil(cursor_x_, cursor_y_);
        break;
      case PixelTool::kBrush:
        ApplyBrush(cursor_x_, cursor_y_);
        break;
      case PixelTool::kEraser:
        ApplyEraser(cursor_x_, cursor_y_);
        break;
      case PixelTool::kFill:
        ApplyFill(cursor_x_, cursor_y_);
        break;
      case PixelTool::kEyedropper:
        ApplyEyedropper(cursor_x_, cursor_y_);
        break;
      case PixelTool::kSelect:
        BeginSelection(cursor_x_, cursor_y_);
        break;
      case PixelTool::kLine:
      case PixelTool::kRectangle:
        show_tool_preview_ = true;
        break;
      default:
        break;
    }
  }

  if (ImGui::IsMouseDragging(ImGuiMouseButton_Left) && is_drawing_) {
    preview_end_ =
        ImVec2(static_cast<float>(cursor_x_), static_cast<float>(cursor_y_));

    switch (state_->current_tool) {
      case PixelTool::kStamp:
        PaintDonorStamp(cursor_x_, cursor_y_);
        break;
      case PixelTool::kPencil:
        ApplyPencil(cursor_x_, cursor_y_);
        break;
      case PixelTool::kBrush:
        ApplyBrush(cursor_x_, cursor_y_);
        break;
      case PixelTool::kEraser:
        ApplyEraser(cursor_x_, cursor_y_);
        break;
      case PixelTool::kEyedropper:
        ApplyEyedropper(cursor_x_, cursor_y_);
        break;
      case PixelTool::kSelect:
        UpdateSelection(cursor_x_, cursor_y_);
        break;
      default:
        break;
    }

    last_mouse_pixel_ =
        ImVec2(static_cast<float>(cursor_x_), static_cast<float>(cursor_y_));
  }

  if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && is_drawing_)
    FinishGesture();
}

bool PixelEditorPanel::ApplyPopoutTarget(const std::string& popout_key) {
  constexpr absl::string_view kSheetPrefix = "sheet_";
  constexpr absl::string_view kScratchPrefix = "scratch_";
  if (popout_key.starts_with(kSheetPrefix)) {
    uint32_t sheet_id = 0;
    if (!util::ParseHexString(popout_key.substr(kSheetPrefix.size()),
                              &sheet_id)) {
      return false;
    }
    state_->active_scratch_asset_id.reset();
    state_->current_sheet_id = static_cast<uint16_t>(sheet_id);
  } else if (popout_key.starts_with(kScratchPrefix)) {
    uint64_t asset_id = 0;
    if (!absl::SimpleAtoi(popout_key.substr(kScratchPrefix.size()),
                          &asset_id) ||
        scratch_view_ == nullptr ||
        scratch_view_->AssetById(asset_id) == nullptr) {
      return false;
    }
    state_->active_scratch_asset_id = asset_id;
  } else {
    return false;
  }
  if (auto it = popout_canvases_.find(popout_key);
      it != popout_canvases_.end() && it->second != nullptr) {
    active_canvas_ = it->second.get();
  }
  rendering_popout_key_ = popout_key;
  return true;
}

void PixelEditorPanel::FinishReleasedGesture() {
  if (is_drawing_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    // The canvas release path already handles the current endpoint. This is
    // the outside/hidden-panel fallback, so retain the last valid drag point.
    const uint16_t saved_sheet = state_->current_sheet_id;
    const std::optional<uint64_t> saved_scratch =
        state_->active_scratch_asset_id;
    gui::Canvas* saved_canvas = active_canvas_;
    const std::string saved_key = rendering_popout_key_;
    const bool switched = !active_stroke_popout_key_.empty() &&
                          ApplyPopoutTarget(active_stroke_popout_key_);
    cursor_x_ = static_cast<int>(last_mouse_pixel_.x);
    cursor_y_ = static_cast<int>(last_mouse_pixel_.y);
    FinishGesture();
    if (switched) {
      state_->current_sheet_id = saved_sheet;
      state_->active_scratch_asset_id = saved_scratch;
      active_canvas_ = saved_canvas ? saved_canvas : &canvas_;
      rendering_popout_key_ = saved_key;
    }
  }
}

void PixelEditorPanel::FinishGesture() {
  if (!IsEditingScratch() && (is_drawing_ || stroke_) &&
      ActiveSheetStore(*state_) == nullptr)
    return;
  if (is_drawing_) {
    // Use the last point inside the canvas, never the control released over.
    // Explicit sheet navigation calls this before changing the selected sheet.
    switch (gesture_tool_) {
      case PixelTool::kLine:
        DrawLine(static_cast<int>(tool_start_pixel_.x),
                 static_cast<int>(tool_start_pixel_.y), cursor_x_, cursor_y_);
        break;
      case PixelTool::kRectangle:
        DrawRectangle(static_cast<int>(tool_start_pixel_.x),
                      static_cast<int>(tool_start_pixel_.y), cursor_x_,
                      cursor_y_,
                      state_->rect_filled || ImGui::GetIO().KeyShift);
        break;
      case PixelTool::kSelect:
        EndSelection();
        break;
      default:
        break;
    }
  }
  is_drawing_ = false;
  show_tool_preview_ = false;
  active_stroke_popout_key_.clear();
  EndStroke();
}

void PixelEditorPanel::ApplyPencil(int x, int y) {
  if (IsEditingScratch()) {
    WriteSymmetryPixel(x, y, state_->current_color_index);
    return;
  }
  auto* edit = StrokeEdit();
  if (edit == nullptr) {
    return;
  }
  ShowStrokeChanges(WriteSymmetryPixel(x, y, state_->current_color_index));
}

void PixelEditorPanel::ApplyBrush(int x, int y) {
  if (!IsEditingScratch() && StrokeEdit() == nullptr) {
    return;
  }
  int size = state_->brush_size;
  int half = size / 2;
  bool changed = false;
  for (int dy = -half; dy < size - half; dy++) {
    for (int dx = -half; dx < size - half; dx++) {
      changed |=
          WriteSymmetryPixel(x + dx, y + dy, state_->current_color_index);
    }
  }
  ShowStrokeChanges(changed);
}

void PixelEditorPanel::ApplyEraser(int x, int y) {
  if (!IsEditingScratch() && StrokeEdit() == nullptr) {
    return;
  }
  int size = state_->brush_size;
  int half = size / 2;
  bool changed = false;
  for (int dy = -half; dy < size - half; dy++) {
    for (int dx = -half; dx < size - half; dx++) {
      changed |=
          WriteSymmetryPixel(x + dx, y + dy, 0);  // Index 0 = transparent
    }
  }
  ShowStrokeChanges(changed);
}

void PixelEditorPanel::ApplyFill(int x, int y) {
  const int width = ActiveCanvasWidth();
  const int height = ActiveCanvasHeight();
  if (x < 0 || x >= width || y < 0 || y >= height)
    return;
  const auto* scratch = ActiveScratchAsset();
  if (scratch ? !scratch_view_->CanEditPixel(scratch->id, x, y)
              : StrokeEdit() == nullptr)
    return;

  uint8_t target_color = ReadActivePixel(x, y);
  uint8_t fill_color = state_->current_color_index;

  if (target_color == fill_color || !IsColorAllowed(fill_color))
    return;  // Nothing to fill or forbidden color

  // BFS flood fill
  std::queue<std::pair<int, int>> queue;
  std::vector<bool> visited(width * height, false);

  queue.push({x, y});
  visited[y * width + x] = true;

  bool changed = false;
  while (!queue.empty()) {
    auto [cx, cy] = queue.front();
    queue.pop();

    changed |= WriteActivePixel(cx, cy, fill_color);

    // Check 4-connected neighbors
    const int dx[] = {0, 0, -1, 1};
    const int dy[] = {-1, 1, 0, 0};

    for (int i = 0; i < 4; i++) {
      int nx = cx + dx[i];
      int ny = cy + dy[i];

      if (nx >= 0 && nx < width && ny >= 0 && ny < height) {
        int idx = ny * width + nx;
        if (!visited[idx] &&
            (!scratch || scratch_view_->CanEditPixel(scratch->id, nx, ny)) &&
            ReadActivePixel(nx, ny) == target_color) {
          visited[idx] = true;
          queue.push({nx, ny});
        }
      }
    }
  }

  ShowStrokeChanges(changed);
}

void PixelEditorPanel::ApplyEyedropper(int x, int y) {
  const int w = ActiveCanvasWidth();
  const int h = ActiveCanvasHeight();
  if (x >= 0 && x < w && y >= 0 && y < h) {
    const uint8_t picked = ReadActivePixel(x, y);
    if (IsColorAllowed(picked)) {
      state_->current_color_index = picked;
    }
  }
}

void PixelEditorPanel::DrawLine(int x1, int y1, int x2, int y2) {
  if (!IsEditingScratch() && StrokeEdit() == nullptr) {
    return;
  }

  // Bresenham's line algorithm
  int dx = std::abs(x2 - x1);
  int dy = std::abs(y2 - y1);
  int sx = x1 < x2 ? 1 : -1;
  int sy = y1 < y2 ? 1 : -1;
  int err = dx - dy;
  bool changed = false;

  while (true) {
    changed |= WriteSymmetryPixel(x1, y1, state_->current_color_index);

    if (x1 == x2 && y1 == y2)
      break;

    int e2 = 2 * err;
    if (e2 > -dy) {
      err -= dy;
      x1 += sx;
    }
    if (e2 < dx) {
      err += dx;
      y1 += sy;
    }
  }

  ShowStrokeChanges(changed);
}

void PixelEditorPanel::DrawRectangle(int x1, int y1, int x2, int y2,
                                     bool filled) {
  if (!IsEditingScratch() && StrokeEdit() == nullptr) {
    return;
  }

  int min_x = std::min(x1, x2);
  int max_x = std::max(x1, x2);
  int min_y = std::min(y1, y2);
  int max_y = std::max(y1, y2);
  const uint8_t color = state_->current_color_index;
  bool changed = false;

  if (filled) {
    for (int y = min_y; y <= max_y; y++) {
      for (int x = min_x; x <= max_x; x++) {
        changed |= WriteSymmetryPixel(x, y, color);
      }
    }
  } else {
    // Top and bottom edges
    for (int x = min_x; x <= max_x; x++) {
      changed |= WriteSymmetryPixel(x, min_y, color);
      changed |= WriteSymmetryPixel(x, max_y, color);
    }
    // Left and right edges
    for (int y = min_y; y <= max_y; y++) {
      changed |= WriteSymmetryPixel(min_x, y, color);
      changed |= WriteSymmetryPixel(max_x, y, color);
    }
  }

  ShowStrokeChanges(changed);
}

void PixelEditorPanel::BeginSelection(int x, int y) {
  state_->selection.x = x;
  state_->selection.y = y;
  state_->selection.width = 1;
  state_->selection.height = 1;
  state_->selection.is_active = true;
  state_->is_selecting = true;
}

void PixelEditorPanel::UpdateSelection(int x, int y) {
  int start_x = static_cast<int>(tool_start_pixel_.x);
  int start_y = static_cast<int>(tool_start_pixel_.y);

  state_->selection.x = std::min(start_x, x);
  state_->selection.y = std::min(start_y, y);
  state_->selection.width = std::abs(x - start_x) + 1;
  state_->selection.height = std::abs(y - start_y) + 1;
}

void PixelEditorPanel::EndSelection() {
  state_->is_selecting = false;

  // Copy pixel data for the selection
  if (state_->selection.width > 0 && state_->selection.height > 0) {
    const int w = ActiveCanvasWidth();
    const int h = ActiveCanvasHeight();
    state_->selection.pixel_data.resize(state_->selection.width *
                                        state_->selection.height);

    for (int y = 0; y < state_->selection.height; y++) {
      for (int x = 0; x < state_->selection.width; x++) {
        int src_x = state_->selection.x + x;
        int src_y = state_->selection.y + y;
        if (src_x >= 0 && src_x < w && src_y >= 0 && src_y < h) {
          state_->selection.pixel_data[y * state_->selection.width + x] =
              ReadActivePixel(src_x, src_y);
        }
      }
    }

    state_->selection.palette = DisplayPalette();
  }
}

void PixelEditorPanel::CopySelection() {
  // Selection data is already in state_->selection
}

void PixelEditorPanel::PasteSelection(int x, int y) {
  if (state_->selection.pixel_data.empty())
    return;

  BeginStroke();
  if (!IsEditingScratch() && StrokeEdit() == nullptr) {
    return;
  }
  bool changed = false;
  for (int dy = 0; dy < state_->selection.height; dy++) {
    for (int dx = 0; dx < state_->selection.width; dx++) {
      uint8_t pixel =
          state_->selection.pixel_data[dy * state_->selection.width + dx];
      changed |= WriteActivePixel(x + dx, y + dy, pixel);
    }
  }
  ShowStrokeChanges(changed);
  EndStroke();
}

void PixelEditorPanel::FlipSelectionHorizontal() {
  if (state_->selection.pixel_data.empty())
    return;

  std::vector<uint8_t> flipped(state_->selection.pixel_data.size());
  for (int y = 0; y < state_->selection.height; y++) {
    for (int x = 0; x < state_->selection.width; x++) {
      int src_idx = y * state_->selection.width + x;
      int dst_idx =
          y * state_->selection.width + (state_->selection.width - 1 - x);
      flipped[dst_idx] = state_->selection.pixel_data[src_idx];
    }
  }
  state_->selection.pixel_data = std::move(flipped);
}

void PixelEditorPanel::FlipSelectionVertical() {
  if (state_->selection.pixel_data.empty())
    return;

  std::vector<uint8_t> flipped(state_->selection.pixel_data.size());
  for (int y = 0; y < state_->selection.height; y++) {
    for (int x = 0; x < state_->selection.width; x++) {
      int src_idx = y * state_->selection.width + x;
      int dst_idx =
          (state_->selection.height - 1 - y) * state_->selection.width + x;
      flipped[dst_idx] = state_->selection.pixel_data[src_idx];
    }
  }
  state_->selection.pixel_data = std::move(flipped);
}

void PixelEditorPanel::TransformFlipHorizontal() {
  if (state_->selection.is_floating) {
    FlipSelectionHorizontal();
    return;
  }
  int rx = 0, ry = 0, rw = 8, rh = 8;
  if (state_->selection.is_active && state_->selection.width > 0 &&
      state_->selection.height > 0) {
    rx = state_->selection.x;
    ry = state_->selection.y;
    rw = state_->selection.width;
    rh = state_->selection.height;
  } else {
    rx = (std::clamp(cursor_x_, 0, ActiveCanvasWidth() - 1) / 8) * 8;
    ry = (std::clamp(cursor_y_, 0, ActiveCanvasHeight() - 1) / 8) * 8;
  }
  std::vector<uint8_t> src(static_cast<size_t>(rw) * rh, 0);
  for (int y = 0; y < rh; ++y)
    for (int x = 0; x < rw; ++x)
      src[y * rw + x] = ReadActivePixel(rx + x, ry + y);

  BeginStroke();
  if (!IsEditingScratch() && StrokeEdit() == nullptr)
    return;
  bool changed = false;
  for (int y = 0; y < rh; ++y)
    for (int x = 0; x < rw; ++x)
      changed |= WriteActivePixel(rx + (rw - 1 - x), ry + y, src[y * rw + x]);
  ShowStrokeChanges(changed);
  EndStroke();
  if (state_->selection.is_active)
    EndSelection();
}

void PixelEditorPanel::TransformFlipVertical() {
  if (state_->selection.is_floating) {
    FlipSelectionVertical();
    return;
  }
  int rx = 0, ry = 0, rw = 8, rh = 8;
  if (state_->selection.is_active && state_->selection.width > 0 &&
      state_->selection.height > 0) {
    rx = state_->selection.x;
    ry = state_->selection.y;
    rw = state_->selection.width;
    rh = state_->selection.height;
  } else {
    rx = (std::clamp(cursor_x_, 0, ActiveCanvasWidth() - 1) / 8) * 8;
    ry = (std::clamp(cursor_y_, 0, ActiveCanvasHeight() - 1) / 8) * 8;
  }
  std::vector<uint8_t> src(static_cast<size_t>(rw) * rh, 0);
  for (int y = 0; y < rh; ++y)
    for (int x = 0; x < rw; ++x)
      src[y * rw + x] = ReadActivePixel(rx + x, ry + y);

  BeginStroke();
  if (!IsEditingScratch() && StrokeEdit() == nullptr)
    return;
  bool changed = false;
  for (int y = 0; y < rh; ++y)
    for (int x = 0; x < rw; ++x)
      changed |= WriteActivePixel(rx + x, ry + (rh - 1 - y), src[y * rw + x]);
  ShowStrokeChanges(changed);
  EndStroke();
  if (state_->selection.is_active)
    EndSelection();
}

void PixelEditorPanel::TransformRotate90CW() {
  if (state_->selection.is_floating && state_->selection.width > 0 &&
      state_->selection.height > 0) {
    const int old_w = state_->selection.width;
    const int old_h = state_->selection.height;
    std::vector<uint8_t> rotated(static_cast<size_t>(old_w) * old_h, 0);
    for (int y = 0; y < old_h; ++y)
      for (int x = 0; x < old_w; ++x)
        rotated[x * old_h + (old_h - 1 - y)] =
            state_->selection.pixel_data[y * old_w + x];
    state_->selection.pixel_data = std::move(rotated);
    state_->selection.width = old_h;
    state_->selection.height = old_w;
    ClampFloatingPaste();
    return;
  }
  int rx = 0, ry = 0, side = 8;
  if (state_->selection.is_active && state_->selection.width > 0 &&
      state_->selection.height > 0) {
    rx = state_->selection.x;
    ry = state_->selection.y;
    side = std::min(state_->selection.width, state_->selection.height);
  } else {
    rx = (std::clamp(cursor_x_, 0, ActiveCanvasWidth() - 1) / 8) * 8;
    ry = (std::clamp(cursor_y_, 0, ActiveCanvasHeight() - 1) / 8) * 8;
  }
  if (side <= 1)
    return;
  std::vector<uint8_t> src(static_cast<size_t>(side) * side, 0);
  for (int y = 0; y < side; ++y)
    for (int x = 0; x < side; ++x)
      src[y * side + x] = ReadActivePixel(rx + x, ry + y);

  BeginStroke();
  if (!IsEditingScratch() && StrokeEdit() == nullptr)
    return;
  bool changed = false;
  for (int y = 0; y < side; ++y)
    for (int x = 0; x < side; ++x)
      changed |=
          WriteActivePixel(rx + (side - 1 - y), ry + x, src[y * side + x]);
  ShowStrokeChanges(changed);
  EndStroke();
  if (state_->selection.is_active)
    EndSelection();
}

void PixelEditorPanel::TransformNudge(int dx, int dy) {
  if (dx == 0 && dy == 0)
    return;
  if (state_->selection.is_floating) {
    state_->selection.x += dx;
    state_->selection.y += dy;
    ClampFloatingPaste();
    return;
  }
  int rx = 0, ry = 0, rw = 8, rh = 8;
  if (state_->selection.is_active && state_->selection.width > 0 &&
      state_->selection.height > 0) {
    rx = state_->selection.x;
    ry = state_->selection.y;
    rw = state_->selection.width;
    rh = state_->selection.height;
  } else {
    rx = (std::clamp(cursor_x_, 0, ActiveCanvasWidth() - 1) / 8) * 8;
    ry = (std::clamp(cursor_y_, 0, ActiveCanvasHeight() - 1) / 8) * 8;
  }
  std::vector<uint8_t> src(static_cast<size_t>(rw) * rh, 0);
  for (int y = 0; y < rh; ++y)
    for (int x = 0; x < rw; ++x)
      src[y * rw + x] = ReadActivePixel(rx + x, ry + y);

  BeginStroke();
  if (!IsEditingScratch() && StrokeEdit() == nullptr)
    return;
  bool changed = false;
  for (int y = 0; y < rh; ++y) {
    const int ny = (y + dy % rh + rh) % rh;
    for (int x = 0; x < rw; ++x) {
      const int nx = (x + dx % rw + rw) % rw;
      changed |= WriteActivePixel(rx + nx, ry + ny, src[y * rw + x]);
    }
  }
  ShowStrokeChanges(changed);
  EndStroke();
  if (state_->selection.is_active)
    EndSelection();
}

void PixelEditorPanel::HandleCanvasShortcuts(bool skip_zoom_step_hotkeys) {
  const auto& io = ImGui::GetIO();
  const PixelEditorShortcutGateInput gate{
      gui::EditorKeyGuard::CanProcessShortcuts(),
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows),
      io.WantTextInput,
      ImGui::IsAnyItemActive(),
      ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId),
  };
  if (!ShouldHandlePixelEditorShortcuts(gate)) {
    return;
  }
  const bool key_0 =
      ImGui::IsKeyPressed(ImGuiKey_0) || ImGui::IsKeyPressed(ImGuiKey_Keypad0);
  if (IsPixelZoomResetShortcut(key_0, io.KeyCtrl, io.KeySuper, io.KeyAlt,
                               io.KeyShift)) {
    RequestActiveFit();
    return;
  }

  // Cmd/Ctrl+A selects the entire active canvas; Cmd/Ctrl+D deselects.
  const bool primary = io.KeyCtrl || io.KeySuper;
  if (primary && !io.KeyAlt && !io.KeyShift) {
    if (ImGui::IsKeyPressed(ImGuiKey_A, false) &&
        !state_->selection.is_floating) {
      SelectAllCanvas();
      return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_D, false) && state_->selection.is_active &&
        !state_->selection.is_floating) {
      state_->selection.Clear();
      return;
    }
  }

  if (io.KeyCtrl || io.KeySuper || io.KeyAlt)
    return;

  // Delete/Backspace clears an active marquee selection to transparent index 0.
  if (state_->selection.is_active && !state_->selection.is_floating &&
      (ImGui::IsKeyPressed(ImGuiKey_Delete, false) ||
       ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) {
    ClearSelectedPixels();
    return;
  }
  if (state_->selection.is_active && !state_->selection.is_floating &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    state_->selection.Clear();
    return;
  }

  // 'X' swaps primary and secondary palette color indices (Aseprite/Photoshop).
  if (!io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_X, false)) {
    SwapForegroundSecondaryColor();
  }

  // '+'/'-' zoom hotkeys (skip +/- when GraphicsEditor shortcuts already
  // stepped zoom this frame so we don't double-zoom).
  if (!skip_zoom_step_hotkeys) {
    if (ImGui::IsKeyPressed(ImGuiKey_Equal) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadAdd)) {
      StepZoom(+1);
    } else if (ImGui::IsKeyPressed(ImGuiKey_Minus) ||
               ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract)) {
      StepZoom(-1);
    }
  }

  // Number keys 1-9 pick palette indices directly (respecting depth & guardrails;
  // 0 resets view zoom via '0' and index 0 remains reachable via E, ',', or
  // clicking swatch 0).
  const int max_colors = ActiveMaxColors();
  for (int digit = 1; digit <= 9 && digit < max_colors; ++digit) {
    const ImGuiKey key = static_cast<ImGuiKey>(ImGuiKey_0 + digit);
    if (ImGui::IsKeyPressed(key) && IsColorAllowed(digit)) {
      state_->current_color_index = static_cast<uint8_t>(digit);
    }
  }
  // ',' and '.' step prev/next allowed color index (great for 4bpp A-F).
  if (ImGui::IsKeyPressed(ImGuiKey_Comma) ||
      ImGui::IsKeyPressed(ImGuiKey_Period)) {
    const int dir = ImGui::IsKeyPressed(ImGuiKey_Period) ? 1 : -1;
    int idx = state_->current_color_index;
    for (int step = 0; step < max_colors; ++step) {
      idx = (idx + dir + max_colors) % max_colors;
      if (IsColorAllowed(idx)) {
        state_->current_color_index = static_cast<uint8_t>(idx);
        break;
      }
    }
  }
  // '[' and ']' step brush size.
  if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket) && state_->brush_size > 1) {
    --state_->brush_size;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_RightBracket) && state_->brush_size < 8) {
    ++state_->brush_size;
  }
  // Shift+H / Shift+V / Shift+R transform selection or active 8x8 tile.
  if (io.KeyShift) {
    if (ImGui::IsKeyPressed(ImGuiKey_H))
      TransformFlipHorizontal();
    else if (ImGui::IsKeyPressed(ImGuiKey_V))
      TransformFlipVertical();
    else if (ImGui::IsKeyPressed(ImGuiKey_R))
      TransformRotate90CW();
  }
}

void PixelEditorPanel::BeginStroke() {
  EndStroke();  // a stroke left open ends here
  pending_stroke_description_.clear();
  scratch_cancel_asset_id_.reset();
  scratch_cancel_snapshot_.clear();
  if (auto* scratch = ActiveScratchAsset()) {
    scratch_cancel_asset_id_ = scratch->id;
    scratch_cancel_snapshot_ = scratch->pixels;
    scratch_view_->BeginExternalStroke(scratch->id).IgnoreError();
    return;
  }
  auto* store = ActiveSheetStore(*state_);
  if (store == nullptr) {
    return;
  }
  stroke_sheet_was_modified_ =
      state_->modified_sheets.contains(state_->current_sheet_id);
  stroke_.emplace(*store, state_->current_sheet_id);
  if (!stroke_->ok()) {
    stroke_.reset();
  }
}

zelda3::GraphicsSheetStore::Edit* PixelEditorPanel::StrokeEdit() {
  if (IsEditingScratch())
    return nullptr;
  if (!stroke_ || stroke_->sheet() != state_->current_sheet_id) {
    BeginStroke();
  }
  return stroke_ ? &*stroke_ : nullptr;
}

void PixelEditorPanel::ShowStrokeChanges(bool changed) {
  if (IsEditingScratch())
    return;
  if (!stroke_ || !changed) {
    return;
  }
  // A source-opened edit is previewed live: advance the store revision per
  // write (the single undo step is still built from before/pixels at
  // EndStroke) so revision-keyed source renderers do not wait for mouse-up.
  if (FocusedTileEditActive() && state_->source_context.has_value() &&
      state_->source_context->owner == state_->game_data) {
    stroke_->Commit();
  }
  RefreshArenaSheet(*state_, stroke_->sheet());
  if (EffectiveLivePreview()) {
    state_->MarkSheetModified(stroke_->sheet());
  } else {
    state_->modified_sheets.insert(stroke_->sheet());
  }
}

void PixelEditorPanel::EndStroke() {
  scratch_cancel_asset_id_.reset();
  scratch_cancel_snapshot_.clear();
  if (scratch_view_ && scratch_view_->HasActiveStroke()) {
    scratch_view_->EndExternalStroke();
  }
  if (!stroke_) {
    return;
  }
  const uint16_t sheet = stroke_->sheet();
  SheetPixelDiff diff =
      MakeSheetPixelDiff(sheet, stroke_->before(), stroke_->pixels());
  stroke_.reset();  // commits: one revision for the whole stroke
  RefreshArenaSheet(*state_, sheet);
  if (diff.empty()) {
    return;
  }
  if (CanEditOosgWorldSheet(*state_, sheet)) {
    diff.world = state_->oosg_edit_world;
    SyncEditorSheetToOosgWindow(*state_, sheet, state_->oosg_edit_world);
    state_->oosg_modified_worlds[sheet].insert(state_->oosg_edit_world);
  }
  if (EffectiveLivePreview()) {
    state_->MarkSheetModified(sheet);
  } else {
    state_->modified_sheets.insert(sheet);
  }
  if (undo_manager_ != nullptr) {
    const std::string description =
        pending_stroke_description_.empty()
            ? absl::StrFormat("Edit pixels on sheet %02X", sheet)
            : pending_stroke_description_;
    undo_manager_->Push(std::make_unique<GraphicsPixelEditAction>(
        state_, std::move(diff), description));
    if (auto* store = ActiveSheetStore(*state_);
        store != nullptr && store->HasSheet(sheet)) {
      history_ping_observer_.Sync(
          sheet, std::nullopt, store->Sheet(sheet),
          static_cast<int>(zelda3::GraphicsSheetStore::kSheetWidth),
          static_cast<int>(zelda3::GraphicsSheetStore::kSheetHeight),
          undo_manager_->UndoStackSize(), undo_manager_->RedoStackSize());
    }
  }
  pending_stroke_description_.clear();
}

void PixelEditorPanel::CancelActiveStroke() {
  const uint16_t saved_sheet = state_->current_sheet_id;
  const auto saved_scratch = state_->active_scratch_asset_id;
  gui::Canvas* saved_canvas = active_canvas_;
  const std::string saved_key = rendering_popout_key_;
  const bool switched = !active_stroke_popout_key_.empty() &&
                        ApplyPopoutTarget(active_stroke_popout_key_);
  if (gesture_tool_ == PixelTool::kSelect) {
    state_->is_selecting = false;
    state_->selection.Clear();
  }
  if (scratch_view_ && scratch_cancel_asset_id_.has_value()) {
    if (auto* scratch = scratch_view_->AssetById(*scratch_cancel_asset_id_);
        scratch != nullptr &&
        scratch->pixels.size() == scratch_cancel_snapshot_.size()) {
      scratch->pixels = scratch_cancel_snapshot_;
      scratch_view_->NotifyAssetPixelsMutated(*scratch_cancel_asset_id_);
    }
    if (scratch_view_->HasActiveStroke()) {
      scratch_view_->EndExternalStroke();
    }
  }
  scratch_cancel_asset_id_.reset();
  scratch_cancel_snapshot_.clear();
  if (stroke_) {
    const uint16_t sheet = stroke_->sheet();
    const bool restored = RestoreSheetPixelsToSnapshot(*stroke_) > 0;
    stroke_.reset();
    if (restored) {
      RefreshArenaSheet(*state_, sheet);
    }
    if (!stroke_sheet_was_modified_) {
      state_->modified_sheets.erase(sheet);
    }
  }
  is_drawing_ = false;
  show_tool_preview_ = false;
  pending_stroke_description_.clear();
  active_stroke_popout_key_.clear();
  if (switched) {
    state_->current_sheet_id = saved_sheet;
    state_->active_scratch_asset_id = saved_scratch;
    active_canvas_ = saved_canvas ? saved_canvas : &canvas_;
    rendering_popout_key_ = saved_key;
  }
}

void PixelEditorPanel::ExecuteHistoryStep(bool is_redo) {
  if (!undo_manager_) {
    return;
  }
  const auto status = is_redo ? (redo_ ? redo_() : undo_manager_->Redo())
                              : (undo_ ? undo_() : undo_manager_->Undo());
  history_error_ = status.ok() ? "" : std::string(status.message());
}

void PixelEditorPanel::SyncHistoryPingObserver(const gfx::Bitmap& sheet) {
  if (!undo_manager_) {
    return;
  }
  if (const auto* scratch = ActiveScratchAsset()) {
    history_ping_observer_.Observe(
        state_->current_sheet_id, scratch->id, scratch->pixels, sheet.width(),
        sheet.height(), undo_manager_->UndoStackSize(),
        undo_manager_->RedoStackSize(), is_drawing_, ImGui::GetTime(),
        &change_ping_);
    return;
  }
  if (auto* store = ActiveSheetStore(*state_);
      store != nullptr && store->HasSheet(state_->current_sheet_id)) {
    history_ping_observer_.Observe(
        state_->current_sheet_id, std::nullopt,
        store->Sheet(state_->current_sheet_id), sheet.width(), sheet.height(),
        undo_manager_->UndoStackSize(), undo_manager_->RedoStackSize(),
        is_drawing_, ImGui::GetTime(), &change_ping_);
  }
}

bool PixelEditorPanel::HandlePanInput() {
  const bool hand = state_->current_tool == PixelTool::kHand;
  const bool middle = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
  if (!middle && !(hand && ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
    return hand;  // the Hand tool never paints
  }
  // DrawCanvas runs inside the scrolling "##CanvasArea" child.
  const ImVec2 delta = ImGui::GetIO().MouseDelta;
  ImGui::SetScrollX(ImGui::GetScrollX() - delta.x);
  ImGui::SetScrollY(ImGui::GetScrollY() - delta.y);
  return true;
}

void PixelEditorPanel::DrawPixelGrids(float canvas_width, float canvas_height) {
  DrawPixelCanvasGrids(ActiveCanvas().draw_list(), ActiveCanvas().zero_point(),
                       canvas_width, canvas_height, ActiveZoom(),
                       state_->show_pixel_grid, state_->show_tile_boundaries);
}

void PixelEditorPanel::DrawPaletteRowPicker() {
  if (state_->SourceTarget()) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", tr("Source colors"));
    HOVER_HINT("Colors resolved by the source editor");
    return;
  }
  DrawGraphicsPreviewPaletteSelector(*state_,
                                     GraphicsPaletteSelectorLayout::kInline);
}

SheetColors PixelEditorPanel::CurrentSheetColors() const {
  SheetColors colors(ActiveMaxColors());
  const auto& palette = DisplayPalette();
  for (size_t i = 0; i < colors.size(); ++i) {
    if (i < palette.size()) {
      const ImVec4 rgb = palette[i].rgb();  // 0-255 components
      colors[i] = {static_cast<uint8_t>(rgb.x), static_cast<uint8_t>(rgb.y),
                   static_cast<uint8_t>(rgb.z)};
    } else {
      const auto gray = static_cast<uint8_t>(i * 255 / (colors.size() - 1));
      colors[i] = {gray, gray, gray};
    }
  }
  return colors;
}

// Cmd+C/X/V reach Copy/Cut/Paste through the editor shortcuts
// (GraphicsEditor::Copy and friends); only the floating paste's own keys are
// handled here.
void PixelEditorPanel::HandleFloatingPasteKeys() {
  if (!state_->selection.is_floating ||
      !gui::EditorKeyGuard::CanProcessShortcuts()) {
    return;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Enter) ||
      ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) {
    CommitFloatingPaste();
    return;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Escape) ||
      ImGui::IsKeyPressed(ImGuiKey_Delete) ||
      ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
    CancelFloatingPaste();
    return;
  }
  const int step = ImGui::GetIO().KeyShift ? 8 : 1;
  auto& selection = state_->selection;
  if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
    selection.x -= step;
  if (ImGui::IsKeyPressed(ImGuiKey_RightArrow))
    selection.x += step;
  if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
    selection.y -= step;
  if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
    selection.y += step;
  ClampFloatingPaste();
}

void PixelEditorPanel::DrawClipboardControls() {
  const bool image_clipboard = util::ImageClipboardSupported();
  {
    gui::DisabledScope disabled(!image_clipboard);
    if (gui::ToolbarIconButton(ICON_MD_CONTENT_COPY,
                               "Copy selection, or the whole sheet, as a PNG "
                               "(Cmd+C)")) {
      CopyToSystemClipboard();
    }
    ImGui::SameLine();
    if (gui::ToolbarIconButton(ICON_MD_CONTENT_PASTE,
                               "Paste a PNG from the clipboard as a floating "
                               "selection (Cmd+V)")) {
      PasteFromSystemClipboard();
    }
  }
  if (!image_clipboard) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", tr("(image clipboard: macOS only)"));
  }
  if (state_->selection.is_floating) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CHECK " Commit")) {
      CommitFloatingPaste();
    }
    HOVER_HINT("Write the floating paste into the sheet (Enter)");
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CLOSE " Cancel")) {
      CancelFloatingPaste();
    }
    HOVER_HINT("Drop the floating paste (Esc)");
    ImGui::SameLine();
    ImGui::Checkbox(tr("Skip color 0"), &paste_skip_color0_);
    HOVER_HINT("Leave pixels under color 0 of the paste unchanged");
  }
  if (!clipboard_status_.empty()) {
    ImGui::TextColored(
        clipboard_status_is_error_ ? gui::GetErrorColor() : gui::GetInfoColor(),
        "%s", clipboard_status_.c_str());
  }
}

void PixelEditorPanel::CopyToSystemClipboard() {
  const bool is_scratch = IsEditingScratch();
  if (!is_scratch) {
    const auto& sheet =
        gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id];
    if (!sheet.is_active()) {
      clipboard_status_ = "No sheet to copy";
      clipboard_status_is_error_ = true;
      return;
    }
  }
  const int canvas_w = ActiveCanvasWidth();
  const int canvas_h = ActiveCanvasHeight();
  const auto& selection = state_->selection;
  int x0 = 0;
  int y0 = 0;
  int width = canvas_w;
  int height = canvas_h;
  if (selection.is_active && !selection.is_floating && selection.width > 0 &&
      selection.height > 0) {
    x0 = selection.x;
    y0 = selection.y;
    width = selection.width;
    height = selection.height;
  }
  // Read the current pixels; the selection's copy may predate later edits.
  std::vector<uint8_t> pixels(static_cast<size_t>(width) * height, 0);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const int sx = x0 + x;
      const int sy = y0 + y;
      if (sx >= 0 && sx < canvas_w && sy >= 0 && sy < canvas_h) {
        pixels[y * width + x] = ReadActivePixel(sx, sy);
      }
    }
  }
  auto png = EncodeClipboardPng(pixels, width, height, CurrentSheetColors());
  const absl::Status status =
      png.ok() ? util::SetClipboardPng(*png) : png.status();
  clipboard_status_ = status.ok()
                          ? absl::StrFormat("Copied %dx%d", width, height)
                          : std::string(status.message());
  clipboard_status_is_error_ = !status.ok();
}

void PixelEditorPanel::CutToSystemClipboard() {
  const auto& selection = state_->selection;
  if (!selection.is_active || selection.is_floating || selection.width <= 0 ||
      selection.height <= 0) {
    clipboard_status_ = "Select pixels to cut";
    clipboard_status_is_error_ = true;
    return;
  }
  CopyToSystemClipboard();
  if (clipboard_status_is_error_) {
    return;
  }
  BeginStroke();
  if (!IsEditingScratch() && StrokeEdit() == nullptr) {
    clipboard_status_ = "Copied, but this sheet cannot be edited here";
    clipboard_status_is_error_ = true;
    return;
  }
  bool changed = false;
  for (int y = selection.y; y < selection.y + selection.height; ++y) {
    for (int x = selection.x; x < selection.x + selection.width; ++x) {
      changed |= WriteActivePixel(x, y, 0);
    }
  }
  ShowStrokeChanges(changed);
  EndStroke();
  clipboard_status_ =
      absl::StrFormat("Cut %dx%d", selection.width, selection.height);
}

void PixelEditorPanel::ClearSelectedPixels() {
  const auto& selection = state_->selection;
  if (!selection.is_active || selection.is_floating || selection.width <= 0 ||
      selection.height <= 0) {
    return;
  }
  BeginStroke();
  if (!IsEditingScratch() && StrokeEdit() == nullptr) {
    clipboard_status_ = "This sheet cannot be edited here";
    clipboard_status_is_error_ = true;
    return;
  }
  bool changed = false;
  for (int y = selection.y; y < selection.y + selection.height; ++y) {
    for (int x = selection.x; x < selection.x + selection.width; ++x) {
      changed |= WriteActivePixel(x, y, 0);
    }
  }
  pending_stroke_description_ = absl::StrFormat(
      "Clear %dx%d selection", selection.width, selection.height);
  ShowStrokeChanges(changed);
  EndStroke();
  clipboard_status_ =
      absl::StrFormat("Cleared %dx%d", selection.width, selection.height);
  clipboard_status_is_error_ = false;
}

void PixelEditorPanel::SelectAllCanvas() {
  const int w = ActiveCanvasWidth();
  const int h = ActiveCanvasHeight();
  if (w <= 0 || h <= 0) {
    return;
  }
  state_->selection.Clear();
  state_->selection.is_active = true;
  state_->selection.x = 0;
  state_->selection.y = 0;
  state_->selection.width = w;
  state_->selection.height = h;
}

void PixelEditorPanel::SwapForegroundSecondaryColor() {
  const int max_colors = ActiveMaxColors();
  const uint8_t next_primary = (state_->secondary_color_index < max_colors &&
                                IsColorAllowed(state_->secondary_color_index))
                                   ? state_->secondary_color_index
                                   : 0;
  const uint8_t next_secondary = state_->current_color_index;
  state_->current_color_index = next_primary;
  state_->secondary_color_index = next_secondary;
}

void PixelEditorPanel::PasteFromSystemClipboard() {
  if (state_->selection.is_floating) {
    clipboard_status_ = "Place or cancel the floating selection first.";
    clipboard_status_is_error_ = true;
    return;
  }
  if (!IsEditingScratch()) {
    const auto& sheet =
        gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id];
    if (!sheet.is_active()) {
      clipboard_status_ = "Open a sheet before pasting";
      clipboard_status_is_error_ = true;
      return;
    }
  }
  auto png = util::GetClipboardPng();
  auto paste = png.ok()
                   ? MapClipboardPng(*png, CurrentSheetColors(),
                                     ActiveCanvasWidth(), ActiveCanvasHeight())
                   : absl::StatusOr<ClipboardPaste>(png.status());
  if (png.ok() && review_pasted_image_ &&
      (!paste.ok() || paste->remapped > 0 || paste->above_depth > 0)) {
    const auto* target = ActiveScratchAsset();
    review_pasted_image_(*png, target ? target->bpp : 3);
    return;
  }
  if (!paste.ok()) {
    clipboard_status_ = std::string(paste.status().message());
    clipboard_status_is_error_ = true;
    return;
  }
  auto& selection = state_->selection;
  // Float over the current selection's corner, or the sheet's top left.
  const int x = selection.is_active ? selection.x : 0;
  const int y = selection.is_active ? selection.y : 0;
  selection.pixel_data = paste->indices;
  selection.width = paste->width;
  selection.height = paste->height;
  selection.x = x;
  selection.y = y;
  selection.is_active = true;
  selection.is_floating = true;
  ClampFloatingPaste();
  clipboard_status_ = "Paste " + DescribeClipboardPaste(*paste) +
                      ". Drag or use arrows, Enter to commit, Esc to cancel.";
  clipboard_status_is_error_ = false;
}

void PixelEditorPanel::ClampFloatingPaste() {
  auto& selection = state_->selection;
  selection.x = std::clamp(selection.x, 0,
                           std::max(0, ActiveCanvasWidth() - selection.width));
  selection.y = std::clamp(
      selection.y, 0, std::max(0, ActiveCanvasHeight() - selection.height));
}

absl::Status PixelEditorPanel::StampIndexedRectangle(
    const PixelSelection& stamp, int x, int y, bool skip_zero,
    const std::string& description) {
  if (const auto status = CheckStampPlacement(stamp, x, y, skip_zero);
      !status.ok()) {
    return status;
  }
  BeginStroke();
  if (!IsEditingScratch() && StrokeEdit() == nullptr) {
    return absl::FailedPreconditionError("This sheet cannot be edited here");
  }
  pending_stroke_description_ = description;
  bool changed = false;
  for (int dy = 0; dy < stamp.height; ++dy) {
    for (int dx = 0; dx < stamp.width; ++dx) {
      const uint8_t pixel = stamp.pixel_data[dy * stamp.width + dx];
      if (skip_zero && pixel == 0) {
        continue;
      }
      changed |= WriteActivePixel(x + dx, y + dy, pixel);
    }
  }
  ShowStrokeChanges(changed);
  EndStroke();
  return absl::OkStatus();
}

absl::Status PixelEditorPanel::ApplyGfxSubsetDropAt(
    const gui::GfxSubsetDragPayload& drop, int x, int y) {
  if (drop.width <= 0 || drop.height <= 0 ||
      drop.width > gui::GfxSubsetDragPayload::kMaxWidth ||
      drop.height > gui::GfxSubsetDragPayload::kMaxHeight) {
    return absl::InvalidArgumentError("Invalid dropped graphics subset size");
  }
  gui::GfxSubsetDragPayload effective_drop = drop;
  int remapped = 0;
  if (auto_remap_out_of_depth_) {
    remapped = RemapSubsetDropToTargetPalette(
        effective_drop, ActiveMaxColors(),
        SubsetSourcePalette(effective_drop.source_sheet_id), DisplayPalette());
  }
  PixelSelection stamp;
  stamp.width = effective_drop.width;
  stamp.height = effective_drop.height;
  const size_t count =
      static_cast<size_t>(effective_drop.width) * effective_drop.height;
  stamp.pixel_data.assign(effective_drop.pixels, effective_drop.pixels + count);
  const std::string desc =
      remapped > 0
          ? absl::StrFormat("Stamp %dx%d subset (%d remapped)",
                            effective_drop.width, effective_drop.height,
                            remapped)
          : absl::StrFormat("Stamp %dx%d graphics subset", effective_drop.width,
                            effective_drop.height);
  return StampIndexedRectangle(stamp, x, y, effective_drop.skip_zero, desc);
}

void PixelEditorPanel::ApplyGfxSubsetDropAtCursor(
    const gui::GfxSubsetDragPayload& drop) {
  const int canvas_w = ActiveCanvasWidth();
  const int canvas_h = ActiveCanvasHeight();
  if (drop.width <= 0 || drop.height <= 0 || drop.width > canvas_w ||
      drop.height > canvas_h) {
    clipboard_status_ = "Dropped selection is larger than the target canvas";
    clipboard_status_is_error_ = true;
    return;
  }
  const ImVec2 at = ScreenToPixel(ImGui::GetMousePos());
  const int dst_x =
      std::clamp(static_cast<int>(std::floor(at.x)), 0, canvas_w - drop.width);
  const int dst_y =
      std::clamp(static_cast<int>(std::floor(at.y)), 0, canvas_h - drop.height);
  const absl::Status status = ApplyGfxSubsetDropAt(drop, dst_x, dst_y);
  if (!status.ok()) {
    clipboard_status_ = std::string(status.message());
    clipboard_status_is_error_ = true;
    return;
  }
  clipboard_status_ = absl::StrFormat("Stamped %dx%d subset at %d,%d",
                                      drop.width, drop.height, dst_x, dst_y);
  clipboard_status_is_error_ = false;
}

bool PixelEditorPanel::CaptureSelectionSubsetPayload(
    int source_sheet_id, int bpp, gui::GfxSubsetDragPayload* out) const {
  if (out == nullptr || !state_->selection.is_active ||
      state_->selection.width <= 0 || state_->selection.height <= 0 ||
      state_->selection.width > gui::GfxSubsetDragPayload::kMaxWidth ||
      state_->selection.height > gui::GfxSubsetDragPayload::kMaxHeight) {
    return false;
  }
  gui::GfxSubsetDragPayload payload;
  payload.source_sheet_id = source_sheet_id;
  payload.x = state_->selection.x;
  payload.y = state_->selection.y;
  payload.width = state_->selection.width;
  payload.height = state_->selection.height;
  payload.bpp = bpp;
  payload.skip_zero = donor_.skip_zero;
  for (int dy = 0; dy < payload.height; ++dy) {
    for (int dx = 0; dx < payload.width; ++dx) {
      payload.pixels[static_cast<size_t>(dy) * payload.width + dx] =
          ReadActivePixel(payload.x + dx, payload.y + dy);
    }
  }
  *out = payload;
  return true;
}

void PixelEditorPanel::DrawPopoutSubsetControls(int source_sheet_id, int bpp,
                                                const char* id_suffix) {
  const std::string suffix = id_suffix != nullptr ? id_suffix : "Pop";
  PopoutViewState& view_state = [&]() -> PopoutViewState& {
    auto it = popout_view_states_.find(suffix);
    return it != popout_view_states_.end() ? it->second
                                           : fallback_popout_view_state_;
  }();
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  auto place_inline = [&](const char* visible_label) {
    const float w = ImGui::CalcTextSize(visible_label).x + pad_x;
    if (ImGui::GetItemRectMax().x + sp + w <= row_right) {
      ImGui::SameLine();
    }
  };

  place_inline("Donor");
  const std::string donor_btn = absl::StrFormat("Donor##%sDonor", suffix);
  if (ImGui::SmallButton(donor_btn.c_str())) {
    donor_.open = true;
    donor_.use_image = false;
    donor_.use_dest_palette = true;
    if (IsEditingScratch()) {
      donor_.scratch = state_->active_scratch_asset_id;
    } else {
      donor_.scratch.reset();
      donor_.sheet = source_sheet_id;
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
    ImGui::SetTooltip("Use this canvas as the Donor Picker source");
  }

  place_inline("Drag Sel");
  gui::GfxSubsetDragPayload subset;
  const bool has_sel =
      CaptureSelectionSubsetPayload(source_sheet_id, bpp, &subset);
  bool rotated_fits = true;
  if (has_sel && (view_state.subset_flip_h || view_state.subset_flip_v ||
                  view_state.subset_rotate_90_cw != 0)) {
    PixelSelection tmp;
    tmp.width = subset.width;
    tmp.height = subset.height;
    const size_t n = static_cast<size_t>(subset.width) * subset.height;
    tmp.pixel_data.assign(subset.pixels, subset.pixels + n);
    TransformPixelSelection(tmp, view_state.subset_flip_h,
                            view_state.subset_flip_v,
                            view_state.subset_rotate_90_cw);
    if (tmp.width <= gui::GfxSubsetDragPayload::kMaxWidth &&
        tmp.height <= gui::GfxSubsetDragPayload::kMaxHeight) {
      subset.width = tmp.width;
      subset.height = tmp.height;
      std::copy_n(tmp.pixel_data.data(), tmp.pixel_data.size(), subset.pixels);
    } else {
      rotated_fits = false;
    }
  }
  const bool can_drag = has_sel && rotated_fits;
  const std::string drag_btn = absl::StrFormat("Drag Sel##%sDragSel", suffix);
  {
    gui::DisabledScope disabled(!can_drag);
    ImGui::SmallButton(drag_btn.c_str());
  }
  if (can_drag && gui::BeginGfxSubsetDragSource(subset)) {
    last_subset_source_palette_ = DisplayPalette();
    ImGui::EndDragDropSource();
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled |
                           ImGuiHoveredFlags_DelayNormal)) {
    ImGui::SetTooltip(
        !has_sel
            ? "Select a rectangle on this canvas with the Select tool first"
        : !rotated_fits
            ? "Rotated selection exceeds 128x32 drag payload dimensions"
            : "Drag the selected pixels onto another canvas");
  }

  place_inline("Flip H");
  {
    std::optional<gui::StyleColorGuard> active;
    if (view_state.subset_flip_h) {
      active.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    const std::string flip_h_btn = absl::StrFormat("Flip H##%sFlipH", suffix);
    if (ImGui::SmallButton(flip_h_btn.c_str())) {
      view_state.subset_flip_h = !view_state.subset_flip_h;
    }
    HOVER_HINT("Mirror dragged selection horizontally");
  }

  place_inline("Flip V");
  {
    std::optional<gui::StyleColorGuard> active;
    if (view_state.subset_flip_v) {
      active.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    const std::string flip_v_btn = absl::StrFormat("Flip V##%sFlipV", suffix);
    if (ImGui::SmallButton(flip_v_btn.c_str())) {
      view_state.subset_flip_v = !view_state.subset_flip_v;
    }
    HOVER_HINT("Mirror dragged selection vertically");
  }

  const std::string rot_text =
      view_state.subset_rotate_90_cw == 0
          ? "Rot 90°"
          : absl::StrFormat("Rot %d°", view_state.subset_rotate_90_cw * 90);
  place_inline(rot_text.c_str());
  {
    std::optional<gui::StyleColorGuard> active;
    if (view_state.subset_rotate_90_cw != 0) {
      active.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    }
    const std::string rot_btn =
        absl::StrFormat("%s##%sRot90", rot_text, suffix);
    if (ImGui::SmallButton(rot_btn.c_str())) {
      view_state.subset_rotate_90_cw = (view_state.subset_rotate_90_cw + 1) % 4;
    }
    HOVER_HINT("Rotate dragged selection 90° clockwise");
  }

  place_inline("Reset");
  {
    const bool has_xform = view_state.subset_flip_h ||
                           view_state.subset_flip_v ||
                           view_state.subset_rotate_90_cw != 0;
    gui::DisabledScope disabled(!has_xform);
    const std::string reset_btn = absl::StrFormat("Reset##%sReset", suffix);
    if (ImGui::SmallButton(reset_btn.c_str()) && has_xform) {
      view_state.subset_flip_h = false;
      view_state.subset_flip_v = false;
      view_state.subset_rotate_90_cw = 0;
    }
    HOVER_HINT("Reset subset flip and rotation");
  }
}

void PixelEditorPanel::CommitFloatingPaste() {
  auto& selection = state_->selection;
  if (!selection.is_floating) {
    return;
  }
  const absl::Status status = StampIndexedRectangle(
      selection, selection.x, selection.y, paste_skip_color0_);
  if (!status.ok()) {
    clipboard_status_ = std::string(status.message());
    clipboard_status_is_error_ = true;
    return;
  }
  selection.is_floating = false;
  dragging_paste_ = false;
  clipboard_status_ =
      absl::StrFormat("Pasted %dx%d at %d,%d", selection.width,
                      selection.height, selection.x, selection.y);
  clipboard_status_is_error_ = false;
}

void PixelEditorPanel::CancelFloatingPaste() {
  state_->selection.Clear();
  dragging_paste_ = false;
  clipboard_status_ = "Paste cancelled";
  clipboard_status_is_error_ = false;
}

bool PixelEditorPanel::HandleFloatingPasteInput() {
  auto& selection = state_->selection;
  if (!selection.is_floating) {
    return false;
  }
  const bool inside =
      cursor_x_ >= selection.x && cursor_x_ < selection.x + selection.width &&
      cursor_y_ >= selection.y && cursor_y_ < selection.y + selection.height;
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (inside) {
      dragging_paste_ = true;
      paste_drag_dx_ = cursor_x_ - selection.x;
      paste_drag_dy_ = cursor_y_ - selection.y;
    } else {
      CommitFloatingPaste();
    }
    return true;
  }
  if (dragging_paste_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    selection.x = cursor_x_ - paste_drag_dx_;
    selection.y = cursor_y_ - paste_drag_dy_;
    ClampFloatingPaste();
  }
  if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
    dragging_paste_ = false;
  }
  return true;
}

void PixelEditorPanel::DrawFloatingPaste() {
  const auto& selection = state_->selection;
  if (!selection.is_floating) {
    return;
  }
  const auto& palette = DisplayPalette();
  auto* draw_list = ActiveCanvas().draw_list();
  for (int dy = 0; dy < selection.height; ++dy) {
    for (int dx = 0; dx < selection.width; ++dx) {
      const uint8_t pixel = selection.pixel_data[dy * selection.width + dx];
      if (paste_skip_color0_ && pixel == 0) {
        continue;
      }
      uint8_t r = static_cast<uint8_t>((pixel & 0x0F) * 17);
      uint8_t g = r;
      uint8_t b = r;
      if (pixel < palette.size()) {
        const ImVec4 rgb = palette[pixel].rgb();
        r = static_cast<uint8_t>(rgb.x);
        g = static_cast<uint8_t>(rgb.y);
        b = static_cast<uint8_t>(rgb.z);
      }
      const ImVec2 p0 = PixelToScreen(selection.x + dx, selection.y + dy);
      const ImVec2 p1 =
          PixelToScreen(selection.x + dx + 1, selection.y + dy + 1);
      // Keep adjacent pixels hard-edged at fractional zoom, as in dungeon
      // sprite previews. AddRectFilled adds an AA fringe to fractional bounds.
      draw_list->PrimReserve(6, 4);
      draw_list->PrimRect(p0, p1,
                          ImGui::ColorConvertFloat4ToU32(
                              {r / 255.0f, g / 255.0f, b / 255.0f, 0.902f}));
    }
  }
  draw_list->AddRect(PixelToScreen(selection.x, selection.y),
                     PixelToScreen(selection.x + selection.width,
                                   selection.y + selection.height),
                     ImGui::GetColorU32(gui::GetInfoColor()), 0.0f, 2.0f);
}

void PixelEditorPanel::DrawCanvasContextMenu() {
  if (ImGui::BeginPopup("##PixelCanvasContextMenu")) {
    const bool has_selection =
        state_->selection.is_active && !state_->selection.is_floating;
    if (ImGui::MenuItem(ICON_MD_CONTENT_CUT " Cut", "Cmd/Ctrl+X", false,
                        has_selection)) {
      CutToSystemClipboard();
    }
    if (ImGui::MenuItem(ICON_MD_CONTENT_COPY " Copy", "Cmd/Ctrl+C")) {
      CopyToSystemClipboard();
    }
    if (ImGui::MenuItem(ICON_MD_CONTENT_PASTE " Paste", "Cmd/Ctrl+V")) {
      PasteFromSystemClipboard();
    }
    if (ImGui::MenuItem(ICON_MD_DELETE " Clear Selection", "Del", false,
                        has_selection)) {
      ClearSelectedPixels();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_MD_SELECT_ALL " Select All", "Cmd/Ctrl+A", false,
                        !state_->selection.is_floating)) {
      SelectAllCanvas();
    }
    if (ImGui::MenuItem(ICON_MD_DESELECT " Deselect", "Cmd/Ctrl+D", false,
                        has_selection)) {
      state_->selection.Clear();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_MD_FLIP " Flip Horizontal", "Shift+H")) {
      TransformFlipHorizontal();
    }
    if (ImGui::MenuItem(ICON_MD_FLIP " Flip Vertical", "Shift+V")) {
      TransformFlipVertical();
    }
    if (ImGui::MenuItem(ICON_MD_ROTATE_RIGHT " Rotate 90° CW", "Shift+R")) {
      TransformRotate90CW();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_MD_SWAP_HORIZ " Swap Color IDs...")) {
      request_swap_colors_popup_ = true;
    }
    if (ImGui::MenuItem(ICON_MD_CENTER_FOCUS_STRONG " Zoom Fit")) {
      RequestActiveFit();
    }
    ImGui::EndPopup();
  }
  if (request_swap_colors_popup_) {
    ImGui::OpenPopup("Swap color IDs");
    request_swap_colors_popup_ = false;
  }
  DrawSwapColorsPopup();
}

ImVec2 PixelEditorPanel::ScreenToPixel(ImVec2 screen_pos) {
  const float zoom = ActiveZoom();
  float px = (screen_pos.x - ActiveCanvas().zero_point().x) / zoom;
  float py = (screen_pos.y - ActiveCanvas().zero_point().y) / zoom;
  return ImVec2(px, py);
}

ImVec2 PixelEditorPanel::PixelToScreen(int x, int y) {
  const float zoom = ActiveZoom();
  return ImVec2(ActiveCanvas().zero_point().x + x * zoom,
                ActiveCanvas().zero_point().y + y * zoom);
}

std::array<uint16_t, 16> PixelEditorPanel::BuildPresetPalette(int preset_index,
                                                              int bpp) const {
  std::array<uint16_t, 16> pal{};
  const int max_colors = 1 << std::clamp(bpp, 2, 4);
  for (int i = 0; i < 16; ++i) {
    const int level = i * 31 / std::max(1, max_colors - 1);
    pal[i] = static_cast<uint16_t>(std::min(level, 31) * 0x421);
  }
  if (!state_->game_data || preset_index == 4)
    return pal;
  const char* group_name = preset_index == 0   ? "ow_main"
                           : preset_index == 1 ? "dungeon_main"
                           : preset_index == 2 ? "sprites_aux1"
                                               : "armors";
  const auto* group = state_->game_data->palette_groups.get_group(group_name);
  if (!group || group->empty())
    return pal;
  const auto& src = group->palette_ref(0);
  pal[0] = 0;
  for (int i = 1; i < 16 && static_cast<size_t>(i - 1) < src.size(); ++i) {
    const size_t src_idx =
        (preset_index == 3 && static_cast<size_t>(i) < src.size())
            ? static_cast<size_t>(i)
            : static_cast<size_t>(i - 1);
    pal[i] = src[src_idx].snes();
  }
  return pal;
}

void PixelEditorPanel::DrawNewGraphicModal() {
  if (open_new_graphic_modal_) {
    ImGui::OpenPopup("New Graphic");
    open_new_graphic_modal_ = false;
    new_graphic_status_.clear();
    new_graphic_status_is_error_ = false;
  }
  ImGui::SetNextWindowSize(ImVec2(540, 400), ImGuiCond_FirstUseEver);
  if (!ImGui::BeginPopupModal("New Graphic", nullptr,
                              ImGuiWindowFlags_NoSavedSettings)) {
    return;
  }
  ImGui::TextWrapped(
      "%s", tr("Start a new 2/3/4bpp graphic asset, jump straight to a free "
               "ROM sheet or 16x16 block, or import an image."));
  ImGui::Separator();

  if (ImGui::BeginTabBar("##NewGraphicTabs")) {
    if (ImGui::BeginTabItem(tr("New Scratch / Custom Asset"))) {
      ImGui::InputText(tr("Asset name"), &new_graphic_name_);
      ImGui::SliderInt(tr("Bit depth"), &new_graphic_bpp_, 2, 4, "%d bpp");
      const char* presets[] = {"Overworld Main", "Dungeon Main", "Sprite Aux 1",
                               "Link Armor (4bpp)", "Grayscale"};
      ImGui::Combo(tr("Starter palette"), &new_graphic_palette_preset_, presets,
                   IM_ARRAYSIZE(presets));
      const auto preview_pal =
          BuildPresetPalette(new_graphic_palette_preset_, new_graphic_bpp_);
      const int max_colors = 1 << new_graphic_bpp_;
      for (int i = 0; i < max_colors; ++i) {
        if (i > 0)
          ImGui::SameLine(0.0f, 3.0f);
        const uint16_t c = preview_pal[i];
        const ImVec4 col((c & 31) / 31.0f, ((c >> 5) & 31) / 31.0f,
                         ((c >> 10) & 31) / 31.0f, 1.0f);
        ImGui::ColorButton(absl::StrFormat("##NewPalPreview%d", i).c_str(), col,
                           ImGuiColorEditFlags_NoTooltip, ImVec2(20, 20));
      }
      ImGui::Spacing();
      {
        gui::DisabledScope no_scratch(scratch_view_ == nullptr);
        if (ImGui::Button(ICON_MD_BRUSH " Create & Edit in Pixel Editor")) {
          const auto st = scratch_view_->CreateBlankAsset(
              new_graphic_name_, new_graphic_bpp_, preview_pal, "New Graphic");
          if (st.ok()) {
            state_->OpenScratchAssetInPixelEditor(scratch_view_->selected_id());
            ImGui::CloseCurrentPopup();
          } else {
            new_graphic_status_ = std::string(st.message());
            new_graphic_status_is_error_ = true;
          }
        }
      }
      if (!scratch_view_) {
        ImGui::TextDisabled(
            tr("Scratch library is unavailable in this standalone view."));
      }
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(tr("Free ROM Slot"))) {
      const std::optional<zelda3::GfxSheetInventory>* inv =
          inventory_getter_ ? &inventory_getter_() : nullptr;
      if (!inv || !inv->has_value()) {
        ImGui::TextDisabled(
            tr("Load a ROM to inspect unreferenced sheets and free 16x16 "
               "blocks."));
      } else {
        if (ImGui::BeginTable("##FreeRomSlotsTable", 4,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_ScrollY,
                              ImVec2(0, 220))) {
          ImGui::TableSetupColumn(tr("Sheet"), ImGuiTableColumnFlags_WidthFixed,
                                  64);
          ImGui::TableSetupColumn(tr("Status"),
                                  ImGuiTableColumnFlags_WidthFixed,
                                  gui::ScaledPx(100));
          ImGui::TableSetupColumn(tr("Free 16x16"));
          ImGui::TableSetupColumn(tr("Action"),
                                  ImGuiTableColumnFlags_WidthFixed,
                                  gui::ScaledPx(76));
          ImGui::TableHeadersRow();
          const auto& sheets = (*inv)->sheets;
          for (size_t i = 0; i < sheets.size(); ++i) {
            const auto& entry = sheets[i];
            if (entry.reserved)
              continue;
            const auto free_blocks = entry.FreeBlocks();
            if (!entry.unreferenced && free_blocks.empty())
              continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("0x%02X", static_cast<unsigned>(i));
            ImGui::TableNextColumn();
            if (entry.unreferenced) {
              ImGui::TextColored(gui::GetSuccessColor(), "Unreferenced");
            } else {
              ImGui::TextDisabled("Has free space");
            }
            ImGui::TableNextColumn();
            ImGui::Text("%zu / 16 blocks", free_blocks.size());
            ImGui::TableNextColumn();
            gui::IdScope row_scope(static_cast<int>(i));
            if (ImGui::SmallButton(tr("Open"))) {
              state_->SelectSheet(static_cast<uint16_t>(i));
              state_->requested_sheet_tab = static_cast<uint16_t>(i);
              if (!free_blocks.empty()) {
                const int blk = free_blocks.front();
                const uint16_t tile_idx =
                    static_cast<uint16_t>((blk / 8) * 32 + (blk % 8) * 2);
                state_->HighlightTile(static_cast<uint16_t>(i), tile_idx,
                                      "Free 16x16 block", 5.0);
              }
              ImGui::CloseCurrentPopup();
            }
          }
          ImGui::EndTable();
        }
      }
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(tr("Import PNG / BIN"))) {
      if (ImGui::Button(ICON_MD_CONTENT_PASTE " Paste PNG from Clipboard")) {
        PasteFromSystemClipboard();
        ImGui::CloseCurrentPopup();
      }
      HOVER_HINT(
          "Paste an image from the system clipboard as a floating layer");
      if (toggle_panel_) {
        if (ImGui::Button(ICON_MD_IMAGE " Open Image Importer Panel")) {
          if (!panel_visible_ || !panel_visible_("graphics.image_import")) {
            toggle_panel_("graphics.image_import");
          }
          ImGui::CloseCurrentPopup();
        }
      }
      if (scratch_view_) {
        if (ImGui::Button(ICON_MD_FILE_UPLOAD
                          " Import 64-Tile BIN into Pixel Editor")) {
          const auto path = util::FileDialogWrapper::ShowOpenFileDialog();
          if (!path.empty()) {
            const auto st = scratch_view_->ImportBin(path, new_graphic_bpp_, 0);
            if (st.ok()) {
              state_->OpenScratchAssetInPixelEditor(
                  scratch_view_->selected_id());
              ImGui::CloseCurrentPopup();
            } else {
              new_graphic_status_ = std::string(st.message());
              new_graphic_status_is_error_ = true;
            }
          }
        }
      }
      ImGui::EndTabItem();
    }

    ImGui::EndTabBar();
  }

  if (!new_graphic_status_.empty()) {
    ImGui::TextColored(new_graphic_status_is_error_ ? gui::GetErrorColor()
                                                    : gui::GetInfoColor(),
                       "%s", new_graphic_status_.c_str());
  }
  ImGui::Separator();
  if (ImGui::Button(tr("Close"))) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void PixelEditorPanel::DrawEmbeddedSurface() {
  // Compact host: tools + canvas + status, no sheet tabs or source split.
  show_source_preview_ = false;
  {
    gui::StyleVarGuard spacing_guard(
        ImGuiStyleVar_ItemSpacing, ImVec2(4, ImGui::GetStyle().ItemSpacing.y));
    DrawToolbar();
  }
  ImGui::Separator();
  DrawColorPicker();
  ImGui::BeginChild("##EmbeddedPixelCanvas", ImVec2(0, 0), ImGuiChildFlags_None,
                    ImGuiWindowFlags_HorizontalScrollbar);
  // Reuse the ordinary canvas path with a single open sheet.
  if (state_->open_sheets.empty())
    state_->open_sheets.insert(state_->current_sheet_id);
  DrawCanvas();
  ImGui::EndChild();
  DrawStatusBar();
}

}  // namespace editor
}  // namespace yaze
