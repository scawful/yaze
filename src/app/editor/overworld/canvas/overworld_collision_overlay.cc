#include "app/editor/overworld/canvas/overworld_collision_overlay.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "absl/strings/str_format.h"
#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {
namespace {

ImU32 ColorForCategory(const zelda3::OverworldCollisionRuleSet& rules,
                       zelda3::OverworldCollisionCategory cat, float opacity) {
  const auto& c = rules.category_colors[static_cast<size_t>(cat)];
  const float a = std::clamp(opacity * c[3], 0.05f, 0.92f);
  return ImGui::ColorConvertFloat4ToU32(
      gui::ConvertColorToImVec4(gui::Color{c[0], c[1], c[2], a}));
}

}  // namespace

void OverworldCollisionOverlay::SyncRulesWithProject(
    const project::YazeProject* project) {
  std::string candidate;
  if (project != nullptr && project->project_opened()) {
    if (!project->code_folder.empty()) {
      candidate = (std::filesystem::path(project->code_folder) / "Data" /
                   "overworld" / "collision_rules.json")
                      .string();
    } else if (!project->filepath.empty()) {
      candidate = (std::filesystem::path(project->filepath).parent_path() /
                   "collision_rules.json")
                      .string();
    }
  }
  const bool active = project && project->project_opened();
  const bool oracle = active && project->IsOracleCompatible();
  const std::string file = active ? project->filepath : "";
  if (candidate == bound_project_rules_path_ && bound_project_ == project &&
      file == bound_project_file_ && oracle == contact_.oracle) {
    return;
  }
  bound_project_ = project;
  bound_project_file_ = file;
  contact_.Reset(oracle, false);
  if (oracle && !project->code_folder.empty()) {
    auto read = [&](const char* name) {
      std::ifstream in(std::filesystem::path(project->code_folder) /
                       "Overworld" / name);
      return std::string(std::istreambuf_iterator<char>(in), {});
    };
    contact_.vine_rule = zelda3::HasCrenelVineRule(read("sky_tile_types.asm"),
                                                   read("tile_type_fast.asm"));
  }
  rules_ = zelda3::OverworldCollisionRuleSet::Default();
  InvalidateCache();
  bound_project_rules_path_ = candidate;
  rules_path_ = candidate;
  if (!candidate.empty()) {
    std::error_code ec;
    if (std::filesystem::exists(candidate, ec)) {
      if (auto loaded = zelda3::OverworldCollisionRuleSet::LoadFromFile(
              std::filesystem::path(candidate));
          loaded.ok()) {
        rules_ = std::move(*loaded);
        InvalidateCache();
      }
    }
  }
}

const zelda3::OverworldMapCollisionAudit&
OverworldCollisionOverlay::GetOrComputeAudit(const zelda3::Overworld& overworld,
                                             const Rom* rom, int map_id) {
  auto it = audit_cache_.find(map_id);
  if (it != audit_cache_.end()) {
    return it->second;
  }
  auto inserted =
      audit_cache_.emplace(map_id, zelda3::AuditOverworldMapCollision(
                                       overworld, rom, map_id, rules_,
                                       contact_.oracle && contact_.vine_rule));
  return inserted.first->second;
}

void OverworldCollisionOverlay::DrawMapAudit(
    ImDrawList* draw_list, ImVec2 map_screen_origin, float scale,
    const zelda3::OverworldMapCollisionAudit& audit) const {
  if (!audit.valid) {
    return;
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float tile_px = 16.0f * scale;
  const float quad_px = 8.0f * scale;
  const ImU32 stairs_border = ImGui::ColorConvertFloat4ToU32(
      gui::ConvertColorToImVec4(theme.info.WithAlpha(0.94f)));
  const ImU32 r413_border = ImGui::ColorConvertFloat4ToU32(
      gui::ConvertColorToImVec4(theme.warning.WithAlpha(0.94f)));

  for (int ty = 0; ty < 32; ++ty) {
    for (int tx = 0; tx < 32; ++tx) {
      const auto& cell = audit.Cell(tx, ty);
      const float x0 = map_screen_origin.x + tx * tile_px;
      const float y0 = map_screen_origin.y + ty * tile_px;

      bool has_stairs = false;
      for (int q = 0; q < 4; ++q) {
        const auto cat = cell.quad_categories[static_cast<size_t>(q)];
        if (cat == zelda3::OverworldCollisionCategory::kStairs) {
          has_stairs = true;
        }
        if (show_heatmap_) {
          const float qx = x0 + (q & 1) * quad_px;
          const float qy = y0 + ((q >> 1) & 1) * quad_px;
          draw_list->AddRectFilled(ImVec2(qx, qy),
                                   ImVec2(qx + quad_px, qy + quad_px),
                                   ColorForCategory(rules_, cat, opacity_));
        }
        if (cell.resolved && contact_.Matches(cell.quad_tile_types[q])) {
          const ImVec2 p(x0 + (q & 1) * quad_px, y0 + (q >> 1) * quad_px);
          draw_list->AddRect(p, ImVec2(p.x + quad_px, p.y + quad_px),
                             ImGui::GetColorU32(gui::GetWarningVec4()), 0,
                             2.0f);
        }
      }

      if (contact_.OnPage(audit.map_id) && contact_.cell == ty * 32 + tx) {
        draw_list->AddRect(ImVec2(x0, y0), ImVec2(x0 + tile_px, y0 + tile_px),
                           ImGui::GetColorU32(ImGuiCol_Text), 0, 2.5f);
      } else if (show_stairs_highlight_ && has_stairs) {
        draw_list->AddRect(ImVec2(x0 + 0.5f, y0 + 0.5f),
                           ImVec2(x0 + tile_px - 0.5f, y0 + tile_px - 0.5f),
                           stairs_border, 0.0f, std::max(1.5f, scale));
      }

      if (show_record413_markers_ && cell.has_semantic_override) {
        draw_list->AddRect(ImVec2(x0 + 1.0f, y0 + 1.0f),
                           ImVec2(x0 + tile_px - 1.0f, y0 + tile_px - 1.0f),
                           r413_border, 0.0f, std::max(1.5f, scale));
        const float tri = std::max(3.5f, 4.0f * scale);
        draw_list->AddTriangleFilled(ImVec2(x0 + tile_px - tri, y0 + 1.0f),
                                     ImVec2(x0 + tile_px - 1.0f, y0 + 1.0f),
                                     ImVec2(x0 + tile_px - 1.0f, y0 + tri),
                                     r413_border);
      }
    }
  }

  // Highlight 4-edge neighbor seam mismatches with bright error edge bars.
  if (show_seam_mismatches_) {
    const ImU32 seam_col = ImGui::ColorConvertFloat4ToU32(
        gui::ConvertColorToImVec4(theme.error.WithAlpha(0.96f)));
    const float bar = std::max(3.0f, 3.5f * scale);
    for (const auto& m : audit.seam_mismatches) {
      const float x0 = map_screen_origin.x + m.local_tx * tile_px;
      const float y0 = map_screen_origin.y + m.local_ty * tile_px;
      switch (m.direction) {
        case zelda3::OverworldSeamDirection::kNorth:
          draw_list->AddRectFilled(ImVec2(x0, y0),
                                   ImVec2(x0 + tile_px, y0 + bar), seam_col);
          break;
        case zelda3::OverworldSeamDirection::kSouth:
          draw_list->AddRectFilled(ImVec2(x0, y0 + tile_px - bar),
                                   ImVec2(x0 + tile_px, y0 + tile_px),
                                   seam_col);
          break;
        case zelda3::OverworldSeamDirection::kWest:
          draw_list->AddRectFilled(ImVec2(x0, y0),
                                   ImVec2(x0 + bar, y0 + tile_px), seam_col);
          break;
        case zelda3::OverworldSeamDirection::kEast:
          draw_list->AddRectFilled(ImVec2(x0 + tile_px - bar, y0),
                                   ImVec2(x0 + tile_px, y0 + tile_px),
                                   seam_col);
          break;
      }
    }
  }

  // Draw entrance/exit standing-tile audit pins.
  if (show_endpoint_pins_) {
    const ImU32 blocked_ring =
        ImGui::ColorConvertFloat4ToU32(gui::ConvertColorToImVec4(theme.error));
    const ImU32 clear_ring = ImGui::ColorConvertFloat4ToU32(
        gui::ConvertColorToImVec4(theme.success.WithAlpha(0.92f)));
    const ImVec4 blocked_fill_vec =
        gui::ConvertColorToImVec4(theme.error.WithAlpha(0.55f));
    const ImU32 blocked_fill = ImGui::ColorConvertFloat4ToU32(blocked_fill_vec);
    const ImU32 clear_fill = ImGui::ColorConvertFloat4ToU32(
        gui::ConvertColorToImVec4(theme.success.WithAlpha(0.37f)));
    const ImU32 badge_ink =
        ImGui::ColorConvertFloat4ToU32(gui::TextColorForFill(
            blocked_fill_vec, gui::ConvertColorToImVec4(theme.text_primary),
            gui::ConvertColorToImVec4(theme.background)));
    for (const auto& ep : audit.endpoint_audits) {
      const float cx = map_screen_origin.x + (ep.local_tx + 0.5f) * tile_px;
      const float cy = map_screen_origin.y + (ep.local_ty + 0.5f) * tile_px;
      const float radius = std::max(5.0f, 6.5f * scale);
      const ImU32 ring = ep.blocked ? blocked_ring : clear_ring;
      const ImU32 fill = ep.blocked ? blocked_fill : clear_fill;
      draw_list->AddCircleFilled(ImVec2(cx, cy), radius, fill);
      draw_list->AddCircle(ImVec2(cx, cy), radius, ring, 0,
                           std::max(1.8f, 2.0f * scale));
      if (ep.blocked) {
        draw_list->AddText(ImVec2(cx - 3.0f, cy - 6.0f), badge_ink, "!");
      }
    }
  }
}

void OverworldCollisionOverlay::Draw(const gui::CanvasRuntime& rt,
                                     const OverworldCanvasLayout& layout,
                                     int current_world, int current_map_id,
                                     const zelda3::Overworld& overworld,
                                     const Rom* rom) {
  if (!visible_ || rt.draw_list == nullptr || !overworld.is_loaded()) {
    return;
  }

  const float scale = std::max(0.01f, rt.scale);
  const ImVec2 base_screen(rt.canvas_p0.x + rt.scrolling.x,
                           rt.canvas_p0.y + rt.scrolling.y);

  const int max_maps = overworld.inspected_map_count();
  auto draw_one_map = [&](int map_id) {
    if (map_id < 0 || map_id >= max_maps) {
      return;
    }
    if (!layout.IsUnified() &&
        OverworldCanvasLayout::WorldForMap(map_id) != current_world) {
      return;
    }
    const ImVec2 map_origin_1x = layout.MapOrigin(map_id);
    const ImVec2 screen_origin(base_screen.x + map_origin_1x.x * scale,
                               base_screen.y + map_origin_1x.y * scale);
    const auto& audit = GetOrComputeAudit(overworld, rom, map_id);
    DrawMapAudit(rt.draw_list, screen_origin, scale, audit);
  };

  if (current_map_only_) {
    draw_one_map(current_map_id);
  } else {
    const int world_start =
        !layout.IsUnified() ? current_world * kOverworldMapsPerWorld : 0;
    const int world_end =
        !layout.IsUnified()
            ? std::min(max_maps, world_start + kOverworldMapsPerWorld)
            : max_maps;
    for (int map_id = world_start; map_id < world_end; ++map_id) {
      if (overworld.overworld_map(map_id) != nullptr) {
        draw_one_map(map_id);
      }
    }
  }

  // Hover inspection tooltip for exact quadrant TileTypes and record413 status.
  if (rt.hovered) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const ImVec2 canvas_1x((mouse.x - base_screen.x) / scale,
                           (mouse.y - base_screen.y) / scale);
    const auto hovered_map = layout.MapAt(canvas_1x, current_world, max_maps);
    if (hovered_map.has_value() &&
        (!current_map_only_ || *hovered_map == current_map_id)) {
      const ImVec2 map_origin = layout.MapOrigin(*hovered_map);
      const int tx =
          static_cast<int>(std::floor((canvas_1x.x - map_origin.x) / 16.0f));
      const int ty =
          static_cast<int>(std::floor((canvas_1x.y - map_origin.y) / 16.0f));
      if (tx >= 0 && tx < 32 && ty >= 0 && ty < 32) {
        contact_.Follow(*hovered_map, ty * 32 + tx);
        if (!gui::TileSelectorWidget::ShouldShowHoverTooltip(
                show_hover_tooltip_, ImGui::GetIO().KeyAlt))
          return;
        const auto& audit = GetOrComputeAudit(overworld, rom, *hovered_map);
        if (audit.valid) {
          const auto& cell = audit.Cell(tx, ty);
          if (ImGui::BeginTooltip()) {
            ImGui::Text("Map $%02X (%d, %d)  |  Tile16 $%03X", *hovered_map, tx,
                        ty, cell.tile16_id);
            if (cell.has_semantic_override) {
              ImGui::TextColored(gui::GetWarningVec4(),
                                 "OOSOW192 record413 page-local override");
            }
            constexpr const char* kQuadNames[4] = {"TL", "TR", "BL", "BR"};
            for (int q = 0; q < 4; ++q) {
              const auto type = cell.quad_tile_types[q];
              const auto* label =
                  contact_.oracle ? zelda3::OracleContactName(type) : nullptr;
              ImGui::Text("  %s  $%02X  %s", kQuadNames[q], type,
                          label ? label
                                : zelda3::OverworldCollisionCategoryName(
                                      cell.quad_categories[q]));
            }
            ImGui::EndTooltip();
          }
        }
      }
    }
  }
}

}  // namespace yaze::editor
