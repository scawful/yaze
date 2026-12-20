#include "app/editor/overworld/overworld_editor.h"

#include <cmath>

#include "absl/strings/str_format.h"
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

void OverworldEditor::EnterMinish() {
  if (!MinishAvailable())
    return;
  SuspendCanvasInteraction();
  if (canvas_renderer_)
    canvas_renderer_->annotation_tool().Stop();
  if (!minish_) {
    minish_ = std::make_unique<MinishTerrain>();
    minish_status_ = minish_->Load(TerrainProject()->minish_terrain);
  }
  minish_active_ = true;
  minish_fit_ = true;
  minish_atlas_look_.reset();
  hovered_map_ = -1;
}

void OverworldEditor::LeaveMinish() {
  if (!minish_active_)
    return;
  minish_->Finish();
  minish_active_ = minish_painting_ = false;
  if (canvas_renderer_)
    canvas_renderer_->MarkTile16SelectorOrderDirty();
}

void OverworldEditor::ResetMinish() {
  LeaveMinish();
  minish_.reset();
  minish_copy_error_.clear();
  minish_atlas_look_.reset();
  if (minish_atlas_.is_active())
    gfx::Arena::Get().RetireBitmap(minish_atlas_);
  minish_status_ = absl::OkStatus();
}

absl::Status OverworldEditor::RefreshMinishAtlas() {
  if (!MinishActive() || !minish_->page())
    return absl::FailedPreconditionError("Select a Minish page first");
  const auto& look = minish_->page()->look;
  if (minish_atlas_look_ == look && minish_atlas_.is_active())
    return absl::OkStatus();

  // Use the native terrain palette/group resolver on a copy. Its template
  // map belongs to Light World, so bind any window sheets explicitly.
  core::LyraMapProperties props;
  props.graphics_sheets = look.sheets;
  props.palette_set = look.palette_set;
  props.main_palette = look.main_palette;
  props.animated_sheet = look.animated;
  ASSIGN_OR_RETURN(auto assets, zelda3::ResolveLyraMapAssets(overworld_, props,
                                                             game_state_));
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
  auto& d = *minish_;
  ImGui::PushID("MinishTerrain");
  if (ImGui::GetContentRegionAvail().x > 24 * ImGui::GetFontSize())
    ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
  const auto name = absl::StrFormat("$%02X  %s", d.map_id(),
                                    !d.page()             ? "Unused"
                                    : d.page()->look.dark ? "Dark"
                                                          : "Light");
  if (ImGui::BeginCombo("##Page", name.c_str())) {
    for (int i = 0; i < MinishTerrain::kCount; ++i) {
      const auto label =
          absl::StrFormat("$%02X  %s", zelda3::kMinishFirstArea + i,
                          d.has(i) ? "Draft" : "Unused");
      if (ImGui::Selectable(label.c_str(), i == d.index())) {
        d.Select(i);
        minish_copy_error_.clear();
        minish_painting_ = false;
      }
      if (i == d.index())
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  ImGui::TextDisabled("%s",
                      d.dirty() ? "Unsaved project draft" : "Project draft");
  ImGui::SameLine();
  ImGui::TextWrapped("·  Excluded from the game build");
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
  ImGui::BeginDisabled(!d.CanUndo());
  if (ImGui::Button("Undo"))
    (void)d.Undo();
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(!d.CanRedo());
  if (ImGui::Button("Redo"))
    (void)d.Redo();
  ImGui::EndDisabled();
  if (!d.page()) {
    ImGui::TextWrapped(
        "Create a 32 × 32 Tile16 page. Its terrain and appearance are "
        "independent of every other page.");
    if (ImGui::Button("New blank page"))
      d.Create({});
    const auto* native =
        game_data_->gfx_sheet_window
            ? game_data_->gfx_sheet_window->FindMinishArea(d.map_id())
            : nullptr;
    if (native) {
      ImGui::SameLine();
      if (ImGui::Button("Copy native page")) {
        auto page = MinishTerrain::ReadNative(*rom_, *native,
                                              overworld_.tiles32_unique());
        if (page.ok())
          d.Create(*page);
        else
          minish_copy_error_ = page.status().ToString();
      }
    }
    if (!minish_copy_error_.empty())
      ImGui::TextWrapped("%s", minish_copy_error_.c_str());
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
  if (!ready.ok() || !minish_atlas_.texture()) {
    if (!ready.ok())
      ImGui::TextWrapped("%s", ready.ToString().c_str());
    else
      ImGui::TextDisabled("Preparing Minish tiles…");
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
  const float step = 16 * rt.scale;
  auto point = [&](int x, int y) {
    return ImVec2(origin.x + x * step, origin.y + y * step);
  };
  auto tile = [&](int x, int y, int id, ImU32 tint) {
    if (id < 0 || id >= static_cast<int>(overworld_.tiles16().size()))
      return;
    const float h = 16.f / minish_atlas_.height();
    const ImVec2 uv((id % 8) / 8.f, (id / 8) * h);
    rt.draw_list->AddImage((ImTextureID)(intptr_t)minish_atlas_.texture(),
                           point(x, y), point(x + 1, y + 1), uv,
                           ImVec2(uv.x + 0.125f, uv.y + h), tint);
  };
  const auto mouse = ImGui::GetMousePos();
  const bool hover = rt.hovered && ImGui::IsWindowHovered() &&
                     mouse.x >= origin.x && mouse.y >= origin.y &&
                     mouse.x < origin.x + 32 * step &&
                     mouse.y < origin.y + 32 * step;
  const int x = hover ? int((mouse.x - origin.x) / step) : 0;
  const int y = hover ? int((mouse.y - origin.y) / step) : 0;
  if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
    ClearSelectionBrush();
    current_tile16_ = d.page()->tiles[y * 32 + x];
  }
  if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    minish_painting_ = true;
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    minish_painting_ = false;
    d.Finish();
  }
  const TileBrush single{1, 1, {current_tile16_}};
  const auto& brush = selection_brush() ? *selection_brush() : single;
  if (minish_painting_)
    d.Drag(hover ? x : -1, hover ? y : -1, brush);
  for (int j = 0; j < 32; ++j)
    for (int i = 0; i < 32; ++i)
      tile(i, j, d.page()->tiles[j * 32 + i], IM_COL32_WHITE);
  if (minish_grid_) {
    const auto line = ImGui::GetColorU32(ImGuiCol_Border);
    for (int i = 0; i <= 32; ++i) {
      rt.draw_list->AddLine(point(i, 0), point(i, 32), line);
      rt.draw_list->AddLine(point(0, i), point(32, i), line);
    }
  }
  if (hover && brush.valid()) {
    const auto preview = ImGui::GetColorU32(IM_COL32_WHITE, 0.6f);
    const int w = std::min(32 - x, brush.width),
              h = std::min(32 - y, brush.height);
    for (int j = 0; j < h; ++j)
      for (int i = 0; i < w; ++i)
        tile(x + i, y + j, brush.at(i, j), preview);
    rt.draw_list->AddRect(point(x, y), point(x + w, y + h),
                          ImGui::GetColorU32(ImGuiCol_CheckMark), 0.f, 2.f);
  }
  gui::EndCanvas(minish_canvas_, rt, opts);
  ImGui::EndChild();
  ImGui::PopID();
}

}  // namespace yaze::editor
