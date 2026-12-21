#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_NAVIGATION_OOSV_PANEL_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_NAVIGATION_OOSV_PANEL_H_

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/overworld/ui/navigation/oosv_draft.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/resource/arena.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {
class OosvPanel {
 public:
  ~OosvPanel() { Retire(); }
  void Suspend() {
    for (auto& [_, draft] : drafts_)
      draft.Cancel();
    armed_ = false;
    brush_.reset();
    host_ = -1;
    last_frame_ = -1;
    stale_ = true;
  }

  void Draw(zelda3::Overworld& world, Rom& rom, int host) {
    if (host < 0 || host >= world.materialized_map_count() ||
        !world.oosv_header_ptr() || world.is_lyra_preview()) {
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
    if (host != host_ || normal != normal_ ||
        last_frame_ + 1 != ImGui::GetFrameCount()) {
      Suspend();
      host_ = host;
      normal_ = normal;
      weather_ = false;
    }
    last_frame_ = ImGui::GetFrameCount();
    bool weather = weather_;
    const bool alpine = host >= 5 && host <= 7 && normal == 0x95;
    ImGui::Text("Host $%02X   Normal $%02X", host, normal);
    if (alpine) {
      if (ImGui::RadioButton("Normal · Tree Snow", !weather))
        weather = false;
      if (ImGui::RadioButton("Weather · Falling Snow", weather))
        weather = true;
      if (weather)
        ImGui::TextWrapped("Alpine tiers 2–3 on $05, $06 and $07");
    }
    if (weather_ != weather) {
      for (auto& [_, draft] : drafts_)
        draft.Cancel();
      weather_ = weather;
      armed_ = false;
      brush_.reset();
      stale_ = true;
    }
    if (ImGui::Checkbox("Overlay alone", &alone_))
      stale_ = true;
    const uint16_t id = weather_ ? 0x9D : normal;
    // No fallback to a Special World page, even for an unpopulated slot.
    const auto& header = *world.oosv_header_ptr();
    const auto* entry = header.FindEntry(id);
    if (!entry || !header.profiles_active() || !entry->profile.is_populated()) {
      ImGui::TextWrapped("No independent overlay data for this source.");
      Suspend();
      return;
    }
    auto read = [&]() -> std::optional<OosvSource> {
      const auto checked = zelda3::InspectOosvHeader(rom);
      if (!checked.ok() || !checked->has_value())
        return std::nullopt;
      const auto* current = checked->value().FindEntry(id);
      if (!current)
        return std::nullopt;
      auto cells = zelda3::DecodeOosvOverlayTile32(rom, *current);
      if (!cells.ok())
        return std::nullopt;
      return OosvSource::From(checked->value(), id, *cells);
    };
    if (serial_ != map->bitmap_serial())
      stale_ = true;
    if (stale_ || !drafts_.contains(id)) {
      const auto source = read();
      if (!source ||
          (drafts_.contains(id) && drafts_.at(id).source != *source)) {
        Suspend();
        ImGui::TextWrapped("Overlay changed or unavailable. Draft kept apart.");
        return;
      }
      drafts_.try_emplace(id, *source);
    }
    auto& draft = drafts_.at(id);
    ImGui::Text("Overlay $%02X   Frame 0   Drift %+d, %+d", id,
                draft.source.profile[3], draft.source.profile[4]);
    ShowUsers("High", draft.source.high_users);
    ShowUsers("Low", draft.source.low_users);
    ImGui::TextWrapped(
        "Static preview. Draft only. Save and Build exclude this layer.");
    if (ImGui::Checkbox("Paint overlay draft", &armed_)) {
      draft.Cancel();
      stale_ = true;
    }
    if (armed_) {
      if (ImGui::Button("Undo stroke"))
        stale_ |= draft.Undo();
      ImGui::SameLine();
      if (ImGui::Button("Redo stroke"))
        stale_ |= draft.Redo();
      if (brush_)
        ImGui::Text("Map32 $%04X", *brush_);
      ImGui::TextWrapped("Right-click to pick a block. Drag to paint.");
    }
    if (draft.dirty())
      ImGui::TextDisabled("Edited in this session");
    if (stale_) {
      if (!Render(world, *map, draft)) {
        ImGui::TextWrapped("Missing Map32 definition or host tile graphics.");
        draft.Cancel();
        return;
      }
      serial_ = map->bitmap_serial();
      stale_ = false;
    }
    if (!bitmap_ || !bitmap_->texture())
      return;
    const float width = std::min(512.f, ImGui::GetContentRegionAvail().x);
    if (width < 64.f)
      return;
    const auto top = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(
        "##OosvCanvas", {width, width},
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddImage((ImTextureID)(intptr_t)bitmap_->texture(), top,
                   {top.x + width, top.y + width});
    if (!armed_)
      return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      draft.Cancel();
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
      if (ImGui::IsMouseClicked(1))
        brush_ = draft.cells[y * 16 + x];
      if (brush_ && ImGui::IsMouseClicked(0)) {
        const auto now = read();
        if (!now || !draft.Begin(host, *now, *brush_)) {
          stale_ = true;
          return;
        }
      }
      if (draft.painting() && ImGui::IsMouseDown(0)) {
        const auto old = draft.cells[y * 16 + x];
        draft.Paint(host, x, y);
        stale_ |= draft.cells[y * 16 + x] != old;
      }
    }
    if (draft.painting() && !ImGui::IsMouseDown(0)) {
      auto now = read();
      if (now)
        draft.Finish(host, *now);
      else
        draft.Cancel();
      stale_ = true;
    }
  }

 private:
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
  bool Render(zelda3::Overworld& world, const zelda3::OverworldMap& map,
              const OosvDraft& draft) {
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
    std::vector<uint8_t> pixels;
    const bool behind =
        draft.source.profile[7] & zelda3::kOosvProfileFlagBackdropOnly;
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
  std::map<uint16_t, OosvDraft> drafts_;
  std::unique_ptr<gfx::Bitmap> bitmap_;
  std::optional<uint16_t> brush_;
  int host_ = -1, normal_ = -1, last_frame_ = -1;
  uint64_t serial_ = 0;
  bool weather_ = false, alone_ = false, armed_ = false, stale_ = true;
};
}  // namespace yaze::editor
#endif
