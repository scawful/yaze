#include "app/editor/overworld/overworld_editor.h"

#include <cmath>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/minish_canvas_controls.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/canvas/canvas_pipelines.h"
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
void OverworldEditor::ChooseOverlayHost(int preferred) {
  const int slot = overlays_->index();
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
  bg_host_ = host < 0 ? (0x90 + slot) : host;
  host_preview_ = 0;
  if (host >= 0) {
    const auto* map = overworld_.overworld_map(host);
    const auto* entry = overworld_.oosv_header_ptr()->FindEntry(
        map->render_subscreen_overlay());
    const bool below = entry && map->subscreen_layer_placement() ==
                                    zelda3::SubscreenLayerPlacement::kAuto
                           ? entry->profile.is_backdrop_only()
                           : map->effective_subscreen_is_background();
    host_preview_ = below ? 2 : 1;
  }
}

void OverworldEditor::EnterMinish(bool bg) {
  if (!MinishAvailable())
    return;
  SuspendCanvasInteraction();
  if (canvas_renderer_)
    canvas_renderer_->annotation_tool().Stop();
  LeaveMinish();
  bg_active_ = bg;
  minish_status_ = absl::OkStatus();
  if (bg) {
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
      if (minish_status_.ok())
        ChooseOverlayHost(current_map_);
    }
  } else if (!minish_) {
    minish_ = std::make_unique<MinishTerrain>();
    minish_status_ = minish_->Load(TerrainProject()->minish_terrain);
  }
  bg_atlas_host_ = -1;
  minish_active_ = true;
  minish_fit_ = true;
  minish_atlas_look_.reset();
  hovered_map_ = -1;
}

void OverworldEditor::LeaveMinish() {
  if (!minish_active_)
    return;
  Surface()->Finish();
  if (!minish_status_.ok()) {
    if (bg_active_)
      overlays_.reset();
    else
      minish_.reset();
  }
  bg_active_ = false;
  minish_active_ = minish_painting_ = false;
  if (canvas_renderer_)
    canvas_renderer_->MarkTile16SelectorOrderDirty();
}

void OverworldEditor::ResetMinish() {
  LeaveMinish();
  overlays_.reset();
  if (bg_host_bitmap_.is_active())
    gfx::Arena::Get().RetireBitmap(bg_host_bitmap_);
  minish_.reset();
  minish_copy_error_.clear();
  minish_atlas_look_.reset();
  if (minish_atlas_.is_active())
    gfx::Arena::Get().RetireBitmap(minish_atlas_);
  minish_status_ = absl::OkStatus();
}

absl::Status OverworldEditor::RefreshMinishAtlas() {
  if (bg_active_) {
    if (bg_atlas_host_ == bg_host_ && minish_atlas_.is_active())
      return absl::OkStatus();
    RETURN_IF_ERROR(overworld_.EnsureMapBuilt(bg_host_));
    const auto* host = overworld_.overworld_map(bg_host_);
    if (!host || host->bitmap_data().size() != 512 * 512 ||
        host->current_tile16_blockset().size() != 128 * 8192)
      return absl::FailedPreconditionError("BG host graphics unavailable");
    auto palette = host->current_palette();
    for (size_t i = 0; i < palette.size(); ++i)
      if (zelda3::IsOverworldBackdropPixel(i))
        palette[i].set_transparent(true);
    auto upload = [&](gfx::Bitmap& image, int w, int h,
                      std::vector<uint8_t> data) {
      auto& arena = gfx::Arena::Get();
      if (image.is_active())
        arena.RetireBitmap(image);
      image.Create(w, h, 8, std::move(data));
      image.SetPalette(palette);
      arena.QueueTextureCommand(gfx::Arena::TextureCommandType::CREATE, &image);
    };
    upload(minish_atlas_, 128, 8192, host->current_tile16_blockset());
    upload(bg_host_bitmap_, 512, 512, host->bitmap_data());
    bg_atlas_host_ = bg_host_;
    return absl::OkStatus();
  }
  if (!MinishActive() || !minish_->page())
    return absl::FailedPreconditionError("Select a Minish page first");
  const auto& look = minish_->page()->look;
  if (minish_atlas_look_ == look && minish_atlas_.is_active())
    return absl::OkStatus();

  // Match the nest compiler’s $00 template. Window sheets belong to Minish.
  core::LyraMapProperties props;
  props.graphics_sheets = look.sheets;
  props.palette_set = look.palette_set;
  props.main_palette = look.main_palette;
  props.animated_sheet = look.animated;
  ASSIGN_OR_RETURN(auto assets,
                   zelda3::ResolveLyraMapAssets(overworld_, props, game_state_,
                                                look.dark ? 0x40 : 0));
  auto& source = assets.source;
  std::map<uint16_t, std::vector<uint8_t>> sheets;
  constexpr auto world = zelda3::GfxSheetWindowWorld::kMinish;
  for (int i = 0; i <= 8; ++i) {
    const auto id =
        i == 8 ? source.animated_sheet() : source.static_graphics(i);
    if (i < 8 && look.sheets[i] != 0xff && id != look.sheets[i])
      return absl::FailedPreconditionError(
          "Custom overworld sheet assignments are unavailable.");
    if (id < 0xdf || id == 0xff)
      continue;
    const auto pixels = game_data_->GraphicsSheetPixels(id, world);
    const bool sourced =
        game_data_->gfx_sheet_window
            ? game_data_->gfx_sheet_window->world_count >
                      static_cast<int>(world) &&
                  game_data_->gfx_sheet_window->ContainsSheet(id) &&
                  game_data_->HasGraphicsSheetForWorld(id, world) &&
                  !game_data_->IsUnclaimedGraphicsSheetForWorld(id, world)
            : game_data_->HasSourceWorldSheetForWorld(id, world);
    if (!sourced || pixels.size() != 0x1000)
      return absl::FailedPreconditionError(
          absl::StrFormat("Minish sheet $%02X is unavailable.", id));
    sheets[id].assign(pixels.begin(), pixels.end());
  }
  source.SetGraphicsSheetOverrides(std::move(sheets));
  RETURN_IF_ERROR(source.BuildTileset());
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
    ImGui::Text("BG layout $%02X", Surface()->map_id());
    ImGui::TextWrapped(
        "Shared layout. Painting here leaves host terrain and assignments "
        "intact.");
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

void OverworldEditor::DrawMinishCanvas() {
  if (!MinishActive())
    return;
  auto& d = *Surface();
  ImGui::PushID("MinishTerrain");
  if (ImGui::GetContentRegionAvail().x > 24 * ImGui::GetFontSize())
    ImGui::SameLine();
  if (bg_active_) {
    auto label = [&](int slot) {
      std::string name;
      for (int i = 0; i < 16; ++i)
        if (d.Canonical(i) == slot)
          name += absl::StrFormat(" $%02X", 0x90 + i);
      return name;
    };
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo("##Layout", label(d.index()).c_str())) {
      for (int i = 0; i < 16; ++i)
        if (d.has(i) && ImGui::Selectable(label(i).c_str(), d.index() == i)) {
          d.Select(i);
          ChooseOverlayHost(current_map_);
          minish_painting_ = false;
        }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    if (ImGui::BeginCombo("##Host",
                          absl::StrFormat("Host $%02X", bg_host_).c_str())) {
      for (int i = 0; i < overworld_.materialized_map_count(); ++i) {
        const auto* host = overworld_.overworld_map(i);
        if (!host || d.Canonical(int(host->render_subscreen_overlay()) -
                                 0x90) != d.index())
          continue;
        if (ImGui::Selectable(absl::StrFormat("Host $%02X", i).c_str(),
                              i == bg_host_))
          ChooseOverlayHost(i);
      }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    ImGui::Combo("Preview", &host_preview_,
                 "BG alone\0Above host\0Below host\0");
  } else {
    minish::DrawPagePicker(d, minish_painting_, minish_copy_error_);
    if (d.index() == 0)
      ImGui::TextUnformatted("Shrine of Wisdom");
  }
  ImGui::TextDisabled("%s",
                      d.dirty() ? "Unsaved project draft" : "Project draft");
  ImGui::SameLine();
  ImGui::TextWrapped("·  Use a separate test build");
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
  const int previous_slot = d.index();
  minish::DrawHistory(d);
  if (bg_active_ && d.index() != previous_slot)
    ChooseOverlayHost(current_map_);
  if (!d.page() && !bg_active_) {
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
  const auto ready = RefreshMinishAtlas();
  if (!ready.ok() || !SurfaceAtlas().texture()) {
    if (!ready.ok())
      ImGui::TextWrapped("%s", ready.ToString().c_str());
    else
      ImGui::TextDisabled("Preparing tiles…");
    ImGui::PopID();
    return;
  }
  ImGui::TextWrapped("Tile $%03X   ·   Drag to paint   ·   Right-click to pick",
                     current_tile16_);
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
  auto draw_host = [&] {
    auto& bitmap = bg_host_bitmap_;
    if (bitmap.is_active() && bitmap.texture())
      rt.draw_list->AddImage(
          (ImTextureID)(intptr_t)bitmap.texture(), origin,
          ImVec2(origin.x + 512 * rt.scale, origin.y + 512 * rt.scale),
          ImVec2(0, 0), ImVec2(1, 1), ImGui::GetColorU32(IM_COL32_WHITE, 1.f));
  };
  if (bg_active_ && host_preview_ == 1)
    draw_host();
  const minish::TileView view{rt.draw_list,
                              (ImTextureID)(intptr_t)SurfaceAtlas().texture(),
                              static_cast<int>(SurfaceAtlas().height()),
                              static_cast<int>(overworld_.tiles16().size()),
                              origin,
                              rt.scale,
                              rt.hovered,
                              minish_grid_,
                              bg_active_ && host_preview_ == 1 ? 0.65f : 1.f};
  if (auto picked = minish::DrawTiles(d, view, minish_painting_,
                                      current_tile16_, selection_brush())) {
    ClearSelectionBrush();
    current_tile16_ = *picked;
  }
  if (bg_active_ && host_preview_ == 2)
    draw_host();
  gui::EndCanvas(minish_canvas_, rt, opts);
  ImGui::EndChild();
  ImGui::PopID();
}

}  // namespace yaze::editor
