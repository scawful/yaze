#include "overworld_entity_renderer.h"
#include "zelda3/overworld/quest_actor_preview.h"
#include "zelda3/overworld/quest_placements.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>
#include "core/project.h"
#include "core/source_artifact_publisher.h"

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_rendering_helpers.h"
#include "app/editor/overworld/entity/entity.h"
#include "app/editor/overworld/entity/exit_door_draw.h"
#include "app/editor/overworld/entity/fly_location_layer.h"
#include "app/editor/overworld/entity/overworld_entity_labels.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/canvas/canvas_draw.h"
#include "app/gui/core/theme_manager.h"
#include "core/features.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/log.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze {
namespace editor {

using namespace ImGui;
using EntityType = zelda3::GameEntity::EntityType;

OverworldEntityRenderer::OverworldEntityRenderer(zelda3::Overworld* overworld,
                                                 gui::Canvas* canvas)
    : quests_(std::make_unique<zelda3::QuestPlacements>()),
      overworld_(overworld),
      canvas_(canvas) {}

OverworldEntityRenderer::~OverworldEntityRenderer() = default;

ImVec4 EntityMarkerColor(const gui::Theme& theme, EntityType type,
                         bool is_hole) {
  switch (type) {
    case EntityType::kEntrance:
      return is_hole ? theme.hole_color : theme.entrance_color;
    case EntityType::kExit:
      return theme.exit_color;
    case EntityType::kItem:
      return theme.item_color;
    case EntityType::kSprite:
    default:
      return theme.sprite_color;
  }
}

bool ShouldRenderEntityLabels(float scale) {
  return std::isfinite(scale) && scale >= kOverworldEntityLabelMinScale;
}

ImVec4 ApplyEntityMarkerOpacity(ImVec4 color, bool hovered, bool selected) {
  if (hovered || selected || !std::isfinite(color.w)) {
    return color;
  }
  color.w = std::clamp(color.w * kOverworldEntityIdleOpacity, 0.0f, 1.0f);
  return color;
}

int ApplyEntityGlyphAlpha(int base_alpha, bool hovered, bool selected) {
  const int clamped = std::clamp(base_alpha, 0, 255);
  if (hovered || selected) {
    return clamped;
  }
  return std::clamp(static_cast<int>(std::lround(static_cast<float>(clamped) *
                                                 kOverworldEntityIdleOpacity)),
                    0, 255);
}

namespace {
ImVec4 MarkerColor(EntityType type, bool is_hole = false) {
  return EntityMarkerColor(gui::ThemeManager::Get().GetCurrentTheme(), type,
                           is_hole);
}
ImVec4 GetDiggableTileColor() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  return static_cast<ImVec4>(theme.agent.status_active.WithAlpha(0.5f));
}
gui::CanvasRuntime OffsetRuntime(const gui::CanvasRuntime& rt,
                                 ImVec2 block_origin) {
  gui::CanvasRuntime shifted = rt;
  shifted.scrolling.x += block_origin.x * rt.scale;
  shifted.scrolling.y += block_origin.y * rt.scale;
  return shifted;
}

bool IsPointInWorldRect(const gui::CanvasRuntime& rt, int world_x, int world_y,
                        int width_px, int height_px) {
  if (!ImGui::GetCurrentContext()) {
    return false;
  }
  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 origin(rt.canvas_p0.x + rt.scrolling.x,
                      rt.canvas_p0.y + rt.scrolling.y);
  const ImVec2 mouse_pos(io.MousePos.x - origin.x, io.MousePos.y - origin.y);
  const float min_x = static_cast<float>(world_x) * rt.scale;
  const float min_y = static_cast<float>(world_y) * rt.scale;
  const float max_x = static_cast<float>(world_x + width_px) * rt.scale;
  const float max_y = static_cast<float>(world_y + height_px) * rt.scale;
  return mouse_pos.x >= min_x && mouse_pos.x <= max_x && mouse_pos.y >= min_y &&
         mouse_pos.y <= max_y;
}

void DrawDashedScreenLine(ImDrawList* draw_list, ImVec2 p0, ImVec2 p1,
                          ImU32 color, float thickness = 1.5f) {
  if (!draw_list) {
    return;
  }
  const float dx = p1.x - p0.x;
  const float dy = p1.y - p0.y;
  const float length = std::hypot(dx, dy);
  if (length < 1.0f) {
    return;
  }
  const float ux = dx / length;
  const float uy = dy / length;
  constexpr float kDashLen = 6.0f;
  constexpr float kGapLen = 4.0f;
  for (float dist = 0.0f; dist < length; dist += kDashLen + kGapLen) {
    const float end = std::min(dist + kDashLen, length);
    draw_list->AddLine(ImVec2(p0.x + ux * dist, p0.y + uy * dist),
                       ImVec2(p0.x + ux * end, p0.y + uy * end), color,
                       thickness);
  }
}
}  // namespace

// =============================================================================
// Modern CanvasRuntime-based rendering methods (Phase 2)
// =============================================================================

void OverworldEntityRenderer::DrawEntrancesForWorld(
    const gui::CanvasRuntime& rt, int world) {
  if (!entity_visibility_.entrances && !entity_visibility_.holes) {
    return;
  }
  const bool draw_labels =
      entity_visibility_.labels && ShouldRenderEntityLabels(rt.scale);
  auto draw = [&](auto& records) {
    for (auto& each : records) {
      const bool record_visible = each.is_hole_ ? entity_visibility_.holes
                                                : entity_visibility_.entrances;
      if (!record_visible) {
        continue;
      }
      if (OverworldCanvasLayout::WorldForMap(each.map_id_) == world &&
          !each.deleted) {
        const bool is_hit = IsMouseHoveringOverEntity(each, rt);
        if (is_hit) {
          RecordHit(&each);
        }
        const bool is_hovered = rt.hovered && is_hit;
        const bool is_selected = IsEntitySelected(&each);
        gui::DrawRect(rt, each.x_, each.y_, 16, 16,
                      ApplyEntityMarkerOpacity(
                          MarkerColor(EntityType::kEntrance, each.is_hole_),
                          is_hovered, is_selected));
        if (draw_labels) {
          gui::DrawText(rt, OverworldEntranceDisplayName(each.entrance_id_),
                        each.x_, each.y_);
        }
      }
    }
  };
  draw(overworld_->entrances());
  if (!overworld_->holes_merged_with_entrances())
    draw(overworld_->holes());
}

void OverworldEntityRenderer::DrawExitsForWorld(const gui::CanvasRuntime& rt,
                                                int world) {
  if (!entity_visibility_.exits) {
    ClearDoorOverlayDrag();
    return;
  }
  if (ImGui::GetCurrentContext() &&
      !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    door_overlay_drag_candidate_ = false;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const bool allow_door_interaction =
      canvas_ && canvas_->usage_mode() == gui::CanvasUsage::kEntityManipulation;
  const bool draw_labels =
      entity_visibility_.labels && ShouldRenderEntityLabels(rt.scale);
  int i = 0;
  for (auto& each : *overworld_->mutable_exits()) {
    if (OverworldCanvasLayout::WorldForMap(each.map_id_) == world &&
        !each.deleted_) {
      each.entity_id_ = i;
      const bool hovering_exit = IsMouseHoveringOverEntity(each, rt);
      if (hovering_exit) {
        RecordHit(&each);
      }
      const bool exit_hovered = rt.hovered && hovering_exit;
      const bool exit_selected = IsEntitySelected(&each);
      gui::DrawRect(rt, each.x_, each.y_, 16, 16,
                    ApplyEntityMarkerOpacity(MarkerColor(EntityType::kExit),
                                             exit_hovered, exit_selected));

      const auto base_geom = zelda3::DecodeExitDoorOverlay(each, overworld_);
      if (base_geom.has_door()) {
        zelda3::ExitDoorOverlayGeometry draw_geom = base_geom;
        const bool is_dragging_this_door =
            door_overlay_drag_candidate_ &&
            static_cast<size_t>(i) == door_overlay_exit_index_ &&
            (door_overlay_proxy_.x_ !=
                 static_cast<int>(door_overlay_start_pos_.x) ||
             door_overlay_proxy_.y_ !=
                 static_cast<int>(door_overlay_start_pos_.y));
        if (is_dragging_this_door) {
          const auto preview =
              PlanExitDoorAtPixel(each, base_geom.style, door_overlay_proxy_.x_,
                                  door_overlay_proxy_.y_, *overworld_);
          if (preview.ok())
            draw_geom = zelda3::DecodeExitDoorOverlay(*preview, overworld_);
          else
            ImGui::SetTooltip("%s",
                              std::string(preview.status().message()).c_str());
        }

        const ImVec2 origin(rt.canvas_p0.x + rt.scrolling.x,
                            rt.canvas_p0.y + rt.scrolling.y);
        const ImVec2 exit_center(
            origin.x + (static_cast<float>(each.x_) + 8.0f) * rt.scale,
            origin.y + (static_cast<float>(each.y_) + 8.0f) * rt.scale);
        const ImVec2 door_center(
            origin.x + (static_cast<float>(draw_geom.world_x) +
                        static_cast<float>(draw_geom.width_px) * 0.5f) *
                           rt.scale,
            origin.y + (static_cast<float>(draw_geom.world_y) +
                        static_cast<float>(draw_geom.height_px) * 0.5f) *
                           rt.scale);

        // Entities draw before the canvas commits the released drag. Keep
        // the source proxy and row intact even when another door is under
        // the pointer in this frame (including a second world or pane).
        const bool hovering_door =
            !door_overlay_drag_candidate_ && rt.hovered &&
            !(ImGui::GetCurrentContext() &&
              ImGui::IsMouseReleased(ImGuiMouseButton_Left)) &&
            IsPointInWorldRect(rt, draw_geom.world_x, draw_geom.world_y,
                               draw_geom.width_px, draw_geom.height_px);
        const bool door_selected =
            exit_selected ||
            (IsEntitySelected(&door_overlay_proxy_) &&
             static_cast<size_t>(i) == door_overlay_exit_index_);

        ImVec4 door_fill = static_cast<ImVec4>(theme.warning);
        door_fill.w = 0.28f;
        door_fill =
            ApplyEntityMarkerOpacity(door_fill, hovering_door || exit_hovered,
                                     is_dragging_this_door || door_selected);
        ImVec4 door_line = static_cast<ImVec4>(theme.warning);
        door_line.w = 0.92f;
        const ImU32 door_line_u32 = ImGui::ColorConvertFloat4ToU32(door_line);

        DrawDashedScreenLine(rt.draw_list, exit_center, door_center,
                             door_line_u32, 1.5f);
        gui::DrawRect(rt, draw_geom.world_x, draw_geom.world_y,
                      draw_geom.width_px, draw_geom.height_px, door_fill);
        gui::DrawOutline(rt, draw_geom.world_x, draw_geom.world_y,
                         draw_geom.width_px, draw_geom.height_px,
                         door_line_u32);

        if (rt.draw_list) {
          const float tab_size = std::max(4.0f, 5.0f * rt.scale);
          const ImVec2 tab_max(
              origin.x +
                  static_cast<float>(draw_geom.world_x + draw_geom.width_px) *
                      rt.scale,
              origin.y + static_cast<float>(draw_geom.world_y) * rt.scale +
                  tab_size);
          const ImVec2 tab_min(tab_max.x - tab_size, tab_max.y - tab_size);
          rt.draw_list->AddRectFilled(tab_min, tab_max, door_line_u32);
        }

        if (draw_labels) {
          gui::DrawText(rt,
                        absl::StrFormat("Door (%d,%d)", draw_geom.local_tile_x,
                                        draw_geom.local_tile_y),
                        draw_geom.world_x,
                        draw_geom.world_y + draw_geom.height_px + 2);
        }

        const bool shift_held =
            ImGui::GetCurrentContext() && ImGui::GetIO().KeyShift;
        if (hovering_door && (!hovering_exit || shift_held)) {
          door_overlay_proxy_ = each;
          door_overlay_proxy_.entity_id_ = i;
          door_overlay_proxy_.x_ = base_geom.world_x;
          door_overlay_proxy_.y_ = base_geom.world_y;
          door_overlay_exit_index_ = static_cast<size_t>(i);
          door_overlay_start_pos_ =
              ImVec2(static_cast<float>(base_geom.world_x),
                     static_cast<float>(base_geom.world_y));
          RecordHit(&each);
          hovered_entity_ = &door_overlay_proxy_;
          if (allow_door_interaction && ImGui::GetCurrentContext() &&
              ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            door_overlay_drag_candidate_ = true;
          }
        }
      }

      if (draw_labels) {
        std::string label = util::HexByte(i);
        if (const auto name = OverworldExitDisplayName(each.room_id_)) {
          label = *name;
        }
        gui::DrawText(rt, label, each.x_, each.y_);
      }
    }
    i++;
  }
}

void OverworldEntityRenderer::DrawItemsForWorld(const gui::CanvasRuntime& rt,
                                                int world) {
  if (!entity_visibility_.items) {
    return;
  }
  const bool draw_labels =
      entity_visibility_.labels && ShouldRenderEntityLabels(rt.scale);
  for (auto& item : *overworld_->mutable_all_items()) {
    if (OverworldCanvasLayout::WorldForMap(item.room_map_id_) == world &&
        !item.deleted) {
      const bool is_hit = IsMouseHoveringOverEntity(item, rt);
      if (is_hit) {
        RecordHit(&item);
      }
      const bool is_hovered = rt.hovered && is_hit;
      const bool is_selected = IsEntitySelected(&item);
      gui::DrawRect(rt, item.x_, item.y_, 16, 16,
                    ApplyEntityMarkerOpacity(MarkerColor(EntityType::kItem),
                                             is_hovered, is_selected));
      if (draw_labels) {
        std::string item_name;
        if (item.id_ < zelda3::kSecretItemNames.size()) {
          item_name = zelda3::kSecretItemNames[item.id_];
        } else {
          item_name = absl::StrFormat("0x%02X", item.id_);
        }
        gui::DrawText(rt, item_name, item.x_, item.y_);
      }
    }
  }
}

OverworldEntityRenderer::PlacementPreview
OverworldEntityRenderer::PreviewForMap(
    const zelda3::OverworldMap& map, int phase, uint8_t sprite_id,
    std::optional<zelda3::SpritePreviewPlacement::Tile> tile,
    const OverworldSpriteArt& art) {
  if (phase != map.game_state() || map.current_graphics().size() < 0x10000 ||
      map.current_palette().size() < 256) {
    return {};
  }
  // BuildTileset has already applied the selected map's graphics window.
  // Use a fresh pose to avoid copying the placement's old 64 KiB CHR buffer.
  zelda3::Sprite pose;
  pose.set_id(sprite_id);
  if (tile) {
    pose.SetOverworldArea(map.index(), static_cast<uint8_t>(tile->first),
                          static_cast<uint8_t>(tile->second));
  } else {
    pose.SetOverworldArea(map.index(), 0, 0);
  }
  // Art outside the map's graphics renders as missing, so only the marker
  // shows. Falling back to the vanilla sprite would be the wrong actor.
  const auto* layout = zelda3::SpriteOamRegistry::ResolvePreviewLayout(
      sprite_id, art.hack_name,
      {zelda3::SpritePreviewScope::kOverworld, std::nullopt,
       static_cast<uint16_t>(map.index()), tile});
  const auto resource = art.resources
                            ? art.resources->GetGraphics(layout, art.game_data)
                            : std::span<const uint8_t>{};
  return {zelda3::RenderSpritePreview(pose, map.current_graphics(), layout,
                                      resource),
          zelda3::SpriteCgramFromPalette(map.current_palette())};
}

namespace {
void DrawPlacement(ImDrawList* draw, ImVec2 origin, float scale,
                   const zelda3::OverworldMap* map, int phase, uint8_t id,
                   float x, float y, const OverworldSpriteArt& art,
                   int alpha = 255) {
  if (!draw || !map || scale <= 0.f)
    return;
  const ImVec2 anchor(origin.x + x * scale, origin.y + y * scale);
  const ImVec2 lo = draw->GetClipRectMin();
  const ImVec2 hi = draw->GetClipRectMax();
  const float margin = 128.f * scale;
  if (anchor.x + margin < lo.x || anchor.x - margin > hi.x ||
      anchor.y + margin < lo.y || anchor.y - margin > hi.y)
    return;

  // x and y are world pixels. The game picks some looks and palettes from the
  // tile inside the area.
  const int column = map->index() % 0x40 % 8;
  const int row = map->index() % 0x40 / 8;
  const zelda3::SpritePreviewPlacement::Tile tile{
      (static_cast<int>(x / 16.f) - column * 32) & 0x3F,
      (static_cast<int>(y / 16.f) - row * 32) & 0x3F};
  auto preview =
      OverworldEntityRenderer::PreviewForMap(*map, phase, id, tile, art);
  if (alpha < 255) {
    for (auto& color : preview.colors)
      color.a = static_cast<uint8_t>(color.a * alpha / 255);
  }
  const auto& image = preview.image;
  if (image.status != zelda3::SpritePreviewStatus::kOk)
    return;
  const ImVec2 start(anchor.x + image.offset_x * scale,
                     anchor.y + image.offset_y * scale);
  const ImVec2 end(start.x + image.width * scale,
                   start.y + image.height * scale);
  DungeonRenderingHelpers::DrawSpritePreview(draw, image.indices,
                                             {0, 0, image.width, image.height},
                                             start, end, preview.colors);
}
}  // namespace

namespace {
std::filesystem::path QuestSource(const project::YazeProject* project) {
  if (!project || project->code_folder.empty())
    return {};
  return std::filesystem::path(project->GetAbsolutePath(project->code_folder)) /
         "Overworld" / "lyra_placements.asm";
}
std::string ReadQuestFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}
void DrawQuestActor(const gui::CanvasRuntime& rt, ImVec2 origin, int x, int y,
                    const zelda3::QuestPlacements::Point& p,
                    const std::string& art, const zelda3::OverworldMap& map) {
  const auto [pixels, colors] = zelda3::PreviewQuestActor(p, art, map);
  if (pixels.empty())
    return;
  DungeonRenderingHelpers::DrawSpritePreview(
      rt.draw_list, pixels, {0, 0, 16, 16},
      {origin.x + x * rt.scale, origin.y + y * rt.scale},
      {origin.x + (x + 16) * rt.scale, origin.y + (y + 16) * rt.scale}, colors);
}
}  // namespace
void OverworldEntityRenderer::LoadQuests(const project::YazeProject* project) {
  auto& quests = *quests_;
  quests = {};
  quest_message.clear();
  quest_art.clear();
  quest_path = QuestSource(project);
  if (quest_path.empty())
    return;
  auto bytes = ReadQuestFile(quest_path);
  if (bytes.empty())
    return;
  if (ReadQuestFile(quest_path.parent_path() / "lyra_sea_quests.asm")
          .find("incsrc \"lyra_placements.asm\"") == std::string::npos)
    return;
  if (!quests.Parse(bytes)) {
    quests = {};
    quest_message =
        "Invalid Lyra quest data. Reload after correcting the source.";
    return;
  }
  quest_art = ReadQuestFile(quest_path.parent_path().parent_path() /
                            "Data/graphics/npcs/lyra_frog_choir.4bpp");
}
void OverworldEntityRenderer::DrawQuestControls(
    int map_id, const project::YazeProject* project) {
  if (map_id < 128)
    return;
  if (QuestSource(project) != quest_path)
    LoadQuests(project);
  if (!quest_message.empty())
    ImGui::TextWrapped("%s", quest_message.c_str());
  auto& quests = *quests_;
  for (auto& g : quests.groups) {
    if (g.area != map_id)
      continue;
    ImGui::PushID(g.name.c_str());
    if (ImGui::CollapsingHeader(g.name.c_str())) {
      ImGui::TextUnformatted("Group shift in tiles");
      if (!entity_visibility_.sprites)
        ImGui::Checkbox("Show sprites", &entity_visibility_.sprites);
      ImGui::InputInt("Right", &g.dx);
      ImGui::InputInt("Down", &g.dy);
      g.dx = std::clamp(g.dx, -31, 31);
      g.dy = std::clamp(g.dy, -31, 31);
      for (auto& p : g.points) {
        if (p.chr < 0)
          continue;
        constexpr const char* labels[] = {"Grey", "Gold", "Red", "Teal",
                                          "Purple"};
        const int n = (p.chr - 64) / 2;
        ImGui::PushID(p.key.c_str());
        ImGui::DragInt2(n >= 0 && n < 5 ? labels[n] : "Actor", p.adjustment, 1,
                        -511, 511, "%d px");
        ImGui::PopID();
      }
      const bool fits = quests.Fits(g);
      if (!g.offsets.empty()) {
        const bool shifted = g.dx || g.dy;
        ImGui::TextDisabled("%d linked trigger%s%s",
                            static_cast<int>(g.offsets.size()),
                            g.offsets.size() == 1 ? "" : "s",
                            !shifted && g.changed() ? " unchanged" : "");
        if (shifted && fits) {
          // Allow two pairs side by side when the panel is wide enough.
          const float pair_width = ImGui::CalcTextSize("$FFFF -> $FFFF").x;
          const bool two_columns =
              ImGui::GetContentRegionAvail().x >=
              2 * pair_width + ImGui::GetStyle().ItemSpacing.x;
          for (size_t i = 0; i < g.offsets.size(); ++i) {
            const auto& offset = g.offsets[i];
            if (two_columns && (i % 2))
              ImGui::SameLine();
            ImGui::Text("$%04X -> $%04X", offset.value, g.MovedOffset(offset));
            if (ImGui::IsItemHovered())
              ImGui::SetTooltip("%s", offset.key.c_str());
          }
        }
      }
      if (!fits)
        ImGui::TextUnformatted("Outside this map");
      if (ImGui::Button("Reset preview"))
        g.Reset();
      ImGui::SameLine();
      ImGui::BeginDisabled(!fits || !g.changed());
      bool save = ImGui::Button("Save quest position");
      ImGui::EndDisabled();
      if (save) {
        auto pending = quests;
        for (auto& other : pending.groups)
          if (other.name != g.name)
            other.Reset();
        auto next = pending.Moved();
        auto status = [&]() -> absl::Status {
          if (!pending.Parse(next))
            return absl::InvalidArgumentError("Check quest offsets");
          auto lock = core::AcquireSourceArtifactPublicationLock({quest_path});
          if (!lock.ok())
            return lock.status();
          return core::PublishSourceArtifacts(
              **lock, {{quest_path, quests.source, next}},
              core::ComputeSourceArtifactSha256(quests.source));
        }();
        if (status.ok()) {
          for (auto& other : quests.groups)
            if (&other != &g)
              for (auto& group : pending.groups)
                if (group.name == other.name) {
                  group = other;
                }
          quests = std::move(pending);
          quest_message = "Quest position saved. Build to update the game.";
          ImGui::PopID();
          return;
        }
        quest_message = status.ToString();
      }
    }
    ImGui::PopID();
  }
}

void OverworldEntityRenderer::DrawSpritesForWorld(const gui::CanvasRuntime& rt,
                                                  int world, int game_state) {
  const ImVec2 origin(rt.canvas_p0.x + rt.scrolling.x,
                      rt.canvas_p0.y + rt.scrolling.y);
  if (!entity_visibility_.sprites) {
    return;
  }
  const bool draw_labels =
      entity_visibility_.labels && ShouldRenderEntityLabels(rt.scale);
  const auto& quests = *quests_;
  const OverworldSpriteArt art =
      sprite_art_fn ? sprite_art_fn() : OverworldSpriteArt{};
  for (const auto& g : quests.groups) {
    if (OverworldCanvasLayout::WorldForMap(g.area) != world || !quests.Fits(g))
      continue;
    const auto* map = overworld_->overworld_map(g.area);
    if (!map)
      continue;
    for (const auto& p : g.points) {
      const int x = p.x + 16 * g.dx + p.adjustment[0] + std::min(0, p.w),
                y = p.y + 16 * g.dy + p.adjustment[1] + std::min(0, p.h);
      if (p.chr >= 0 && quest_art.size() == 2048)
        DrawQuestActor(rt, origin, x, y, p, quest_art, *map);
      else
        gui::DrawOutline(
            rt, x, y, p.w < 0 ? -2 * p.w : p.w, p.h < 0 ? -2 * p.h : p.h,
            ImGui::ColorConvertFloat4ToU32(
                gui::ThemeManager::Get().GetCurrentTheme().accent));
      if (draw_labels && &p == &g.points.front())
        gui::DrawText(rt, g.name, x, y - 14);
    }
  }
  auto& records = *overworld_->mutable_sprites(game_state);
  auto ghost = character_preview.lock();
  const bool preview =
      ghost && ghost->Visible() && ghost->phase == game_state &&
      OverworldCanvasLayout::WorldForMap(ghost->target) == world;
  for (auto& sprite : records) {
    if (preview && ghost->original_index == size_t(&sprite - records.data()))
      continue;
    if (!sprite.deleted() &&
        OverworldCanvasLayout::WorldForMap(sprite.map_id()) == world) {
      int sprite_x = sprite.x_;
      int sprite_y = sprite.y_;

      const bool is_hit = IsMouseHoveringOverEntity(sprite, rt);
      if (is_hit) {
        RecordHit(&sprite);
      }
      const bool is_hovered = rt.hovered && is_hit;
      const bool is_selected = IsEntitySelected(&sprite);

      gui::DrawRect(rt, sprite_x, sprite_y, 16, 16,
                    ApplyEntityMarkerOpacity(MarkerColor(EntityType::kSprite),
                                             is_hovered, is_selected));

      if (sprite_invalid_fn && sprite_invalid_fn(sprite, game_state)) {
        // Sheets not loaded on this sprite's own parent map: red outline.
        gui::DrawOutline(rt, sprite_x - 1, sprite_y - 1, 18, 18,
                         // yaze-lint: allow-color: Canvas overlay legend.
                         IM_COL32(235, 70, 60, 255));
        if (draw_labels) {
          gui::DrawText(rt, "!", sprite_x + 2, sprite_y - 12);
        }
      }

      if (core::FeatureFlags::get().overworld.kDrawOverworldSprites) {
        DrawPlacement(rt.draw_list, origin, rt.scale,
                      overworld_->overworld_map(sprite.map_id()), game_state,
                      sprite.id(), sprite_x, sprite_y, art,
                      ApplyEntityGlyphAlpha(255, is_hovered, is_selected));
      }

      if (draw_labels) {
        gui::DrawText(rt, absl::StrFormat("%s", sprite.name()), sprite_x,
                      sprite_y);
      }
    }
  }
  if (preview && ghost->position && ghost->art.empty()) {
    DrawPlacement(rt.draw_list, origin, rt.scale,
                  overworld_->overworld_map(ghost->target), game_state,
                  ghost->sprite_id, ghost->position->x, ghost->position->y,
                  art);
  }
  if (preview)
    ghost->Draw(
        rt.draw_list,
        {rt.canvas_p0.x + rt.scrolling.x, rt.canvas_p0.y + rt.scrolling.y},
        rt.scale);
}

void OverworldEntityRenderer::DrawEntrances(const gui::CanvasRuntime& rt,
                                            int current_world) {
  DrawEntrancesForWorld(rt, current_world);
}

void OverworldEntityRenderer::DrawExits(const gui::CanvasRuntime& rt,
                                        int current_world) {
  // Reset hover state at the start of entity rendering (DrawExits is called first)
  ResetHoveredEntity();
  DrawExitsForWorld(rt, current_world);
}

void OverworldEntityRenderer::DrawItems(const gui::CanvasRuntime& rt,
                                        int current_world) {
  DrawItemsForWorld(rt, current_world);
}

void OverworldEntityRenderer::DrawSprites(const gui::CanvasRuntime& rt,
                                          int current_world, int game_state) {
  DrawSpritesForWorld(rt, current_world, game_state);
}

void OverworldEntityRenderer::DrawAllEntities(
    const gui::CanvasRuntime& rt, const OverworldCanvasLayout& layout,
    int current_world, int game_state) {
  if (!layout.IsUnified()) {
    if (layout.IsSplitView()) {
      ResetHoveredEntity();
      DrawExitsForWorld(rt, current_world);
      DrawEntrancesForWorld(rt, current_world);
      DrawItemsForWorld(rt, current_world);
      DrawSpritesForWorld(rt, current_world, game_state);
      DrawFlyOverlay(rt, layout, current_world);
      return;
    }
    DrawExits(rt, current_world);
    DrawEntrances(rt, current_world);
    DrawItems(rt, current_world);
    DrawSprites(rt, current_world, game_state);
    DrawFlyOverlay(rt, layout, current_world);
    return;
  }

  ResetHoveredEntity();
  for (int world = 0; world < kOverworldWorldCount; ++world) {
    if (!layout.IsWorldVisible(world)) {
      continue;
    }
    const gui::CanvasRuntime world_rt =
        OffsetRuntime(rt, layout.BlockOrigin(world));
    DrawExitsForWorld(world_rt, world);
  }
  for (int world = 0; world < kOverworldWorldCount; ++world) {
    if (!layout.IsWorldVisible(world)) {
      continue;
    }
    const gui::CanvasRuntime world_rt =
        OffsetRuntime(rt, layout.BlockOrigin(world));
    DrawEntrancesForWorld(world_rt, world);
  }
  for (int world = 0; world < kOverworldWorldCount; ++world) {
    if (!layout.IsWorldVisible(world)) {
      continue;
    }
    const gui::CanvasRuntime world_rt =
        OffsetRuntime(rt, layout.BlockOrigin(world));
    DrawItemsForWorld(world_rt, world);
  }
  for (int world = 0; world < kOverworldWorldCount; ++world) {
    if (!layout.IsWorldVisible(world)) {
      continue;
    }
    const gui::CanvasRuntime world_rt =
        OffsetRuntime(rt, layout.BlockOrigin(world));
    DrawSpritesForWorld(world_rt, world, game_state);
  }
  DrawFlyOverlay(rt, layout, current_world);
}

// =============================================================================
// Legacy rendering methods (kept for backward compatibility)
// =============================================================================

void OverworldEntityRenderer::DrawEntrances(ImVec2 canvas_p0, ImVec2 scrolling,
                                            int current_world,
                                            int current_mode) {
  // Don't reset hovered_entity_ here - DrawExits resets it (called first)
  if (!entity_visibility_.entrances && !entity_visibility_.holes) {
    return;
  }
  float scale = canvas_->global_scale();
  const bool draw_labels =
      entity_visibility_.labels && ShouldRenderEntityLabels(scale);
  int i = 0;
  for (auto& each : overworld_->entrances()) {
    const bool record_visible =
        each.is_hole_ ? entity_visibility_.holes : entity_visibility_.entrances;
    if (record_visible &&
        OverworldCanvasLayout::WorldForMap(each.map_id_) == current_world &&
        !each.deleted) {
      const bool is_hit =
          IsMouseHoveringOverEntity(each, canvas_p0, scrolling, scale);
      if (is_hit) {
        RecordHit(&each);
      }
      const bool is_hovered =
          (!canvas_ || canvas_->IsMouseHovering()) && is_hit;
      const bool is_selected = IsEntitySelected(&each);
      canvas_->DrawRect(each.x_, each.y_, 16, 16,
                        ApplyEntityMarkerOpacity(
                            MarkerColor(EntityType::kEntrance, each.is_hole_),
                            is_hovered, is_selected));
      if (draw_labels) {
        canvas_->DrawText(OverworldEntranceDisplayName(each.entrance_id_),
                          each.x_, each.y_);
      }
    }
    i++;
  }
}

void OverworldEntityRenderer::DrawExits(ImVec2 canvas_p0, ImVec2 scrolling,
                                        int current_world, int current_mode) {
  // Reset hover state at the start of entity rendering (DrawExits is called
  // first)
  ResetHoveredEntity();
  if (!entity_visibility_.exits) {
    ClearDoorOverlayDrag();
    return;
  }
  float scale = canvas_->global_scale();
  const bool draw_labels =
      entity_visibility_.labels && ShouldRenderEntityLabels(scale);

  int i = 0;
  for (auto& each : *overworld_->mutable_exits()) {
    if (OverworldCanvasLayout::WorldForMap(each.map_id_) == current_world &&
        !each.deleted_) {
      const bool is_hit =
          IsMouseHoveringOverEntity(each, canvas_p0, scrolling, scale);
      if (is_hit) {
        RecordHit(&each);
      }
      const bool is_hovered =
          (!canvas_ || canvas_->IsMouseHovering()) && is_hit;
      const bool is_selected = IsEntitySelected(&each);
      canvas_->DrawRect(each.x_, each.y_, 16, 16,
                        ApplyEntityMarkerOpacity(MarkerColor(EntityType::kExit),
                                                 is_hovered, is_selected));
      each.entity_id_ = i;

      if (draw_labels) {
        std::string label = util::HexByte(i);
        if (const auto name = OverworldExitDisplayName(each.room_id_)) {
          label = *name;
        }
        canvas_->DrawText(label, each.x_, each.y_);
      }
    }
    i++;
  }
}

void OverworldEntityRenderer::DrawItems(int current_world, int current_mode) {
  if (!entity_visibility_.items) {
    return;
  }
  float scale = canvas_->global_scale();
  const bool draw_labels =
      entity_visibility_.labels && ShouldRenderEntityLabels(scale);
  int i = 0;
  for (auto& item : *overworld_->mutable_all_items()) {
    // Get the item's bitmap and real X and Y positions
    if (OverworldCanvasLayout::WorldForMap(item.room_map_id_) ==
            current_world &&
        !item.deleted) {
      const bool is_hit = IsMouseHoveringOverEntity(
          item, canvas_->zero_point(), canvas_->scrolling(), scale);
      if (is_hit) {
        RecordHit(&item);
      }
      const bool is_hovered =
          (!canvas_ || canvas_->IsMouseHovering()) && is_hit;
      const bool is_selected = IsEntitySelected(&item);
      canvas_->DrawRect(item.x_, item.y_, 16, 16,
                        ApplyEntityMarkerOpacity(MarkerColor(EntityType::kItem),
                                                 is_hovered, is_selected));

      if (draw_labels) {
        std::string item_name = "";
        if (item.id_ < zelda3::kSecretItemNames.size()) {
          item_name = zelda3::kSecretItemNames[item.id_];
        } else {
          item_name = absl::StrFormat("0x%02X", item.id_);
        }
        canvas_->DrawText(item_name, item.x_, item.y_);
      }
    }
    i++;
  }
}

void OverworldEntityRenderer::DrawSprites(int current_world, int game_state,
                                          int current_mode) {
  if (!entity_visibility_.sprites) {
    return;
  }
  float scale = canvas_->global_scale();
  const bool draw_labels =
      entity_visibility_.labels && ShouldRenderEntityLabels(scale);
  const OverworldSpriteArt art =
      sprite_art_fn ? sprite_art_fn() : OverworldSpriteArt{};
  int i = 0;
  for (auto& sprite : *overworld_->mutable_sprites(game_state)) {
    // Filter sprites by current world - only show sprites for the current world
    if (!sprite.deleted() &&
        OverworldCanvasLayout::WorldForMap(sprite.map_id()) == current_world) {
      // Sprites are already stored with global coordinates (realX, realY from
      // ROM loading) So we can use sprite.x_ and sprite.y_ directly
      int sprite_x = sprite.x_;
      int sprite_y = sprite.y_;

      // Temporarily update sprite coordinates for entity interaction
      int original_x = sprite.x_;
      int original_y = sprite.y_;

      const bool is_hit = IsMouseHoveringOverEntity(
          sprite, canvas_->zero_point(), canvas_->scrolling(), scale);
      if (is_hit) {
        RecordHit(&sprite);
      }
      const bool is_hovered =
          (!canvas_ || canvas_->IsMouseHovering()) && is_hit;
      const bool is_selected = IsEntitySelected(&sprite);

      canvas_->DrawRect(
          sprite_x, sprite_y, 16, 16,
          ApplyEntityMarkerOpacity(MarkerColor(EntityType::kSprite), is_hovered,
                                   is_selected));

      if (core::FeatureFlags::get().overworld.kDrawOverworldSprites) {
        const auto zero = canvas_->zero_point();
        const auto scroll = canvas_->scrolling();
        DrawPlacement(canvas_->draw_list(),
                      {zero.x + scroll.x, zero.y + scroll.y}, scale,
                      overworld_->overworld_map(sprite.map_id()), game_state,
                      sprite.id(), sprite_x, sprite_y, art,
                      ApplyEntityGlyphAlpha(255, is_hovered, is_selected));
      }

      if (draw_labels) {
        canvas_->DrawText(absl::StrFormat("%s", sprite.name()), sprite_x,
                          sprite_y);
      }

      // Restore original coordinates
      sprite.x_ = original_x;
      sprite.y_ = original_y;
    }
    i++;
  }
}

void OverworldEntityRenderer::DrawFlyOverlay(
    const gui::CanvasRuntime& rt, const OverworldCanvasLayout& layout,
    int current_world) {
  if (!entity_visibility_.warps || !show_fly_locations_ ||
      fly_locations_.empty()) {
    return;
  }
  DrawFlyLocations(
      rt, layout, current_world, fly_locations_,
      entity_visibility_.labels && ShouldRenderEntityLabels(rt.scale),
      hovered_entity_ == nullptr);
}

void OverworldEntityRenderer::ReloadFlyLocations(
    const Rom& rom, const project::YazeProject* project) {
  const auto loaded = zelda3::LoadFlyLocations(rom, EditorExpandedFlyTables(),
                                               MakeFlySymbolLookup(project));
  if (!loaded.ok()) {
    fly_locations_.clear();
    if (!logged_fly_load_error_) {
      LOG_WARN("Overworld", "Could not read vanilla bird travel tables: %s",
               std::string(loaded.status().message()));
      logged_fly_load_error_ = true;
    }
    return;
  }
  logged_fly_load_error_ = false;
  if (loaded->expanded_unavailable) {
    if (!logged_missing_expanded_fly_symbols_) {
      LOG_WARN("Overworld",
               "Expanded bird travel symbols were not found; showing vanilla "
               "flute destinations only.");
      logged_missing_expanded_fly_symbols_ = true;
    }
  } else {
    logged_missing_expanded_fly_symbols_ = false;
  }
  fly_locations_ = loaded->locations;
}

void OverworldEntityRenderer::DrawDiggableTileHighlights(int current_world,
                                                         int current_map) {
  if (!show_diggable_tiles_) {
    return;
  }

  const auto& diggable_tiles = overworld_->diggable_tiles();
  const auto& map_tiles = overworld_->GetMapTiles(current_world);

  // Calculate map bounds based on current_map
  // Each map is 32x32 tiles (512x512 pixels)
  // Maps are arranged in an 8x8 grid per world
  int map_x = (current_map % 8) * 32;  // Tile position in world
  int map_y = (current_map / 8) * 32;

  // Iterate through the 32x32 tiles in this map
  for (int ty = 0; ty < 32; ++ty) {
    for (int tx = 0; tx < 32; ++tx) {
      int world_tx = map_x + tx;
      int world_ty = map_y + ty;

      // Get the Map16 tile ID at this position
      // Map tiles are stored [y][x]
      if (world_ty >= 256 || world_tx >= 256) {
        continue;  // Out of bounds
      }

      uint16_t tile_id = map_tiles[world_ty][world_tx];

      // Check if this tile is marked as diggable
      if (diggable_tiles.IsDiggable(tile_id)) {
        // Calculate pixel position (each tile is 16x16 pixels)
        int pixel_x = world_tx * 16;
        int pixel_y = world_ty * 16;

        // Draw a semi-transparent highlight
        canvas_->DrawRect(pixel_x, pixel_y, 16, 16, GetDiggableTileColor());
      }
    }
  }
}

}  // namespace editor
}  // namespace yaze
