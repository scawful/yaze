#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_NAVIGATION_OOSV_PANEL_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_NAVIGATION_OOSV_PANEL_H_

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/surface_binding.h"
#include "app/editor/overworld/surface_canvas_controls.h"
#include "app/gui/canvas/canvas_types.h"
#include "app/editor/overworld/ui/navigation/oosv_draft.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gfx/resource/arena.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {
class OosvPanel {
 public:
  bool PaintingTerrain() const { return armed_; }
  bool HasSelection(const plan_art::SubscreenPick& opened) const {
    return pick_ && pick_->SameSelection(opened);
  }
  void SetWeatherSymbols(zelda3::FlySymbolLookup symbols) {
    weather_symbols_ = std::move(symbols);
    weather_ = false;
    snow_.reset();
  }
  ~OosvPanel() { Retire(); }
  void Suspend() {
    for (auto& [_, draft] : drafts_)
      draft.Cancel();
    armed_ = false;
    last_frame_ = -1;
    stale_ = true;
  }

  absl::StatusOr<plan_art::SurfacePlane> ResolvePlane(
      zelda3::Overworld& world, Rom& rom, int host,
      std::string* assignment = nullptr) const {
    return ResolveCheckedPlane(world, rom, host, assignment, nullptr);
  }

 private:
  // Draw already checked the stream for version recovery this frame.
  // External callers always re-read it at the gesture boundary.
  absl::StatusOr<plan_art::SurfacePlane> ResolveCheckedPlane(
      zelda3::Overworld& world, Rom& rom, int host, std::string* assignment,
      const OosvSource* snapshot) const {
    if (&rom != origin_ || host != host_ || host < 0 || host >= world.materialized_map_count() ||
        world.is_lyra_preview())
      return absl::FailedPreconditionError("Subscreen host changed");
    const auto* map = world.overworld_map(host);
    if (!map || normal_ != map->render_subscreen_overlay())
      return absl::FailedPreconditionError("Subscreen assignment changed");
    if (weather_ && !preview_id_ &&
        (!snow_ || plan_art::ResolveSnowSource(weather_symbols_, rom.vector(), host) != snow_))
      return absl::FailedPreconditionError("Weather assignment changed");
    const auto id = SelectedSource();
    const auto* header = world.oosv_header_ptr();
    if (!header || !header->FindEntry(id)) {
      if (preview_id_ || weather_ || drafts_.contains(id))
        return absl::FailedPreconditionError("Relocated source unavailable");
      const auto checked = zelda3::InspectOosvHeader(rom);
      if (!checked.ok())
        return checked.status();
      if (checked->has_value() != (header != nullptr) ||
          (checked->has_value() && checked->value().FindEntry(id)))
        return absl::FailedPreconditionError("Subscreen storage changed. Reload first.");
      const int screen = zelda3::SubscreenOverlayScreen(id);
      if (screen < 0)
        return absl::FailedPreconditionError("No assigned screen-backed layer");
      return plan_art::BindLegacyPage(
          *map, world.materialized_map_count(),
          world.GetMapTiles(zelda3::WorldForOverworldMap(screen)),
          world.Tiles16ForMap(host), assignment);
    }
    const auto found = drafts_.find(id);
    std::optional<OosvSource> current;
    if (!snapshot) {
      current = ReadSource(rom, *header, id);
      if (current)
        snapshot = &*current;
    }
    if (!snapshot || snapshot->id != id || found == drafts_.end())
      return absl::FailedPreconditionError("Reload the subscreen source");
    return plan_art::BindRelocatedPage(*map, found->second, *snapshot,
        weather_ && !preview_id_, preview_id_.has_value(),
        world.loaded_tile32_definitions(), world.Tiles16ForMap(host), assignment);
  }

 public:
  void Draw(zelda3::Overworld& world, Rom& rom, int host,
            OverworldEditor* workspace = nullptr) {
    if (host < 0 || host >= world.materialized_map_count() ||
        (!workspace && !world.oosv_header_ptr()) || world.is_lyra_preview()) {
      Suspend();
      return;
    }
    const auto built = world.EnsureMapBuilt(host);
    const auto* map = world.overworld_map(host);
    if (!built.ok() || !map || !map->is_built()) {
      Suspend();
      ImGui::TextDisabled("Host graphics unavailable");
      return;
    }
    const auto normal = map->render_subscreen_overlay();
    if (host != host_ || normal != normal_ || origin_ != &rom) {
      CancelGesture();
      preview_id_.reset();
      behind_.reset();
      host_ = host;
      origin_ = &rom;
      normal_ = normal;
      weather_ = false;
    } else if (last_frame_ + 1 != ImGui::GetFrameCount()) {
      Suspend();
    }
    last_frame_ = ImGui::GetFrameCount();
    const auto snow = workspace
        ? plan_art::ResolveSnowSource(weather_symbols_, rom.vector(), host)
        : std::nullopt;
    if (weather_ && snow != snow_) {
      CancelGesture();
      ImGui::TextWrapped("Weather assignment changed. Choose the source again.");
      if (ImGui::Button("Return to normal layer")) {
        weather_ = false;
        preview_id_.reset();
      }
      return;
    }
    snow_ = snow;
    bool weather = weather_;
    ImGui::Text("Host $%02X   Normal $%02X", host, normal);
    if (snow_) {
      if (ImGui::RadioButton("Normal layer", !weather))
        weather = false;
      if (ImGui::RadioButton("Weather · Falling Snow", weather))
        weather = true;
      if (weather)
        ImGui::TextWrapped("Ambient snow preview from tier %d · $%02X",
                           snow_->tier, snow_->id);
    } else if (workspace && !weather_symbols_) {
      ImGui::TextDisabled("Weather preview needs project symbols");
    }
    if (weather_ != weather) {
      CancelGesture();
      preview_id_.reset();
      weather_ = weather;
    }
    const zelda3::OosvOverlayHeader empty;
    const auto& header = world.oosv_header_ptr() ? *world.oosv_header_ptr() : empty;
    const uint16_t assigned = AssignedSource();
    const auto preview = preview_id_
        ? absl::StrFormat("Preview $%02X", *preview_id_)
        : absl::StrFormat("Follow host $%02X", assigned);
    ImGui::SetNextItemWidth(-1);
    const bool open = ImGui::BeginCombo("##SubscreenSource", preview.c_str());
    gui::AutoRegisterLastItem("combo", "Subscreen source");
    if (open) {
      auto choose = [&](std::optional<uint16_t> next) {
        if (next == preview_id_)
          return;
        CancelGesture();
        preview_id_ = next;
      };
      if (ImGui::Selectable("Follow host", !preview_id_))
        choose(std::nullopt);
      gui::AutoRegisterLastItem("selectable", "Follow host");
      for (const auto& candidate : header.entries) {
        const auto key = candidate.overlay_id;
        if (key == assigned || header.FindEntry(key) != &candidate)
          continue;
        const bool ready = zelda3::IsOosvOverlayReady(&header, key);
        const auto label = absl::StrFormat(
            "$%02X  %s", key, !ready ? "Unavailable" :
                candidate.profile.is_backdrop_only() ? "Background" : "Foreground");
        if (ImGui::Selectable(label.c_str(), preview_id_ == key,
                              ready ? ImGuiSelectableFlags_None
                                    : ImGuiSelectableFlags_Disabled))
          choose(key);
        gui::AutoRegisterLastItem("selectable", label);
      }
      ImGui::EndCombo();
    }
    if (preview_id_ && ImGui::IsItemHovered())
      ImGui::SetTooltip("Preview only. Host $%02X keeps its assigned layer.", host);
    if (ImGui::Checkbox("Overlay alone", &alone_))
      stale_ = true;
    const uint16_t id = preview_id_.value_or(assigned);
    // A preview never assigns the source or opens a same-number playable map.
    const auto* entry = header.FindEntry(id);
    const bool legacy = !entry && workspace && !preview_id_ && !weather_;
    if (!legacy && !zelda3::IsOosvOverlayReady(&header, id)) {
      ImGui::TextWrapped("No independent overlay data for this source.");
      CancelGesture();
      return;
    }
    auto read = [&] { return ReadSource(rom, header, id); };
    const bool behind = legacy ? map->effective_subscreen_is_background()
                               : zelda3::ResolveSubscreenLayerIsBackground(
        id, (weather_ || preview_id_) ? zelda3::SubscreenLayerPlacement::kAuto
                     : map->subscreen_layer_placement(),
        &header);
    if (serial_ != map->bitmap_serial() || behind != behind_) {
      if (behind_ && behind != *behind_)
        CancelGesture();
      behind_ = behind;
      stale_ = true;
    }
    if (legacy != legacy_) {
      CancelGesture();
      legacy_ = legacy;
    }
    // A changed stream need not change the host bitmap serial. Check it
    // before exposing history, even while terrain painting is armed.
    std::optional<OosvSource> source;
    if (!legacy) {
      source = read();
      if (!source) {
        CancelGesture();
        ImGui::TextWrapped("Source unavailable. Reload the project or choose "
                           "another overlay. Your draft stays in this session.");
        return;
      }
      if (drafts_.contains(id) && drafts_.at(id).source != *source) {
        CancelGesture();
        ImGui::TextWrapped("Overlay $%02X changed. Opening its current version "
                           "keeps the previous draft and history separate.", id);
        if (ImGui::Button("Open current version"))
          SwitchOosvVersion(drafts_, retained_, *source);
        if (preview_id_ && ImGui::Button("Cancel and follow host"))
          preview_id_.reset();
        return;
      }
      drafts_.try_emplace(id, *source);
    }
    auto* draft = legacy ? nullptr : &drafts_.at(id);
    if (draft) {
      const bool shared = !draft->source.high_users.empty() ||
                          !draft->source.low_users.empty();
      ImGui::Text("$%02X · %s%s", id, behind ? "Background" : "Foreground",
                  shared ? " · Shared" : "");
      if (ImGui::BeginItemTooltip()) {
        ImGui::Text("Frame 0   Drift %+d, %+d", draft->source.profile[3],
                    draft->source.profile[4]);
        ShowUsers("High", draft->source.high_users);
        ShowUsers("Low", draft->source.low_users);
        ImGui::EndTooltip();
      }
      if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
              ImGui::CalcTextSize("Session only *").x <=
          ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
        ImGui::SameLine();
      surface_canvas::DraftStatus(/*project=*/false, draft->dirty());
    } else {
      ImGui::Text("Shared $%02X · %s", id, behind ? "Background" : "Foreground");
    }
    std::optional<plan_art::SurfacePlane> plane;
    std::string assignment;
    if (workspace && !armed_) {
      auto resolved = ResolveCheckedPlane(world, rom, host, &assignment,
                                          source ? &*source : nullptr);
      if (!resolved.ok()) {
        ImGui::TextWrapped("Plan Art unavailable. %s",
                           resolved.status().ToString().c_str());
        return;
      }
      plane = std::move(*resolved);
      workspace->SyncArtPlan(&plane->target);
    }
    const bool planning = workspace && workspace->PlanningArt();
    if (draft && !planning && ImGui::Checkbox("Paint overlay draft", &armed_)) {
      draft->Cancel();
      stale_ = true;
    }
    if (draft && armed_) {
      if (ImGui::Button("Undo stroke"))
        stale_ |= draft->Undo();
      ImGui::SameLine();
      if (ImGui::Button("Redo stroke"))
        stale_ |= draft->Redo();
      surface_canvas::BrushStatus(brush_);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Right-click to pick a block. Drag to paint.");
    }
    if (plane && !planning && !armed_) {
      if (pick_ && !pick_->Refresh(*plane, assignment)) {
        pick_.reset();
        graphics_error_ = "Layer changed. Pick again.";
      }
      const int cell = pick_ ? pick_->cell : 0;
      const int block = (cell / 64) * 16 + (cell % 32) / 2;
      if (surface_canvas::GraphicsPick(draft ? draft->cells[block] : -1, plane->tiles[cell],
                                       pick_ ? pick_->quadrant : -1) && pick_) {
        auto status = workspace->OpenSubscreenGraphics(
            pick_->target, cell, pick_->quadrant);
        graphics_error_ = status.ok() ? "" : status.ToString();
        if (status.ok())
          return;
      }
      if (!graphics_error_.empty())
        ImGui::TextWrapped("%s", graphics_error_.c_str());
    }
    if (plane && rendered_ != plane->target)
      stale_ = true;
    if (stale_) {
      if (!(draft ? Render(world, *map, *draft, behind)
                  : plane && RenderLegacy(*map, *plane))) {
        ImGui::TextWrapped("Missing Map32 definition or host tile graphics.");
        if (draft)
          draft->Cancel();
        return;
      }
      if (plane)
        rendered_ = plane->target;
      else
        rendered_.reset();
      serial_ = map->bitmap_serial();
      stale_ = false;
    }
    if (!bitmap_ || !bitmap_->texture())
      return;
    const auto draw_layer = [&](float width) {
      if (width < 64.f) {
        if (draft && draft->painting()) {
          draft->Cancel();
          stale_ = true;
        }
        return;
      }
      const auto top = ImGui::GetCursorScreenPos();
      ImGui::InvisibleButton(
          "##OosvCanvas", {width, width},
          ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
      gui::AutoRegisterLastItem("canvas", "Subscreen preview");
      auto* draw = ImGui::GetWindowDrawList();
      draw->AddImage((ImTextureID)(intptr_t)bitmap_->texture(), top,
                     {top.x + width, top.y + width});
      if (plane && !planning && !armed_) {
        const float step = width / 64.f;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
          const auto pos = ImGui::GetMousePos();
          const int x = std::clamp(int((pos.x - top.x) / step), 0, 63);
          const int y = std::clamp(int((pos.y - top.y) / step), 0, 63);
          pick_ = plan_art::SubscreenPick{
              plane->target, y / 2 * 32 + x / 2, y % 2 * 2 + x % 2, assignment};
          graphics_error_.clear();
        }
        if (pick_) {
          const float x = top.x + step * (pick_->cell % 32 * 2 + pick_->quadrant % 2);
          const float y = top.y + step * (pick_->cell / 32 * 2 + pick_->quadrant / 2);
          draw->AddRect({x, y}, {x + step, y + step}, ImGui::GetColorU32(ImGuiCol_NavCursor));
        }
      }
      if (planning && plane) {
        gui::CanvasRuntime view{};
        view.draw_list = draw;
        view.canvas_p0 = top;
        view.canvas_sz = ImVec2(512.f, 512.f);
        view.scale = width / 512.f;
        view.hovered = ImGui::IsItemHovered();
        workspace->DrawSurfacePlanCanvas(view, *plane);
        return;
      }
      if (!draft || !armed_)
        return;
      if (draft && draft->painting() &&
          (ImGui::GetIO().AppFocusLost ||
           !stroke_view_.Continue(top, width, ImGui::GetFrameCount()))) {
        draft->Cancel();
        stale_ = true;
        return;
      }
      if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        draft->Cancel();
        armed_ = false;
        stale_ = true;
        return;
      }
      if (ImGui::IsItemHovered()) {
        const auto pos = ImGui::GetMousePos();
        const int x = std::clamp(int((pos.x - top.x) * 16 / width), 0, 15);
        const int y = std::clamp(int((pos.y - top.y) * 16 / width), 0, 15);
        const float unit = width / 16.f;
        draw->AddRect({top.x + unit * x, top.y + unit * y},
                      {top.x + unit * (x + 1), top.y + unit * (y + 1)},
                      IM_COL32_WHITE);
        if (!draft->painting() && ImGui::IsMouseClicked(1))
          brush_ = draft->cells[y * 16 + x];
        if (brush_ && ImGui::IsMouseClicked(0)) {
          const auto now = read();
          stroke_view_ = {top, width, ImGui::GetFrameCount()};
          if (!now || !draft->Begin(host, *now, *brush_)) {
            stale_ = true;
            return;
          }
        }
        if (draft && draft->painting() && ImGui::IsMouseDown(0)) {
          const auto old = draft->cells[y * 16 + x];
          draft->Paint(host, x, y);
          stale_ |= draft->cells[y * 16 + x] != old;
        }
      }
      if (draft && draft->painting() && !ImGui::IsMouseDown(0)) {
        auto now = read();
        if (now)
          draft->Finish(host, *now);
        else
          draft->Cancel();
        stale_ = true;
      }
    };
    if (!workspace) {
      draw_layer(std::min(512.f, ImGui::GetContentRegionAvail().x));
      return;
    }
    // Scroll state belongs to the host, source and effective placement.
    // Deliberately omit the pixel digest so Graphics edits preserve framing.
    const auto camera = absl::StrFormat(
        "SubscreenView_%d_%d_%d_%d_%d", host, id, int(behind),
        int(weather_ && !preview_id_), int(preview_id_.has_value()));
    ImGui::PushID(camera.c_str());
    auto& scale = zoom_[camera];
    ImGui::BeginDisabled((draft && draft->painting()) || ImGui::GetDragDropPayload());
    const auto old_scale = scale;
    if (ImGui::SmallButton("Fit"))
      scale = 0;
    for (int factor : {1, 2, 4}) {
      ImGui::SameLine();
      if (ImGui::SmallButton(absl::StrFormat("%dx", factor).c_str()))
        scale = factor;
    }
    ImGui::EndDisabled();
    const auto available = ImGui::GetContentRegionAvail();
    const float height = std::max(160.f, available.y);
    if (scale != old_scale && !scale)
      ImGui::SetNextWindowScroll(ImVec2(0, 0));
    if (ImGui::BeginChild("##Layer", ImVec2(0, height),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      const auto space = ImGui::GetContentRegionAvail();
      const float width = scale ? 512.f * scale :
          std::min({512.f, space.x, space.y});
      if (scale && scale != old_scale && pick_) {
        const float x = (pick_->cell % 32 * 16 + pick_->quadrant % 2 * 8 + 4) * scale;
        const float y = (pick_->cell / 32 * 16 + pick_->quadrant / 2 * 8 + 4) * scale;
        ImGui::SetScrollX(std::max(0.f, x - ImGui::GetWindowWidth() * .5f));
        ImGui::SetScrollY(std::max(0.f, y - ImGui::GetWindowHeight() * .5f));
      }
      draw_layer(width);
    } else if (draft && draft->painting()) {
      draft->Cancel();
      stale_ = true;
    }
    ImGui::EndChild();
    ImGui::PopID();
  }

 private:
  static std::optional<OosvSource> ReadSource(
      Rom& rom, const zelda3::OosvOverlayHeader& header, uint16_t id) {
      const auto checked = zelda3::InspectOosvHeader(rom);
      if (!checked.ok() || !checked->has_value())
        return std::nullopt;
      const auto* current = checked->value().FindEntry(id);
      if (!current)
        return std::nullopt;
      auto cells = zelda3::DecodeOosvOverlayTile32(rom, *current);
      if (!cells.ok())
        return std::nullopt;
      auto fresh = OosvSource::From(checked->value(), id, *cells);
      if (fresh != OosvSource::From(header, id, *cells))
        return std::nullopt;
      return fresh;
  }
  zelda3::FlySymbolLookup weather_symbols_;
  std::optional<plan_art::SnowSource> snow_;
  uint16_t AssignedSource() const {
    return weather_ && snow_ ? snow_->id : normal_;
  }
  uint16_t SelectedSource() const { return preview_id_.value_or(AssignedSource()); }
  void CancelGesture() {
    for (auto& [_, draft] : drafts_)
      draft.Cancel();
    armed_ = false;
    pick_.reset();
    graphics_error_.clear();
    brush_.reset();
    stale_ = true;
  }
  void Retire() {
    if (bitmap_)
      gfx::Arena::Get().RetireBitmap(*bitmap_);
    bitmap_.reset();
  }
  static void ShowUsers(const char* half, const std::vector<uint16_t>& users) {
    if (users.empty())
      return;
    std::string text;
    for (auto id : users)
      text += absl::StrFormat(" $%02X", id);
    ImGui::TextWrapped("%s stream shared with%s", half, text.c_str());
  }
  bool RenderLegacy(const zelda3::OverworldMap& map,
                    const plan_art::SurfacePlane& plane) {
    if (!plane.Ready() || plane.target.kind != plan_art::Surface::Kind::kLegacy)
      return false;
    zelda3::OverworldBlockset grid(32, std::vector<uint16_t>(32));
    for (size_t i = 0; i < plane.tiles.size(); ++i) {
      const int tile = plane.tiles[i];
      if ((tile / 8) * 2048u + (tile % 8) * 16u + 1936u >
          map.current_tile16_blockset().size())
        return false;
      grid[i % 32][i / 32] = static_cast<uint16_t>(tile);
    }
    return RenderGrid(map, grid, plane.target.background);
  }
  bool Render(zelda3::Overworld& world, const zelda3::OverworldMap& map,
              const OosvDraft& draft, bool behind) {
    const auto defs = world.loaded_tile32_definitions();
    zelda3::OverworldBlockset grid(32, std::vector<uint16_t>(32));
    for (int i = 0; i < 256; ++i) {
      const auto id = draft.cells[i];
      if (id >= defs.size())
        return false;
      const auto& d = defs[id];
      const uint16_t tiles[] = {d.tile0_, d.tile1_, d.tile2_, d.tile3_};
      for (int q = 0; q < 4; ++q) {
        const auto t = tiles[q];
        if ((t / 8) * 2048u + (t % 8) * 16u + 1936u >
            map.current_tile16_blockset().size())
          return false;
        grid[(i % 16) * 2 + q % 2][(i / 16) * 2 + q / 2] = t;
      }
    }
    return RenderGrid(map, grid, behind);
  }
  bool RenderGrid(const zelda3::OverworldMap& map,
                  const zelda3::OverworldBlockset& grid, bool behind) {
    std::vector<uint8_t> pixels;
    if (!map.BuildSubscreenOverlayLayer(grid, 0, !alone_ && behind, &pixels)
             .ok())
      return false;
    if (map.bitmap_data().size() != pixels.size())
      return false;
    if (!alone_) {
      for (size_t i = 0; i < pixels.size(); ++i)
        if (pixels[i] == 0)
          pixels[i] = map.bitmap_data()[i];
    }
    if (!bitmap_) {
      bitmap_ = std::make_unique<gfx::Bitmap>();
      bitmap_->Create(512, 512, 8, pixels);
    } else {
      bitmap_->set_data(pixels);
    }
    bitmap_->SetPalette(map.current_palette());
    gfx::Arena::Get().QueueTextureCommand(
        bitmap_->texture() ? gfx::Arena::TextureCommandType::UPDATE
                           : gfx::Arena::TextureCommandType::CREATE,
        bitmap_.get());
    return true;
  }
  surface_canvas::StrokeView stroke_view_;
  bool legacy_ = false;
  std::optional<plan_art::Surface> rendered_;
  std::map<uint16_t, OosvDraft> drafts_;
  std::list<OosvDraft> retained_;
  std::unique_ptr<gfx::Bitmap> bitmap_;
  std::optional<uint16_t> preview_id_;
  std::map<std::string, int> zoom_;
  std::optional<plan_art::SubscreenPick> pick_;
  std::string graphics_error_;
  std::optional<uint16_t> brush_;
  int host_ = -1, normal_ = -1, last_frame_ = -1;
  const Rom* origin_ = nullptr;
  std::optional<bool> behind_;
  uint64_t serial_ = 0;
  bool weather_ = false, alone_ = false, armed_ = false, stale_ = true;
};
}  // namespace yaze::editor
#endif
