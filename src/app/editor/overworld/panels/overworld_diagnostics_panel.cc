#include "app/editor/overworld/panels/overworld_diagnostics_panel.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::editor {
namespace {

constexpr size_t kMaxDisplayedRowsPerGroup = 200;

const char* PanelSpritePhaseLabel(int phase) {
  switch (phase) {
    case 0:
      return "Beginning";
    case 1:
      return "Pendants";
    case 2:
      return "Crystals";
    default:
      return "Unknown";
  }
}

ImVec4 FindingTintColor(const OverworldDiagnosticFinding& f) {
  if (f.severity == OverworldDiagnosticSeverity::kError) {
    return gui::GetErrorVec4();
  }
  return gui::GetWarningVec4();
}

std::string TruncateToWidth(const std::string& text, float max_width) {
  if (max_width <= 8.0f || ImGui::CalcTextSize(text.c_str()).x <= max_width) {
    return text;
  }
  const float ellipsis_w = ImGui::CalcTextSize("...").x;
  size_t lo = 0;
  size_t hi = text.size();
  while (lo < hi) {
    const size_t mid = lo + (hi - lo + 1) / 2;
    const std::string candidate = text.substr(0, mid);
    if (ImGui::CalcTextSize(candidate.c_str()).x + ellipsis_w <= max_width) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return text.substr(0, lo) + "...";
}

void DrawFindingRow(const OverworldDiagnosticFinding& f, int row_idx,
                    bool is_selected, float avail_width, bool* out_clicked) {
  ImGui::PushID(row_idx);
  const ImVec4 sev_color = FindingTintColor(f);
  const ImVec4 primary = gui::GetPrimaryVec4();

  const char* sev_badge = f.severity == OverworldDiagnosticSeverity::kError
                              ? ICON_MD_ERROR
                              : ICON_MD_WARNING;
  const std::string full_text =
      f.sprite_id >= 0
          ? absl::StrFormat("%s [%s] $%02X (%d,%d) Spr $%02X  %s", sev_badge,
                            f.code.c_str(), f.map_id, f.local_tile_x,
                            f.local_tile_y, f.sprite_id, f.summary.c_str())
          : absl::StrFormat("%s [%s] $%02X (%d,%d) $%03X  %s", sev_badge,
                            f.code.c_str(), f.map_id, f.local_tile_x,
                            f.local_tile_y, f.tile16_id, f.summary.c_str());
  const float text_max_w =
      std::max(gui::ScaledPx(48.0f),
               avail_width - ImGui::GetStyle().FramePadding.x * 2.0f);
  const std::string label =
      TruncateToWidth(full_text, text_max_w) + "##DiagRow";

  bool clicked = false;
  {
    std::optional<gui::StyleColorGuard> header_guard;
    if (is_selected) {
      ImVec4 bg = primary;
      bg.w = 0.22f;
      header_guard.emplace(ImGuiCol_Header, bg);
    }
    gui::StyleColorGuard text_guard(ImGuiCol_Text,
                                    is_selected ? primary : sev_color);
    clicked = ImGui::Selectable(label.c_str(), is_selected,
                                ImGuiSelectableFlags_SpanAvailWidth);
  }

  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    if (ImGui::
            BeginTooltip()) {  // yaze-lint: allow-tooltip (inspector row details)
      if (f.sprite_id >= 0) {
        ImGui::TextColored(
            primary, "%s  |  Map $%02X (%d, %d)  |  Sprite $%02X (%s)",
            f.code.c_str(), f.map_id, f.local_tile_x, f.local_tile_y,
            f.sprite_id, PanelSpritePhaseLabel(f.sprite_phase));
        ImGui::TextColored(
            sev_color, "Severity: %s  |  Slot %d -> Loaded %s",
            OverworldDiagnosticSeverityLabel(f.severity), f.gfx_slot,
            f.gfx_sheet >= 0 ? absl::StrFormat("$%02X", f.gfx_sheet).c_str()
                             : "-");
      } else {
        ImGui::TextColored(primary,
                           "%s  |  Map $%02X (%d, %d)  |  Tile16 $%03X",
                           f.code.c_str(), f.map_id, f.local_tile_x,
                           f.local_tile_y, f.tile16_id);
        ImGui::TextColored(sev_color, "Severity: %s  |  Scope: %s",
                           OverworldDiagnosticSeverityLabel(f.severity),
                           OverworldDiagnosticSubQuadLabel(f.sub_quad));
        if (f.tile8_id != 0 || f.tile_type != 0 || f.gfx_sheet >= 0) {
          ImGui::TextDisabled(
              "Tile8: $%03X  TileType: $%02X  Sheet: %s", f.tile8_id,
              f.tile_type,
              f.gfx_sheet >= 0 ? absl::StrFormat("$%02X", f.gfx_sheet).c_str()
                               : "-");
        }
      }
      ImGui::Separator();
      ImGui::TextWrapped("%s", f.detail.c_str());
      ImGui::TextDisabled("Click row to jump & center canvas");
      ImGui::EndTooltip();
    }
  }

  if (clicked) {
    *out_clicked = true;
  }
  ImGui::PopID();
}

}  // namespace

std::string OverworldDiagnosticsPanel::GetId() const {
  return OverworldPanelIds::kDiagnostics;
}

void OverworldDiagnosticsPanel::set_search_text(const std::string& text) {
  std::snprintf(search_buf_.data(), search_buf_.size(), "%s", text.c_str());
}

bool OverworldDiagnosticsPanel::MatchesFilter(
    const OverworldDiagnosticFinding& finding) const {
  if (errors_only_ && finding.severity != OverworldDiagnosticSeverity::kError) {
    return false;
  }
  switch (finding.rule) {
    case OverworldDiagnosticRule::kSeamMismatch:
      if (!show_seam_rule_) {
        return false;
      }
      break;
    case OverworldDiagnosticRule::kCliffTileTypeLeak:
      if (!show_cliff_rule_) {
        return false;
      }
      break;
    case OverworldDiagnosticRule::kGfxIntegrity:
      if (!show_gfx_rule_) {
        return false;
      }
      break;
    case OverworldDiagnosticRule::kSpriteSheetMismatch:
      if (!show_sprite_gfx_rule_) {
        return false;
      }
      break;
  }

  const std::string needle(search_buf_.data());
  if (!needle.empty()) {
    const std::string map_hex = absl::StrFormat("%02X", finding.map_id);
    const std::string tile_hex = absl::StrFormat("%03X", finding.tile16_id);
    const std::string sprite_hex =
        finding.sprite_id >= 0 ? absl::StrFormat("%02X", finding.sprite_id)
                               : std::string();
    const bool matched = absl::StrContainsIgnoreCase(finding.code, needle) ||
                         absl::StrContainsIgnoreCase(finding.summary, needle) ||
                         absl::StrContainsIgnoreCase(finding.detail, needle) ||
                         absl::StrContainsIgnoreCase(map_hex, needle) ||
                         absl::StrContainsIgnoreCase(tile_hex, needle) ||
                         (!sprite_hex.empty() &&
                          absl::StrContainsIgnoreCase(sprite_hex, needle));
    if (!matched) {
      return false;
    }
  }
  return true;
}

std::vector<OverworldDiagnosticFinding>
OverworldDiagnosticsPanel::CollectFilteredFindings(
    OverworldEditor* editor) const {
  std::vector<OverworldDiagnosticFinding> results;
  if (editor == nullptr || !editor->overworld().is_loaded()) {
    return results;
  }

  const auto& overworld = editor->overworld();
  const Rom* rom = editor->rom();
  const int max_maps = overworld.inspected_map_count();
  const int current_map = editor->current_map_id();
  const int current_world = editor->current_world();

  int start_map = 0;
  int end_map = max_maps;
  switch (scope_) {
    case OverworldDiagnosticsScope::kCurrentMap:
      start_map = std::clamp(current_map, 0, std::max(0, max_maps - 1));
      end_map = max_maps > 0 ? start_map + 1 : 0;
      break;
    case OverworldDiagnosticsScope::kCurrentWorld:
      start_map = current_world == 0
                      ? 0
                      : (current_world == 1 ? zelda3::kDarkWorldMapIdStart
                                            : zelda3::kSpecialWorldMapIdStart);
      end_map = std::min(max_maps, start_map + 0x40);
      break;
    case OverworldDiagnosticsScope::kAllMaps:
      start_map = 0;
      end_map = max_maps;
      break;
  }

  auto* overlay = editor->diagnostics_overlay();
  for (int map_id = start_map; map_id < end_map; ++map_id) {
    OverworldMapDiagnosticReport local_report;
    const OverworldMapDiagnosticReport* report = nullptr;
    if (overlay != nullptr) {
      report = &overlay->GetOrComputeReport(overworld, rom, map_id);
    } else {
      local_report = AnalyzeOverworldMapDiagnostics(overworld, rom, map_id);
      report = &local_report;
    }
    if (!report->valid) {
      continue;
    }
    for (const auto& finding : report->findings) {
      if (MatchesFilter(finding)) {
        results.push_back(finding);
      }
    }
  }

  std::sort(results.begin(), results.end(),
            [](const OverworldDiagnosticFinding& a,
               const OverworldDiagnosticFinding& b) {
              if (a.severity != b.severity) {
                return a.severity > b.severity;  // Errors first
              }
              if (a.rule != b.rule) {
                return static_cast<int>(a.rule) < static_cast<int>(b.rule);
              }
              if (a.map_id != b.map_id) {
                return a.map_id < b.map_id;
              }
              if (a.local_tile_y != b.local_tile_y) {
                return a.local_tile_y < b.local_tile_y;
              }
              return a.local_tile_x < b.local_tile_x;
            });

  return results;
}

void OverworldDiagnosticsPanel::JumpToFinding(
    OverworldEditor* editor, const OverworldDiagnosticFinding& finding) const {
  if (editor == nullptr) {
    return;
  }
  if (auto* overlay = editor->diagnostics_overlay()) {
    OverworldDiagnosticHighlight highlight;
    highlight.map_id = finding.map_id;
    highlight.local_tile_x = finding.local_tile_x;
    highlight.local_tile_y = finding.local_tile_y;
    highlight.quadrant_index = finding.quadrant_index;
    overlay->set_highlighted_target(highlight);
  }
  editor->LocateOverworldTile(finding.map_id, finding.world_tile_x,
                              finding.world_tile_y);
}

void OverworldDiagnosticsPanel::Draw(bool* p_open) {
  DrawForEditor(CurrentOverworldEditor(), p_open);
}

void OverworldDiagnosticsPanel::DrawForEditor(OverworldEditor* editor,
                                              bool* /*p_open*/) {
  if (editor == nullptr || !editor->overworld().is_loaded()) {
    ImGui::TextDisabled("Load a ROM to inspect overworld diagnostics.");
    return;
  }

  auto* overlay = editor->diagnostics_overlay();
  const ImVec4 primary = gui::GetPrimaryVec4();
  const ImVec4 error_col = gui::GetErrorVec4();
  const ImVec4 warn_col = gui::GetWarningVec4();
  const ImVec4 success_col = gui::GetSuccessVec4();

  // Top action strip: opt-in overlay toggle + rescan button
  const bool overlay_on = overlay != nullptr && overlay->visible();
  const char* overlay_label = overlay_on ? ICON_MD_VISIBILITY " Overlay ON"
                                         : ICON_MD_VISIBILITY_OFF " Overlay";
  if (gui::ToggleButton(overlay_label, overlay_on)) {
    if (overlay != nullptr) {
      overlay->set_visible(!overlay_on);
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Toggle canvas seam/cliff/GFX overlay markers");
  }

  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_REFRESH " Rescan##OverworldDiagRescan")) {
    editor->InvalidateDiagnosticsCache(-1);
  }

  const auto findings = CollectFilteredFindings(editor);
  int error_count = 0;
  int warning_count = 0;
  for (const auto& f : findings) {
    if (f.severity == OverworldDiagnosticSeverity::kError) {
      ++error_count;
    } else {
      ++warning_count;
    }
  }

  // Summary strip using semantic colors & primary accent
  ImGui::Spacing();
  if (findings.empty()) {
    gui::ColoredTextF(success_col, ICON_MD_CHECK_CIRCLE " 0 issues in scope");
  } else {
    gui::ColoredTextF(error_col, ICON_MD_ERROR " %d err", error_count);
    ImGui::SameLine();
    gui::ColoredTextF(warn_col, ICON_MD_WARNING " %d warn", warning_count);
    ImGui::SameLine();
    gui::ColoredTextF(primary, "(%zu shown)", findings.size());
  }

  ImGui::Separator();

  // Collapsible filter controls
  if (ImGui::CollapsingHeader(ICON_MD_FILTER_LIST " Filters & Rules",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    const float avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const bool stack_combos = avail_x < gui::ScaledPx(250.0f);
    const float combo_w =
        stack_combos
            ? avail_x
            : std::max(gui::ScaledPx(96.0f),
                       (avail_x - ImGui::GetStyle().ItemSpacing.x) * 0.49f);

    const char* scope_items[] = {"Current Map", "Current World", "All Maps"};
    int scope_idx = static_cast<int>(scope_);
    ImGui::SetNextItemWidth(combo_w);
    if (ImGui::Combo("##DiagScope", &scope_idx, scope_items, 3)) {
      scope_ = static_cast<OverworldDiagnosticsScope>(scope_idx);
    }

    if (!stack_combos) {
      ImGui::SameLine();
    }
    const char* group_items[] = {"By Rule", "By Map"};
    int group_idx = static_cast<int>(grouping_);
    ImGui::SetNextItemWidth(combo_w);
    if (ImGui::Combo("##DiagGroup", &group_idx, group_items, 2)) {
      grouping_ = static_cast<OverworldDiagnosticsGrouping>(group_idx);
    }

    // Place checkboxes in wrapping rows within avail_x
    struct RuleToggle {
      const char* label;
      bool* ptr;
      void (OverworldDiagnosticsOverlay::*setter)(bool);
    };
    const std::array<RuleToggle, 5> toggles = {{
        {"SEAM-001", &show_seam_rule_,
         &OverworldDiagnosticsOverlay::set_show_seam_rule},
        {"CLIFF-TT-001", &show_cliff_rule_,
         &OverworldDiagnosticsOverlay::set_show_cliff_rule},
        {"GFX-INT-001", &show_gfx_rule_,
         &OverworldDiagnosticsOverlay::set_show_gfx_rule},
        {"SPR-GFX-001", &show_sprite_gfx_rule_,
         &OverworldDiagnosticsOverlay::set_show_sprite_gfx_rule},
        {"Errors only", &errors_only_,
         &OverworldDiagnosticsOverlay::set_errors_only},
    }};
    float line_used = 0.0f;
    for (size_t i = 0; i < toggles.size(); ++i) {
      const auto& t = toggles[i];
      const float w = ImGui::GetFrameHeight() + ImGui::CalcTextSize(t.label).x +
                      ImGui::GetStyle().ItemInnerSpacing.x +
                      ImGui::GetStyle().ItemSpacing.x;
      if (i > 0 && line_used + w <= avail_x) {
        ImGui::SameLine();
        line_used += w;
      } else {
        line_used = w;
      }
      if (ImGui::Checkbox(t.label, t.ptr) && overlay != nullptr) {
        (overlay->*t.setter)(*t.ptr);
      }
    }

    gui::SearchBox("##OverworldDiagSearch", search_buf_.data(),
                   search_buf_.size(), "Filter map, Tile16, rule...", avail_x);
  }

  ImGui::Separator();

  const OverworldDiagnosticHighlight active_hl =
      overlay != nullptr ? overlay->highlighted_target()
                         : OverworldDiagnosticHighlight{};

  auto is_finding_highlighted = [&](const OverworldDiagnosticFinding& f) {
    return active_hl.valid() && active_hl.map_id == f.map_id &&
           active_hl.local_tile_x == f.local_tile_x &&
           active_hl.local_tile_y == f.local_tile_y;
  };

  if (findings.empty()) {
    ImGui::TextDisabled("No findings match the current scope/filters.");
    return;
  }

  int row_uid = 0;
  const float list_avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  auto draw_group_rows =
      [&](const std::string& hdr,
          const std::vector<const OverworldDiagnosticFinding*>& bucket,
          const std::string& overflow_label) {
        if (!ImGui::CollapsingHeader(hdr.c_str(),
                                     ImGuiTreeNodeFlags_DefaultOpen)) {
          return;
        }
        const size_t shown = std::min(bucket.size(), kMaxDisplayedRowsPerGroup);
        for (size_t i = 0; i < shown; ++i) {
          const auto* f = bucket[i];
          bool clicked = false;
          DrawFindingRow(*f, row_uid++, is_finding_highlighted(*f),
                         list_avail_x, &clicked);
          if (clicked) {
            JumpToFinding(editor, *f);
          }
        }
        if (bucket.size() > shown) {
          ImGui::TextDisabled("... and %zu more (%s)", bucket.size() - shown,
                              overflow_label.c_str());
        }
      };

  if (grouping_ == OverworldDiagnosticsGrouping::kByRule) {
    const std::array<OverworldDiagnosticRule, 4> rules = {
        OverworldDiagnosticRule::kSeamMismatch,
        OverworldDiagnosticRule::kCliffTileTypeLeak,
        OverworldDiagnosticRule::kGfxIntegrity,
        OverworldDiagnosticRule::kSpriteSheetMismatch,
    };
    for (const auto rule : rules) {
      std::vector<const OverworldDiagnosticFinding*> bucket;
      for (const auto& f : findings) {
        if (f.rule == rule) {
          bucket.push_back(&f);
        }
      }
      if (bucket.empty()) {
        continue;
      }
      const std::string hdr = absl::StrFormat(
          "%s - %s (%zu)##RuleHdr_%d", OverworldDiagnosticRuleCode(rule),
          OverworldDiagnosticRuleLabel(rule), bucket.size(),
          static_cast<int>(rule));
      draw_group_rows(hdr, bucket, "narrow filter or scope");
    }
  } else {
    std::map<int, std::vector<const OverworldDiagnosticFinding*>> by_map;
    for (const auto& f : findings) {
      by_map[f.map_id].push_back(&f);
    }
    for (const auto& [map_id, bucket] : by_map) {
      const std::string hdr =
          absl::StrFormat("Map $%02X (%zu finding%s)##MapHdr_%02X", map_id,
                          bucket.size(), bucket.size() == 1 ? "" : "s", map_id);
      draw_group_rows(hdr, bucket, absl::StrFormat("Map $%02X", map_id));
    }
  }
}

REGISTER_PANEL(OverworldDiagnosticsPanel);

}  // namespace yaze::editor
