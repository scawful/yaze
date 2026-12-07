#include "app/gui/widgets/empty_state.h"

#include <algorithm>
#include <cmath>

#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"

namespace yaze {
namespace gui {

namespace {

constexpr float kGridUnit = 4.0f;

float SnapToGrid(float value) {
  return std::floor(std::max(0.0f, value) / kGridUnit) * kGridUnit;
}

void CenterNextItem(float width) {
  const float avail = ImGui::GetContentRegionAvail().x;
  if (avail > width) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - width) * 0.5f);
  }
}

}  // namespace

float ComputeEmptyStateTopPadding(float avail_height, float content_height,
                                  bool compact) {
  const float min_top_pad = compact ? 8.0f : 24.0f;
  // Compact empty states sit inline inside drawers/inspectors alongside other
  // sections; applying full-pane vertical slack would push sibling sections
  // off the bottom of the pane.
  if (compact) {
    return min_top_pad;
  }
  const float min_bottom_pad = 16.0f;
  if (avail_height <= 0.0f || content_height < 0.0f) {
    return min_top_pad;
  }
  const float slack = avail_height - content_height;
  if (slack <= min_top_pad + min_bottom_pad) {
    return min_top_pad;
  }
  const float optical_top = SnapToGrid(slack * kEmptyStateOpticalVerticalBias);
  return std::max(min_top_pad, optical_top);
}

bool DrawEmptyState(const EmptyStateOptions& options) {
  const bool has_icon = options.icon && options.icon[0] != '\0';
  const bool has_title = options.title && options.title[0] != '\0';
  const bool has_detail = options.detail && options.detail[0] != '\0';
  const bool has_action =
      options.action_label && options.action_label[0] != '\0';
  if (!has_icon && !has_title && !has_detail) {
    return false;
  }

  // Enforce a strict 4/8px spacing rhythm (4px compact, 8px standard).
  const float rhythm = options.compact ? 4.0f : 8.0f;
  const float item_gap = rhythm;
  const float action_gap = rhythm * 2.0f;
  const float bottom_pad = options.compact ? 8.0f : 16.0f;

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float safe_avail_x = std::max(1.0f, avail.x);
  const float detail_wrap_w =
      std::max(1.0f, safe_avail_x * (options.compact ? 0.95f : 0.85f));
  const float item_spacing_y = ImGui::GetStyle().ItemSpacing.y;

  // Estimate block height before laying out so optical centering places the
  // block around ~45% vertical midpoint instead of sagging at geometric 50%.
  float estimated_height = 0.0f;
  auto add_section = [&](float section_h, float gap_before) {
    if (estimated_height > 0.0f) {
      estimated_height += gap_before + item_spacing_y;
    }
    estimated_height += section_h;
  };
  if (has_icon) {
    add_section(ImGui::CalcTextSize(options.icon).y, 0.0f);
  }
  if (has_title) {
    const float title_h =
        ImGui::CalcTextSize(options.title, nullptr, false, safe_avail_x).y;
    add_section(title_h, item_gap);
  }
  if (has_detail) {
    const float detail_h =
        ImGui::CalcTextSize(options.detail, nullptr, false, detail_wrap_w).y;
    add_section(detail_h, item_gap);
  }
  if (has_action) {
    add_section(ImGui::GetFrameHeight(), action_gap);
  }

  const float top_pad =
      ComputeEmptyStateTopPadding(avail.y, estimated_height, options.compact);
  ImGui::Dummy(ImVec2(0.0f, top_pad));

  bool drew_section = false;
  if (has_icon) {
    const ImVec2 icon_size = ImGui::CalcTextSize(options.icon);
    CenterNextItem(std::min(icon_size.x, safe_avail_x));
    ColoredText(options.icon, GetDisabledColor());
    drew_section = true;
  }

  if (has_title) {
    if (drew_section) {
      ImGui::Dummy(ImVec2(0.0f, item_gap));
    }
    const ImVec2 title_size = ImGui::CalcTextSize(options.title);
    CenterNextItem(std::min(title_size.x, safe_avail_x));
    StyleColorGuard title_color(
        ImGuiCol_Text, ResolveSemanticColor(SemanticColor::OnSurfaceVariant));
    ImGui::TextWrapped("%s", options.title);
    drew_section = true;
  }

  if (has_detail) {
    if (drew_section) {
      ImGui::Dummy(ImVec2(0.0f, item_gap));
    }
    const float indent = std::max(0.0f, (safe_avail_x - detail_wrap_w) * 0.5f);
    if (indent > 0.0f) {
      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
    }
    {
      TextWrapScope wrap_scope(ImGui::GetCursorPosX() + detail_wrap_w);
      ImGui::TextDisabled("%s", options.detail);
    }
    drew_section = true;
  }

  bool clicked = false;
  if (has_action) {
    if (drew_section) {
      ImGui::Dummy(ImVec2(0.0f, action_gap));
    }
    const ImVec2 label_size = ImGui::CalcTextSize(options.action_label);
    const float button_width = std::min(
        label_size.x + ImGui::GetStyle().FramePadding.x * 4.0f, safe_avail_x);
    CenterNextItem(button_width);
    if (PrimaryButton(options.action_label, ImVec2(button_width, 0.0f))) {
      clicked = true;
      if (options.on_action) {
        options.on_action();
      }
    }
  }

  ImGui::Dummy(ImVec2(0.0f, bottom_pad));
  return clicked;
}

EmptyStateOptions EmptyNoRom(bool compact) {
  EmptyStateOptions opts;
  opts.icon = ICON_MD_FOLDER_OPEN;
  opts.title = "Open a ROM";
  opts.detail =
      "Use File > Open ROM / Project, or drop a .sfc / .smc file onto the "
      "window.";
  opts.compact = compact;
  return opts;
}

EmptyStateOptions EmptyNoSelection(bool compact) {
  EmptyStateOptions opts;
  opts.icon = ICON_MD_TOUCH_APP;
  opts.title = "Select something";
  opts.detail =
      "Click an object in the active editor to view and edit its properties. "
      "Dungeon: rooms, objects, sprites. Overworld: maps, tiles, entities. "
      "Graphics: sheets, palettes.";
  opts.compact = compact;
  return opts;
}

EmptyStateOptions EmptySelectInCanvas(bool compact) {
  EmptyStateOptions opts;
  opts.icon = ICON_MD_MOUSE;
  opts.title = "Select in the canvas";
  opts.detail =
      "Click a room object, door, sprite, or item to inspect it here. "
      "Shift-click and drag to multi-select. Use placement panels to add new "
      "entities.";
  opts.compact = compact;
  return opts;
}

EmptyStateOptions EmptyNoProject(bool compact) {
  EmptyStateOptions opts;
  opts.icon = ICON_MD_FOLDER_SPECIAL;
  opts.title = "Open a project";
  opts.detail =
      "Create or open a .yaze project via File > New Project / Open to manage "
      "ROM versioning, snapshots, and project settings.";
  opts.compact = compact;
  return opts;
}

EmptyStateOptions EmptyLoading(const char* what, bool compact) {
  EmptyStateOptions opts;
  opts.icon = ICON_MD_HOURGLASS_EMPTY;
  opts.title = "Loading…";
  opts.detail = what;
  opts.compact = compact;
  return opts;
}

}  // namespace gui
}  // namespace yaze
