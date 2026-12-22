#include "app/editor/overworld/overworld_editor.h"

#include <array>
#include <cmath>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/minish_canvas_controls.h"
#include "app/editor/overworld/surface_binding.h"
#include "app/editor/overworld/surface_canvas_controls.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/canvas/canvas_pipelines.h"
#include "app/gui/core/style.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/expanded_overworld_terrain_source.h"

namespace yaze::editor {

bool OverworldEditor::MinishAvailable() const {
  return rom_ && rom_->is_loaded() && overworld_.is_loaded() &&
         !overworld_.is_lyra_preview() && game_data_ &&
         MinishTerrain::Available(
             TerrainProject(), game_data_->gfx_sheet_window &&
                                   game_data_->gfx_sheet_window->FindMinishArea(
                                       zelda3::kMinishFirstArea));
}

// Keep host selection independent of both map navigation and the layout.
int OverworldEditor::OverlayHostFor(int slot, int preferred) const {
  const auto matches = [&](int i) {
    auto* map = overworld_.overworld_map(i);
    return map && overlays_->Canonical(int(map->render_subscreen_overlay()) -
                                       0x90) == slot;
  };
  int host = preferred;
  if (!matches(host)) {
    // Known representative hosts used by the paired renderer. Recheck
    // assignments, since the author can change them between sessions.
    static constexpr std::array<int, 16> hosts = {
        -1, 0x18, -1, 0x88, 0x87, 4,    0xb2, 0x80,
        -1, -1,   -1, -1,   -1,   0x80, 0x18, 0x1e};
    host = hosts[slot];
    if (host < 0 || !matches(host)) {
      host = -1;
      for (int i = 0; i < overworld_.materialized_map_count(); ++i)
        if (matches(i)) {
          host = i;
          break;
        }
    }
  }
  return host < 0 ? (0x90 + slot) : host;
}

void OverworldEditor::EnterMinish(bool bg) {
  CloseSubscreenWorkspace();
  if (!MinishAvailable())
    return;
  SuspendCanvasInteraction();
  if (canvas_renderer_)
    canvas_renderer_->annotation_tool().Stop();
  if (bg && PlanningArt())
    LeavePlanArt(/*paused_for_terrain=*/true);
  LeaveMinish();
  bg_active_ = bg;
  minish_canvas_.SetWheelZoomEnabled(true);
  minish_canvas_.GetConfig().is_draggable = false;
  minish_status_ = absl::OkStatus();
  if (bg) {
    // A dormant host can have changed palette, bank or tile definitions
    // while another surface was active. Resolve each once on re-entry.
    for (auto& atlas : overlay_atlases_)
      atlas.source = -1;
    if (!overlays_) {
      overlays_ = std::make_unique<MinishTerrain>();
      minish_status_ =
          overlays_->LoadOverlays(*rom_, overworld_.tiles32_unique(),
                                  TerrainProject()->overlay_terrain);
    }
    if (auto* host = overworld_.overworld_map(current_map_)) {
      int slot =
          overlays_->Canonical(int(host->render_subscreen_overlay()) - 0x90);
      if (slot >= 0)
        overlays_->Select(slot);
    }
    before_bg_mode_ = current_mode;
    current_mode = EditingMode::DRAW_TILE;
    bg_map_ = bg_world_ = 0;
    minish_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
    minish_canvas_.SetClampRectToLocalMaps(false);
    CanvasNavigationContext context;
    context.ow_map_canvas = &minish_canvas_;
    context.current_mode = &current_mode;
    context.current_world = &bg_world_;
    context.current_map = &bg_map_;
    context.content_size = minish::OverlayBoard(*overlays_).Size(1.f);
    bg_navigation_ = {};
    bg_navigation_.Initialize(context, {});
    if (tile_painting_)
      tile_painting_->SetTargetContext(&minish_canvas_, &bg_world_, &bg_map_,
                                       /*transfer_selection=*/true);
    if (canvas_renderer_)
      canvas_renderer_->MarkTile16SelectorOrderDirty();
  } else if (!minish_) {
    minish_session_ = std::make_shared<int>(0);
    minish_ = std::make_unique<MinishTerrain>();
    minish_status_ = minish_->Load(TerrainProject()->minish_terrain);
  }
  ++selection_revision_;
  minish_active_ = true;
  minish_fit_ = true;
  minish_atlas_look_.reset();
  hovered_map_ = -1;
}

void OverworldEditor::LeaveMinish() {
  if (!minish_active_)
    return;
  if (bg_active_) {
    if (tile_painting_) {
      tile_painting_->SuspendCanvasGestures();
      if (IsSplitView()) {
        const auto pane = split_view_.active_pane();
        auto& target = split_view_.mutable_pane(pane);
        tile_painting_->SetTargetContext(&split_pane_canvas(pane),
                                         &target.world, &target.map_id, true);
      } else {
        tile_painting_->SetTargetContext(&ow_map_canvas_, &current_world_,
                                         &current_map_, true);
      }
    }
    current_mode = before_bg_mode_;
  }
  Surface()->Finish();
  if (!minish_status_.ok()) {
    if (bg_active_)
      overlays_.reset();
    else
      minish_.reset();
  }
  bg_active_ = false;
  minish_active_ = minish_painting_ = false;
  if (bg_graphics_ >= 0) {
    bg_graphics_ = -1;
    bg_serial_ = 0;
    if (all_gfx_loaded_ && overworld_.is_loaded() &&
        !tile16_editor_.has_pending_changes()) {
      SyncTile16EditorWorldBinding();
      status_ = RefreshTile16Blockset();
    }
  }
  if (canvas_renderer_)
    canvas_renderer_->MarkTile16SelectorOrderDirty();
}

void OverworldEditor::ResetMinish() {
  LeaveMinish();
  CloseSubscreenWorkspace();
  minish_session_.reset();
  minish_graphics_error_.clear();
  overlays_.reset();
  for (auto& atlas : overlay_atlases_) {
    if (atlas.tiles.is_active())
      gfx::Arena::Get().RetireBitmap(atlas.tiles);
    atlas.host = atlas.source = -1;
  }
  minish_.reset();
  minish_copy_error_.clear();
  minish_atlas_look_.reset();
  if (minish_atlas_.is_active())
    gfx::Arena::Get().RetireBitmap(minish_atlas_);
  minish_status_ = absl::OkStatus();
}

absl::StatusOr<zelda3::OverworldMap> OverworldEditor::ResolveMinishGraphics() {
  if (bg_active_ || !MinishActive() || !minish_ || !minish_->page())
    return absl::FailedPreconditionError("Select a Minish page first");
  return ResolveMinishLook(minish_->page()->look);
}

absl::StatusOr<zelda3::OverworldMap> OverworldEditor::ResolveMinishLook(
    const MinishTerrain::Look& look) {
  // Use the native terrain palette/group resolver on a copy. Its template
  // map belongs to Light World, so bind any window sheets explicitly.
  core::LyraMapProperties props;
  props.graphics_sheets = look.sheets;
  props.palette_set = look.palette_set;
  props.main_palette = look.main_palette;
  props.animated_sheet = look.animated;
  ASSIGN_OR_RETURN(auto assets,
                   zelda3::ResolveLyraMapAssets(overworld_, props, game_state_,
                                                look.dark ? 0x40 : 0));
  auto& source = assets.source;
  source.SetGraphicsPreview({});
  source.SetGraphicsDisplayOverride({});
  std::map<uint16_t, std::vector<uint8_t>> sheets;
  constexpr auto world = zelda3::GfxSheetWindowWorld::kMinish;
  for (int i = 0; i <= 8; ++i) {
    const auto id =
        i == 8 ? source.animated_sheet() : source.static_graphics(i);
    if (i < 8 && look.sheets[i] != 0xff && id != look.sheets[i])
      return absl::FailedPreconditionError(absl::StrFormat(
          "Slot %d needs custom sheet $%02X.", i, look.sheets[i]));
    const auto& window = game_data_->gfx_sheet_window;
    bool scoped = window && window->ContainsSheet(id);
    if (!window) {
      for (size_t w = 0; w < zelda3::kGfxSheetWindowMaxWorlds; ++w)
        scoped |= game_data_->HasSourceWorldSheetForWorld(
            id, static_cast<zelda3::GfxSheetWindowWorld>(w));
    }
    if (id == 0xff || !scoped)
      continue;
    const auto pixels = game_data_->GraphicsSheetPixels(id, world);
    const bool sourced =
        game_data_->gfx_sheet_window
            ? game_data_->gfx_sheet_window->world_count >
                      static_cast<int>(world) &&
                  game_data_->gfx_sheet_window->ContainsSheet(id) &&
                  game_data_->HasGraphicsSheetForWorld(id, world) &&
                  !game_data_->IsUnclaimedGraphicsSheetForWorld(id, world)
            : game_data_->HasSourceWorldSheetForWorld(id, world) &&
                  game_data_
                          ->source_world_sheet_pixels[static_cast<size_t>(
                              world)]
                          .at(id)
                          .size() == 0x1000u;
    if (!sourced || pixels.size() != 0x1000)
      return absl::FailedPreconditionError(
          i == 8 ? absl::StrFormat("Animated sheet $%02X is unavailable.", id)
                 : absl::StrFormat("Slot %d needs Minish sheet $%02X.", i, id));
    sheets[id].assign(pixels.begin(), pixels.end());
  }
  source.SetGraphicsSheetOverrides(std::move(sheets));
  RETURN_IF_ERROR(source.BuildTileset());
  return std::move(source);
}

absl::Status OverworldEditor::RefreshOverlayAtlas(int slot) {
  auto& atlas = overlay_atlases_[slot];
  auto refresh = [this](int id) -> absl::Status {
    RETURN_IF_ERROR(overworld_.EnsureMapBuilt(id));
    const auto* map = overworld_.overworld_map(id);
    if (map && map->SourceSheetsChanged() && map_refresh_) {
      ForceRefreshGraphics(id);
      map_refresh_->RefreshChildMapOnDemand(id);
      map = overworld_.overworld_map(id);
    }
    if (!map || map->SourceSheetsChanged())
      return absl::FailedPreconditionError(
          "Refresh the subscreen graphics before painting.");
    return absl::OkStatus();
  };
  // Read the overlay's own Map32 stream. The host supplies only a palette
  // and a graphics bank, including resident Cove and Lyra overrides.
  atlas.host = OverlayHostFor(slot, current_map_);
  const auto binding = overworld_.SubscreenBinding(atlas.host);
  const int source_id =
      binding.graphics_source >= 0 &&
              overlays_->Canonical(int(binding.overlay_id) - 0x90) == slot
          ? binding.graphics_source
          : atlas.host;
  // The normal terrain LRU holds eight built maps. An overlay atlas owns its
  // pixels independently. Requiring all nine hosts to stay built evicts a
  // different one every frame and retires textures before they can be drawn.
  const auto* source = overworld_.overworld_map(source_id);
  if (source && atlas.source == source_id && atlas.tiles.is_active() &&
      atlas.serial == source->bitmap_serial() &&
      (!source->is_built() || !source->SourceSheetsChanged()))
    return absl::OkStatus();
  RETURN_IF_ERROR(refresh(source_id));
  source = overworld_.overworld_map(source_id);
  if (!source || source->current_tile16_blockset().size() != 128 * 8192)
    return absl::FailedPreconditionError("Subscreen graphics unavailable");

  auto palette = source->current_palette();
  for (size_t i = 0; i < palette.size(); ++i)
    if (zelda3::IsOverworldBackdropPixel(i))
      palette[i].set_transparent(true);
  auto& arena = gfx::Arena::Get();
  if (atlas.tiles.is_active())
    arena.RetireBitmap(atlas.tiles);
  atlas.tiles.Create(128, 8192, 8, source->current_tile16_blockset());
  atlas.tiles.SetPalette(palette);
  arena.QueueTextureCommand(gfx::Arena::TextureCommandType::CREATE,
                            &atlas.tiles);
  atlas.source = source_id;
  atlas.serial = source->bitmap_serial();
  return absl::OkStatus();
}

absl::Status OverworldEditor::RefreshMinishAtlas() {
  if (bg_active_)
    return RefreshOverlayAtlas(overlays_->index());
  if (!MinishActive() || !minish_ || !minish_->page())
    return absl::FailedPreconditionError("Select a Minish page first");
  const auto& look = minish_->page()->look;
  if (minish_atlas_look_ == look && minish_atlas_.is_active())
    return absl::OkStatus();

  ASSIGN_OR_RETURN(auto source, ResolveMinishGraphics());
  const size_t count = overworld_.tiles16().size();
  RETURN_IF_ERROR(source.BuildTiles16Gfx(*overworld_.mutable_tiles16(), count));
  const auto& blockset = source.current_tile16_blockset();
  const int height = ((count + 7) / 8) * 16;
  if (height == 0 || blockset.size() < 128u * height)
    return absl::DataLossError("Incomplete Minish Tile16 graphics");
  gfx::Arena::Get().RetireBitmap(minish_atlas_);
  minish_atlas_.Create(
      128, height, 8,
      std::vector<uint8_t>(blockset.begin(), blockset.begin() + 128 * height));
  minish_atlas_.SetPalette(source.current_palette());
  gfx::Arena::Get().QueueTextureCommand(gfx::Arena::TextureCommandType::CREATE,
                                        &minish_atlas_);
  minish_atlas_look_ = look;
  return absl::OkStatus();
}

void OverworldEditor::DrawMinishProperties() {
  if (!MinishActive())
    return;
  if (bg_active_) {
    const int slot = Surface()->index();
    ImGui::Text("Subscreen %s", minish::OverlayLabel(*Surface(), slot).c_str());
    const auto& atlas = overlay_atlases_[slot];
    if (atlas.source >= 0)
      ImGui::TextDisabled("Graphics $%02X", atlas.source);
    ImGui::TextWrapped(
        "Save keeps a project draft. These shared tiles leave terrain intact.");
    return;
  }
  ImGui::Text("Minish World  $%02X", minish_->map_id());
  if (!minish_->page()) {
    ImGui::TextDisabled("Choose or create a page on the canvas.");
    return;
  }
  auto look = minish_->page()->look;
  ImGui::Checkbox("Dark World", &look.dark);
  ImGui::SeparatorText("Palettes and sheets");
  auto byte = [](const char* label, uint8_t& value) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
    ImGui::InputScalar(label, ImGuiDataType_U8, &value, nullptr, nullptr,
                       "%02X",
                       ImGuiInputTextFlags_CharsHexadecimal |
                           ImGuiInputTextFlags_EnterReturnsTrue);
  };
  byte("Main palette", look.main_palette);
  byte("Palette set", look.palette_set);
  byte("Animated sheet", look.animated);
  for (int i = 0; i < 8; ++i)
    byte(absl::StrFormat("Sheet %d", i).c_str(), look.sheets[i]);
  if (look != minish_->page()->look)
    minish_->SetLook(look);
  ImGui::TextWrapped(
      "Hex IDs. FF inherits a default sheet. DF through FE use Minish graphics "
      "in both worlds.");
}

absl::Status OverworldEditor::ResolveMinishPlan(plan_art::SurfacePlane& out) {
  if (bg_active_ || !minish_ || !minish_status_.ok() || !MinishActive() ||
      !minish_->page())
    return absl::FailedPreconditionError("Select a page and finish painting.");
  auto resolved = ResolveMinishGraphics();
  if (!resolved.ok()) {
    minish_visual_revision_.clear();
    minish_atlas_look_.reset();
    return resolved.status();
  }
  const auto& map = *resolved;
  // Same sheet number may now contain different pixels. Compare the resolved
  // graphics and every definition shown by the picker. A terrain stroke only
  // changes the page cells, so it must not recreate the atlas.
  std::string visual(
      reinterpret_cast<const char*>(map.current_graphics().data()),
      map.current_graphics().size());
  const auto append = [&](uint16_t word) {
    visual.push_back(static_cast<char>(word & 255));
    visual.push_back(static_cast<char>(word >> 8));
  };
  for (const auto& color : map.current_palette())
    append(color.snes());
  for (const auto& def : overworld_.tiles16())
    for (const auto& tile : def.tiles_info)
      append(gfx::TileInfoToWord(tile));
  if (visual != minish_visual_revision_) {
    minish_visual_revision_ = std::move(visual);
    minish_atlas_look_.reset();
  }
  ASSIGN_OR_RETURN(
      out, plan_art::BindMinishPage(*minish_, map, overworld_.tiles16()));
  return absl::OkStatus();
}

void OverworldEditor::DrawOverlayCanvas() {
  if (!minish_status_.ok() || !overlays_->page()) {
    ImGui::TextWrapped("%s", minish_status_.ok()
                                 ? "No subscreen maps available"
                                 : minish_status_.ToString().c_str());
    return;
  }
  auto& doc = *overlays_;
  const minish::OverlayBoard board(doc);
  const auto space = ImGui::GetContentRegionAvail();
  const float bar = ImGui::GetStyle().ScrollbarSize;
  if (space.x <= bar || space.y <= bar)
    return;
  if (minish_fit_) {
    minish_canvas_.SetGlobalScale(board.Fit({space.x - bar, space.y - bar}));
    ImGui::SetNextWindowScroll({0, 0});
    minish_fit_ = false;
  }
  gui::CanvasFrameOptions opts;
  opts.canvas_size = board.Size(1.f);
  opts.draw_context_menu = opts.render_popups = opts.use_child_window = false;
  opts.draw_grid = true;
  opts.draw_overlay = true;
  minish_canvas_.SetGridEnabled(ow_map_canvas_.GetConfig().enable_grid);
  minish_canvas_.GetConfig().grid_step = ow_map_canvas_.GetGridStep();
  gui::BeginNoPadding();
  bg_navigation_.BeginCanvasViewport();
  ImGui::BeginChild("##SubscreenMaps", space, ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar |
                        ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                        ImGuiWindowFlags_NoScrollWithMouse);
  minish_canvas_.set_scrolling({0, 0});
  auto rt = gui::BeginCanvas(minish_canvas_, opts);
  gui::EndNoPadding();
  bg_navigation_.EndCanvasViewport(rt.hovered);

  const ImVec2 start(rt.canvas_p0.x + rt.scrolling.x,
                     rt.canvas_p0.y + rt.scrolling.y);
  const int hovered =
      rt.hovered ? board.At(ImGui::GetMousePos(), start, rt.scale) : -1;
  const int prior = doc.index();
  for (int i = 0; i < board.count; ++i) {
    const int slot = board.slots[i];
    const auto origin = board.Origin(i, start, rt.scale);
    const ImVec2 end(origin.x + board.kPage * rt.scale,
                     origin.y + board.kPage * rt.scale);
    if (!ImGui::IsRectVisible(origin, end))
      continue;
    const auto ready = RefreshOverlayAtlas(slot);
    const auto& atlas = overlay_atlases_[slot];
    if (!ready.ok() || !atlas.tiles.texture()) {
      if (!ready.ok())
        rt.draw_list->AddText(origin, ImGui::GetColorU32(ImGuiCol_TextDisabled),
                              ready.message().data());
      continue;
    }
    if (hovered == slot && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                            ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
      bg_map_ = (i / board.columns) * kOverworldGridCols + i % board.columns;
      if (slot != doc.index())
        doc.Select(slot);
    }
    minish::TileView view{rt.draw_list,
                          (ImTextureID)(intptr_t)atlas.tiles.texture(),
                          static_cast<int>(atlas.tiles.height()),
                          static_cast<int>(overworld_.tiles16().size()),
                          origin,
                          rt.scale,
                          hovered == slot,
                          false};
    view.Draw(*doc.PageAt(slot));
  }
  // Use the same graphics, collision labels, and definition editor as the
  // picker. Binding a source must not navigate the real world or lose a draft.
  auto& selected = overlay_atlases_[doc.index()];
  if (selected.source >= 0 && all_gfx_loaded_ && map_refresh_ &&
      (bg_graphics_ != selected.source || bg_serial_ != selected.serial) &&
      !tile16_editor_.has_pending_changes()) {
    bg_graphics_ = selected.source;
    SyncTile16EditorWorldBinding();
    status_ = RefreshTile16Blockset();
    if (status_.ok())
      bg_serial_ = selected.serial;
  }
  if (canvas_renderer_)
    canvas_renderer_->DrawSubscreenTileHighlights();
  if (current_mode == EditingMode::DRAW_TILE ||
      current_mode == EditingMode::FILL_TILE)
    CheckForOverworldEdits();
  if (doc.index() != prior) {
    ++selection_revision_;
    if (canvas_renderer_)
      canvas_renderer_->MarkTile16SelectorOrderDirty();
  }
  gui::EndCanvas(minish_canvas_, rt, opts);
  ImGui::EndChild();
}

void OverworldEditor::DrawMinishCanvas() {
  if (!MinishActive())
    return;
  if (bg_active_)
    return DrawOverlayCanvas();
  auto& d = *Surface();
  ImGui::PushID("MinishTerrain");
  if (ImGui::GetContentRegionAvail().x > 24 * ImGui::GetFontSize())
    ImGui::SameLine();
  const int old_page = d.index();
  minish::DrawPagePicker(d, minish_painting_, minish_copy_error_);
  if (d.index() == 0)
    ImGui::TextUnformatted("Shrine of Wisdom");
  if (old_page != d.index()) {
    // Never let an in-flight sketch become a terrain stroke on another page.
    minish_graphics_error_.clear();
    if (PlanningArt())
      ResetSurfaceSketch();
  }
  surface_canvas::DraftStatus(/*project=*/true, d.dirty());
  if (!minish_status_.ok()) {
    ImGui::TextWrapped("%s", minish_status_.ToString().c_str());
    ImGui::PopID();
    return;
  }
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  auto button = [right](const char* label) {
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
            ImGui::CalcTextSize(label, nullptr, true).x +
            ImGui::GetStyle().FramePadding.x * 2 <=
        right)
      ImGui::SameLine();
    return ImGui::Button(label);
  };
  if (!PlanningArt())
    minish::DrawHistory(d);
  if (!d.page()) {
    const auto& window = game_data_->gfx_sheet_window;
    minish::DrawEmptyPage(
        d, *rom_, window ? window->FindMinishArea(d.map_id()) : nullptr,
        [this] { return overworld_.tiles32_unique(); }, minish_copy_error_);
    ImGui::PopID();
    return;
  }
  const auto panel = [&](const char* label, const char* id) {
    if (auto* wm = dependencies_.window_manager; wm && button(label)) {
      wm->ToggleWindow(wm->GetActiveSessionId(), id);
    }
  };
  panel("Tile16", OverworldPanelIds::kTile16Selector);
  panel("Properties", OverworldPanelIds::kMapProperties);
  if (ImGui::GetItemRectMax().x + 5 * ImGui::GetFontSize() < right)
    ImGui::SameLine();
  ImGui::Checkbox("Grid", &minish_grid_);
  if (button("-##Zoom"))
    minish_canvas_.ZoomOut();
  if (button("1:1"))
    ResetOverworldView();
  if (button("+##Zoom"))
    minish_canvas_.ZoomIn();
  if (button("Fit"))
    minish_fit_ = true;
  if (button("Export PNG"))
    OpenPngExportDialog(OverworldPngExportTarget::kMinishWorld);
  plan_art::SurfacePlane plane{};
  const bool bound = ResolveMinishPlan(plane).ok();
  if (bound) {
    SyncArtPlan(&plane.target);
  } else {
    if (minish_visual_revision_.empty())
      minish_atlas_look_.reset();
    if (PlanningArt()) {
      ImGui::TextWrapped("Drawing paused. Open Plan Art to recover.");
      ImGui::PopID();
      return;
    }
  }
  const bool planning = PlanningArt();
  if (planning) {
    minish_painting_ = false;
    d.Finish();
  }
  const auto ready = RefreshMinishAtlas();
  if (!ready.ok() || !SurfaceAtlas().texture()) {
    if (!ready.ok())
      ImGui::TextWrapped("%s", ready.ToString().c_str());
    else
      ImGui::TextDisabled("Preparing tiles…");
    ImGui::PopID();
    return;
  }
  if (!planning) {
    ImGui::Text("Tile $%03X", current_tile16_);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Drag to paint. Right-click to pick.");
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
            ImGui::GetFontSize() * 6 <=
        right)
      ImGui::SameLine();
  }
  {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
    ImGui::Combo("##MinishQuadrant", &minish_quadrant_,
                 "Top left\0Top right\0Bottom left\0Bottom right\0");
    if (button("Open in Graphics")) {
      const auto result = OpenMinishGraphics(current_tile16_, minish_quadrant_);
      minish_graphics_error_ = result.ok() ? "" : std::string(result.message());
      if (result.ok()) {
        ImGui::PopID();
        return;
      }
    }
    if (!minish_graphics_error_.empty())
      ImGui::TextWrapped("%s", minish_graphics_error_.c_str());
  }
  if (minish_fit_) {
    const auto space = ImGui::GetContentRegionAvail();
    minish_canvas_.SetGlobalScale(
        std::clamp((std::min(space.x, space.y) - 24.f) / 512.f, 0.25f, 4.f));
    minish_canvas_.set_scrolling(ImVec2(0, 0));
    minish_fit_ = false;
  }
  ImGui::BeginChild("##PageCanvas", ImVec2(0, 0), ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);
  gui::CanvasFrameOptions opts;
  opts.canvas_size = ImVec2(512, 512);
  opts.draw_grid = opts.draw_overlay = opts.draw_context_menu =
      opts.render_popups = false;
  auto rt = gui::BeginCanvas(minish_canvas_, opts);
  const ImVec2 origin(rt.canvas_p0.x + rt.scrolling.x,
                      rt.canvas_p0.y + rt.scrolling.y);
  const minish::TileView view{rt.draw_list,
                              (ImTextureID)(intptr_t)SurfaceAtlas().texture(),
                              static_cast<int>(SurfaceAtlas().height()),
                              static_cast<int>(overworld_.tiles16().size()),
                              origin,
                              rt.scale,
                              rt.hovered && !planning,
                              minish_grid_};
  if (auto picked =
          minish::DrawTiles(d, view, minish_painting_, current_tile16_,
                            planning ? nullptr : selection_brush())) {
    ClearSelectionBrush();
    current_tile16_ = *picked;
  }
  if (planning && bound)
    DrawSurfacePlanCanvas(rt, plane);
  gui::EndCanvas(minish_canvas_, rt, opts);
  ImGui::EndChild();
  ImGui::PopID();
}

}  // namespace yaze::editor
