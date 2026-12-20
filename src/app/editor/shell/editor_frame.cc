#include "app/editor/shell/editor_frame.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

#include "absl/strings/str_format.h"
#include "app/editor/system/session/user_settings.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/panel_splitter.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

namespace {

constexpr const char* kDragPayloadViewMove = "YAZE_EDITOR_VIEW_MOVE";

int FindFillIndex(const std::vector<EditorViewStackInput>& specs,
                  int* out_open_count, int* out_last_open) {
  int fill = -1;
  int last_open = -1;
  int open_count = 0;
  for (int i = 0; i < static_cast<int>(specs.size()); ++i) {
    if (!specs[i].open) {
      continue;
    }
    ++open_count;
    last_open = i;
    if (specs[i].fill && fill < 0) {
      fill = i;
    }
  }
  if (fill < 0) {
    fill = last_open;
  }
  if (out_open_count) {
    *out_open_count = open_count;
  }
  if (out_last_open) {
    *out_last_open = last_open;
  }
  return fill;
}

std::string NormalizeAutomationPrefix(std::string_view prefix) {
  if (prefix.empty()) {
    return "Editor/";
  }
  std::string out(prefix);
  if (out.back() != '/') {
    out.push_back('/');
  }
  return out;
}

}  // namespace

EditorViewStackLayout ResolveEditorViewStackHeights(
    const std::vector<EditorViewStackInput>& specs, float available_px,
    float em_px, float header_px, float splitter_px) {
  EditorViewStackLayout layout;
  layout.heights_px.assign(specs.size(), 0.0f);
  if (specs.empty()) {
    return layout;
  }

  const float safe_em = std::max(em_px, 1.0f);
  const float safe_avail = std::max(available_px, 0.0f);
  const float safe_header = std::max(header_px, 0.0f);
  const float safe_splitter = std::max(splitter_px, 0.0f);

  int open_count = 0;
  int last_open = -1;
  const int fill = FindFillIndex(specs, &open_count, &last_open);
  if (open_count == 0) {
    layout.content_height_px = safe_header * static_cast<float>(specs.size());
    layout.needs_scroll = layout.content_height_px > safe_avail + 0.5f;
    return layout;
  }

  const float fixed = safe_header * static_cast<float>(specs.size()) +
                      safe_splitter * static_cast<float>(open_count - 1);
  const float body = std::max(0.0f, safe_avail - fixed);
  const float fill_min = std::max(0.0f, specs[fill].min_em) * safe_em;

  float want = 0.0f;
  float floor_sum = 0.0f;
  for (int i = 0; i < static_cast<int>(specs.size()); ++i) {
    if (!specs[i].open || i == fill) {
      continue;
    }
    const float min_px = std::max(0.0f, specs[i].min_em) * safe_em;
    const float pref_px =
        std::max(std::max(0.0f, specs[i].preferred_em) * safe_em, min_px);
    layout.heights_px[i] = pref_px;
    want += pref_px;
    floor_sum += min_px;
  }

  const float room_for_others = std::max(floor_sum, body - fill_min);
  if (want > room_for_others && want > floor_sum) {
    const float keep = (room_for_others - floor_sum) / (want - floor_sum);
    for (int i = 0; i < static_cast<int>(specs.size()); ++i) {
      if (!specs[i].open || i == fill) {
        continue;
      }
      const float min_px = std::max(0.0f, specs[i].min_em) * safe_em;
      layout.heights_px[i] = min_px + (layout.heights_px[i] - min_px) * keep;
    }
    want = room_for_others;
  }

  layout.heights_px[fill] = std::max(fill_min, body - want);
  float total_body = 0.0f;
  for (float& h : layout.heights_px) {
    h = std::floor(h);
    total_body += h;
  }
  layout.content_height_px = fixed + total_body;
  layout.needs_scroll = layout.content_height_px > safe_avail + 0.5f;
  return layout;
}

bool ApplyEditorStackSplitterDrag(std::vector<EditorViewStackInput>& specs,
                                  int splitter_after_index, float delta_em,
                                  float max_preferred_em) {
  if (splitter_after_index < 0 ||
      splitter_after_index >= static_cast<int>(specs.size()) ||
      !specs[splitter_after_index].open || !std::isfinite(delta_em) ||
      std::fabs(delta_em) < 1e-5f) {
    return false;
  }

  int next_open = -1;
  for (int j = splitter_after_index + 1; j < static_cast<int>(specs.size());
       ++j) {
    if (specs[j].open) {
      next_open = j;
      break;
    }
  }
  if (next_open < 0) {
    return false;
  }

  const int fill_index = FindFillIndex(specs, nullptr, nullptr);
  if (fill_index < 0) {
    return false;
  }

  auto clamp_pref = [max_preferred_em](const EditorViewStackInput& s,
                                       float val) {
    const float lo = std::max(0.5f, s.min_em);
    const float hi = std::max(lo, max_preferred_em);
    return std::clamp(val, lo, hi);
  };

  if (splitter_after_index == fill_index) {
    // Fill sits above `next_open`: dragging down expands fill and shrinks next.
    specs[next_open].preferred_em =
        clamp_pref(specs[next_open], specs[next_open].preferred_em - delta_em);
    return true;
  }

  if (splitter_after_index < fill_index) {
    // Non-fill section above `fill`: dragging down grows section directly,
    // absorbed by `fill` (or next sections below).
    specs[splitter_after_index].preferred_em =
        clamp_pref(specs[splitter_after_index],
                   specs[splitter_after_index].preferred_em + delta_em);
    return true;
  }

  // Both `splitter_after_index` and `next_open` sit below `fill`. Transfer
  // height directly between the two neighbours so the dragged border follows
  // the cursor 1:1 without pushing `fill` above.
  const float min_i = std::max(0.5f, specs[splitter_after_index].min_em);
  const float hi_i = std::max(min_i, max_preferred_em);
  const float min_j = std::max(0.5f, specs[next_open].min_em);
  const float hi_j = std::max(min_j, max_preferred_em);
  const float min_delta =
      std::max(min_i - specs[splitter_after_index].preferred_em,
               specs[next_open].preferred_em - hi_j);
  const float max_delta =
      std::min(hi_i - specs[splitter_after_index].preferred_em,
               specs[next_open].preferred_em - min_j);
  if (min_delta > max_delta) {
    return false;
  }
  const float applied = std::clamp(delta_em, min_delta, max_delta);
  specs[splitter_after_index].preferred_em =
      clamp_pref(specs[splitter_after_index],
                 specs[splitter_after_index].preferred_em + applied);
  specs[next_open].preferred_em =
      clamp_pref(specs[next_open], specs[next_open].preferred_em - applied);
  return std::fabs(applied) > 1e-5f;
}

void EditorFrameState::EnsureViewsInitialized(
    const std::vector<EditorViewSpec>& specs) {
  int next_left = 0;
  int next_right = 0;
  for (const auto& [id, runtime] : views) {
    (void)id;
    if (runtime.order < 0) {
      continue;
    }
    if (runtime.side == EditorFrameSide::kLeft) {
      next_left = std::max(next_left, runtime.order + 1);
    } else {
      next_right = std::max(next_right, runtime.order + 1);
    }
  }
  for (const auto& spec : specs) {
    if (spec.id.empty()) {
      continue;
    }
    auto [it, inserted] = views.try_emplace(spec.id);
    if (inserted) {
      it->second.side = spec.default_side;
      it->second.open = spec.open;
      it->second.visible = true;
      it->second.preferred_em = std::max(spec.preferred_em, spec.min_em);
      it->second.order = (spec.default_side == EditorFrameSide::kLeft)
                             ? next_left++
                             : next_right++;
    } else if (it->second.order < 0) {
      it->second.order = (it->second.side == EditorFrameSide::kLeft)
                             ? next_left++
                             : next_right++;
    }
  }
  NormalizeViewOrder(specs);
}

void EditorFrameState::ResetLayout(const std::vector<EditorViewSpec>& specs,
                                   float default_left_width_em,
                                   float default_right_width_em) {
  left_width_em =
      (std::isfinite(default_left_width_em) && default_left_width_em > 0.0f)
          ? default_left_width_em
          : 18.0f;
  right_width_em =
      (std::isfinite(default_right_width_em) && default_right_width_em > 0.0f)
          ? default_right_width_em
          : 22.0f;
  show_left = true;
  show_right = true;
  views.clear();
  EnsureViewsInitialized(specs);
}

std::vector<std::string> EditorFrameState::OrderedViewIds(
    EditorFrameSide side, bool visible_only) const {
  struct Entry {
    int order = std::numeric_limits<int>::max();
    std::string id;
  };
  std::vector<Entry> entries;
  for (const auto& [id, runtime] : views) {
    if (runtime.side != side) {
      continue;
    }
    if (visible_only && !runtime.visible) {
      continue;
    }
    entries.push_back({.order = runtime.order >= 0
                                    ? runtime.order
                                    : std::numeric_limits<int>::max(),
                       .id = id});
  }
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
    if (a.order != b.order) {
      return a.order < b.order;
    }
    return a.id < b.id;
  });
  std::vector<std::string> ordered;
  ordered.reserve(entries.size());
  for (auto& entry : entries) {
    ordered.push_back(std::move(entry.id));
  }
  return ordered;
}

void EditorFrameState::NormalizeViewOrder(
    const std::vector<EditorViewSpec>& specs) {
  std::map<std::string, size_t> spec_index;
  for (size_t i = 0; i < specs.size(); ++i) {
    if (!specs[i].id.empty()) {
      spec_index.try_emplace(specs[i].id, i);
    }
  }
  for (EditorFrameSide side :
       {EditorFrameSide::kLeft, EditorFrameSide::kRight}) {
    struct Entry {
      int order = std::numeric_limits<int>::max();
      size_t spec_idx = std::numeric_limits<size_t>::max();
      std::string id;
    };
    std::vector<Entry> entries;
    for (const auto& [id, runtime] : views) {
      if (runtime.side != side) {
        continue;
      }
      const auto idx_it = spec_index.find(id);
      entries.push_back({.order = runtime.order >= 0
                                      ? runtime.order
                                      : std::numeric_limits<int>::max(),
                         .spec_idx = idx_it != spec_index.end()
                                         ? idx_it->second
                                         : std::numeric_limits<size_t>::max(),
                         .id = id});
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry& a, const Entry& b) {
                if (a.order != b.order) {
                  return a.order < b.order;
                }
                if (a.spec_idx != b.spec_idx) {
                  return a.spec_idx < b.spec_idx;
                }
                return a.id < b.id;
              });
    for (int idx = 0; idx < static_cast<int>(entries.size()); ++idx) {
      views[entries[idx].id].order = idx;
    }
  }
}

bool EditorFrameState::MoveViewUp(const std::string& id) {
  const auto it = views.find(id);
  if (it == views.end()) {
    return false;
  }
  const EditorFrameSide side = it->second.side;
  const std::vector<std::string> visible_ids = OrderedViewIds(side, true);
  const auto vis_pos = std::find(visible_ids.begin(), visible_ids.end(), id);
  if (vis_pos == visible_ids.end() || vis_pos == visible_ids.begin()) {
    return false;
  }
  const std::string& neighbor_id = *(vis_pos - 1);
  return MoveViewBefore(id, side, neighbor_id);
}

bool EditorFrameState::MoveViewDown(const std::string& id) {
  const auto it = views.find(id);
  if (it == views.end()) {
    return false;
  }
  const EditorFrameSide side = it->second.side;
  const std::vector<std::string> visible_ids = OrderedViewIds(side, true);
  const auto vis_pos = std::find(visible_ids.begin(), visible_ids.end(), id);
  if (vis_pos == visible_ids.end() || (vis_pos + 1) == visible_ids.end()) {
    return false;
  }
  const std::string& neighbor_id = *(vis_pos + 1);
  // Find the entry immediately after `neighbor_id` in all-views order.
  std::vector<std::string> all_ids = OrderedViewIds(side, false);
  const auto neighbor_pos =
      std::find(all_ids.begin(), all_ids.end(), neighbor_id);
  if (neighbor_pos == all_ids.end()) {
    return false;
  }
  const std::string after_neighbor =
      (neighbor_pos + 1) != all_ids.end() ? *(neighbor_pos + 1) : std::string();
  return MoveViewBefore(id, side, after_neighbor);
}

bool EditorFrameState::MoveViewBefore(const std::string& drag_id,
                                      EditorFrameSide target_side,
                                      const std::string& before_id) {
  const auto drag_it = views.find(drag_id);
  if (drag_it == views.end() || drag_id == before_id) {
    return false;
  }
  const EditorFrameSide old_side = drag_it->second.side;
  const std::vector<std::string> before_target =
      OrderedViewIds(target_side, false);

  std::vector<std::string> target_order = before_target;
  target_order.erase(
      std::remove(target_order.begin(), target_order.end(), drag_id),
      target_order.end());
  auto insert_pos = target_order.end();
  if (!before_id.empty()) {
    insert_pos = std::find(target_order.begin(), target_order.end(), before_id);
  }
  target_order.insert(insert_pos, drag_id);

  if (old_side == target_side && target_order == before_target) {
    return false;
  }

  drag_it->second.side = target_side;
  for (int idx = 0; idx < static_cast<int>(target_order.size()); ++idx) {
    views[target_order[idx]].order = idx;
  }
  if (old_side != target_side) {
    const std::vector<std::string> old_order = OrderedViewIds(old_side, false);
    for (int idx = 0; idx < static_cast<int>(old_order.size()); ++idx) {
      views[old_order[idx]].order = idx;
    }
  }
  return true;
}

EditorFrameSidebarWidthsPx ResolveEditorFrameSidebarWidthsPx(
    const EditorFrameConfig& config, const EditorFrameState& state,
    float total_width_px, float em_px, float splitter_reserve_px,
    bool render_left, bool render_right) {
  EditorFrameSidebarWidthsPx out;
  const float safe_em = std::max(em_px, 1.0f);
  const float safe_total = std::max(total_width_px, 1.0f);
  const float min_side_px =
      std::max(1.0f, config.min_sidebar_width_em) * safe_em;
  const float max_side_cfg_px =
      std::max(min_side_px, config.max_sidebar_width_em * safe_em);
  const float safe_splitter = std::max(0.0f, splitter_reserve_px);
  const float min_center_w = std::max(safe_em * 16.0f, safe_total * 0.25f);
  const float avail_for_sides =
      std::max(0.0f, safe_total - min_center_w - safe_splitter);
  const int active_sides = (render_left ? 1 : 0) + (render_right ? 1 : 0);
  const float effective_min_side =
      active_sides > 0
          ? std::min(min_side_px,
                     avail_for_sides / static_cast<float>(active_sides))
          : min_side_px;

  out.min_side_px = effective_min_side;
  const float right_reserve = render_right ? effective_min_side : 0.0f;
  out.max_left_px =
      render_left
          ? std::max(effective_min_side,
                     std::min(max_side_cfg_px,
                              std::max(0.0f, avail_for_sides - right_reserve)))
          : 0.0f;
  out.left_px = render_left ? std::clamp(state.left_width_em * safe_em,
                                         effective_min_side, out.max_left_px)
                            : 0.0f;
  out.max_right_px =
      render_right
          ? std::max(effective_min_side,
                     std::min(max_side_cfg_px,
                              std::max(0.0f, avail_for_sides - out.left_px)))
          : 0.0f;
  out.right_px = render_right ? std::clamp(state.right_width_em * safe_em,
                                           effective_min_side, out.max_right_px)
                              : 0.0f;
  out.center_px =
      std::max(1.0f, safe_total - out.left_px - out.right_px - safe_splitter);
  return out;
}

bool EditorFrameState::SetViewSide(const std::string& id,
                                   EditorFrameSide side) {
  auto it = views.find(id);
  if (it == views.end() || it->second.side == side) {
    return false;
  }
  return MoveViewBefore(id, side, "");
}

bool EditorFrameState::SetViewVisible(const std::string& id, bool visible) {
  auto it = views.find(id);
  if (it == views.end() || it->second.visible == visible) {
    return false;
  }
  it->second.visible = visible;
  return true;
}

EditorFrameDrawResult DrawEditorViewStack(
    const char* stack_id, std::string_view automation_prefix,
    std::vector<EditorViewSpec*>& side_specs, EditorFrameState& state,
    const std::function<void()>& on_reset_layout, float max_preferred_em,
    bool compact_headers) {
  EditorFrameDrawResult result;
  if (side_specs.empty()) {
    return result;
  }

  const ImGuiStyle& style = ImGui::GetStyle();
  const float em = std::max(ImGui::GetFontSize(), 1.0f);
  const float spacing = style.ItemSpacing.y;
  const float splitter_h = gui::ScaledPx(gui::UIConfig::kSplitterWidth);
  const std::string auto_prefix = NormalizeAutomationPrefix(automation_prefix);

  std::vector<EditorViewStackInput> inputs;
  inputs.reserve(side_specs.size());
  int open_count = 0;
  int last_open = -1;
  for (int i = 0; i < static_cast<int>(side_specs.size()); ++i) {
    const EditorViewSpec* spec = side_specs[i];
    const auto it = state.views.find(spec->id);
    EditorViewStackInput in;
    in.open = it != state.views.end() ? it->second.open : spec->open;
    in.fill = spec->fill;
    in.preferred_em =
        it != state.views.end() ? it->second.preferred_em : spec->preferred_em;
    in.min_em = spec->min_em;
    if (in.open) {
      ++open_count;
      last_open = i;
    }
    inputs.push_back(in);
  }

  const float avail_y = ImGui::GetContentRegionAvail().y -
                        spacing * static_cast<float>(std::max(0, open_count));
  const float header_padding =
      compact_headers ? std::min(style.FramePadding.y, gui::ScaledPx(2.0f))
                      : style.FramePadding.y;
  const EditorViewStackLayout stack_layout = ResolveEditorViewStackHeights(
      inputs, avail_y, em, em + 2 * header_padding + spacing,
      splitter_h + spacing);

  bool deferred_reset_invoke = false;
  {
    gui::IdScope stack_scope(stack_id);
    bool scroll_child_open = false;
    if (stack_layout.needs_scroll) {
      scroll_child_open =
          ImGui::BeginChild("##StackScroll", ImVec2(0.0f, 0.0f),
                            ImGuiChildFlags_None, ImGuiWindowFlags_None);
    }

    for (int i = 0; i < static_cast<int>(side_specs.size()); ++i) {
      EditorViewSpec* spec = side_specs[i];
      auto& runtime = state.views[spec->id];
      gui::IdScope spec_scope(spec->id.c_str());

      const std::string header_label = spec->title + "###header";
      ImGui::SetNextItemOpen(inputs[i].open, ImGuiCond_Always);
      bool open_next;
      {
        // Keep the full collapse, drag and context-menu target. Scope the
        // flat styling to the header so embedded controls retain their theme.
        std::optional<gui::StyleVarGuard> padding;
        std::optional<gui::StyleVarGuard> border;
        std::optional<gui::StyleColorGuard> background;
        if (compact_headers) {
          padding.emplace(ImGuiStyleVar_FramePadding,
                          ImVec2(style.FramePadding.x, header_padding));
          border.emplace(ImGuiStyleVar_FrameBorderSize, 0.0f);
          ImVec4 clear = style.Colors[ImGuiCol_Header];
          clear.w = 0.0f;
          background.emplace(ImGuiCol_Header, clear);
        }
        open_next = ImGui::CollapsingHeader(header_label.c_str(),
                                            ImGuiTreeNodeFlags_AllowOverlap);
      }
      const ImVec2 header_min = ImGui::GetItemRectMin();
      const ImVec2 header_max = ImGui::GetItemRectMax();
      {
        gui::AutoWidgetScope scope(auto_prefix + stack_id);
        gui::AutoRegisterLastItem("section", spec->id, spec->title);
      }
      if (open_next != runtime.open) {
        runtime.open = open_next;
        result.layout_changed = true;
        result.layout_dirty_on_release = true;
      }

      if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
        ImGui::SetDragDropPayload(kDragPayloadViewMove, spec->id.c_str(),
                                  spec->id.size() + 1);
        ImGui::Text(tr("Move %s"), spec->title.c_str());
        ImGui::EndDragDropSource();
      }

      if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
                kDragPayloadViewMove, ImGuiDragDropFlags_AcceptPeekOnly)) {
          if (payload->Data && payload->DataSize > 1) {
            const std::string dropped_id(
                static_cast<const char*>(payload->Data));
            if (dropped_id != spec->id) {
              ImGui::GetWindowDrawList()->AddLine(
                  ImVec2(header_min.x, header_min.y),
                  ImVec2(header_max.x, header_min.y),
                  ImGui::GetColorU32(ImGuiCol_DragDropTarget), 2.0f);
              if (payload->IsDelivery() &&
                  state.MoveViewBefore(dropped_id, runtime.side, spec->id)) {
                if (runtime.side == EditorFrameSide::kLeft) {
                  state.show_left = true;
                } else {
                  state.show_right = true;
                }
                result.layout_changed = true;
                result.layout_dirty_on_release = true;
              }
            }
          }
        }
        ImGui::EndDragDropTarget();
      }

      if (ImGui::BeginPopupContextItem("##HeaderCtx")) {
        if (ImGui::MenuItem(tr("Move up"), nullptr, false, i > 0)) {
          if (state.MoveViewUp(spec->id)) {
            result.layout_changed = true;
            result.layout_dirty_on_release = true;
          }
        }
        if (ImGui::MenuItem(tr("Move down"), nullptr, false,
                            (i + 1) < static_cast<int>(side_specs.size()))) {
          if (state.MoveViewDown(spec->id)) {
            result.layout_changed = true;
            result.layout_dirty_on_release = true;
          }
        }
        ImGui::Separator();
        const EditorFrameSide other_side =
            runtime.side == EditorFrameSide::kLeft ? EditorFrameSide::kRight
                                                   : EditorFrameSide::kLeft;
        const char* move_label = other_side == EditorFrameSide::kLeft
                                     ? tr("Move to left side")
                                     : tr("Move to right side");
        if (ImGui::MenuItem(move_label)) {
          if (state.SetViewSide(spec->id, other_side)) {
            if (other_side == EditorFrameSide::kLeft) {
              state.show_left = true;
            } else {
              state.show_right = true;
            }
            result.layout_changed = true;
            result.layout_dirty_on_release = true;
          }
        }
        if (ImGui::MenuItem(tr("Hide view"))) {
          runtime.visible = false;
          result.layout_changed = true;
          result.layout_dirty_on_release = true;
        }
        if (on_reset_layout) {
          ImGui::Separator();
          if (ImGui::MenuItem(tr("Reset layout"))) {
            deferred_reset_invoke = true;
            result.reset_requested = true;
            result.layout_changed = true;
            result.layout_dirty_on_release = true;
          }
        }
        ImGui::EndPopup();
      }

      if (!spec->summary.empty()) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        const float text_w = ImGui::CalcTextSize(spec->summary.c_str()).x;
        const float title_end = min.x + style.FramePadding.x * 2.0f + em +
                                ImGui::CalcTextSize(spec->title.c_str()).x;
        const float x = max.x - style.FramePadding.x - text_w;
        if (x > title_end + style.ItemInnerSpacing.x) {
          ImGui::GetWindowDrawList()->AddText(
              ImVec2(x, min.y + header_padding),
              ImGui::GetColorU32(ImGuiCol_TextDisabled), spec->summary.c_str());
        }
      }

      if (inputs[i].open && stack_layout.heights_px[i] > 0.0f) {
        if (ImGui::BeginChild("##body",
                              ImVec2(0.0f, stack_layout.heights_px[i]),
                              ImGuiChildFlags_None, spec->body_flags)) {
          if (spec->draw_body) {
            spec->draw_body(stack_layout.heights_px[i]);
          }
        }
        ImGui::EndChild();

        if (i != last_open) {
          float drag_em = 0.0f;
          gui::HorizontalPanelSplitterOptions options;
          options.height = splitter_h;
          const auto split = gui::DrawHorizontalPanelSplitter(
              "##split", &drag_em, -60.0f, 60.0f, 1.0f / em, options);
          if (split.dragging && std::fabs(drag_em) > 1e-5f) {
            std::vector<EditorViewStackInput> live_inputs = inputs;
            for (int k = 0; k < static_cast<int>(live_inputs.size()); ++k) {
              if (live_inputs[k].open) {
                live_inputs[k].preferred_em = std::max(
                    live_inputs[k].min_em, stack_layout.heights_px[k] / em);
              }
            }
            if (ApplyEditorStackSplitterDrag(live_inputs, i, drag_em,
                                             max_preferred_em)) {
              for (int k = 0; k < static_cast<int>(side_specs.size()); ++k) {
                if (live_inputs[k].open) {
                  state.views[side_specs[k]->id].preferred_em =
                      live_inputs[k].preferred_em;
                }
              }
              result.layout_changed = true;
            }
          }
          if (split.deactivated) {
            result.layout_dirty_on_release = true;
          }
        }
      }
    }

    if (stack_layout.needs_scroll) {
      ImGui::EndChild();
    }
  }
  if (deferred_reset_invoke && on_reset_layout) {
    on_reset_layout();
  }
  return result;
}

EditorFrameDrawResult DrawEditorFrame(const EditorFrameConfig& config,
                                      std::vector<EditorViewSpec>& views,
                                      EditorFrameState& state) {
  EditorFrameDrawResult result;
  state.EnsureViewsInitialized(views);

  const ImGuiStyle& style = ImGui::GetStyle();
  const float em = std::max(ImGui::GetFontSize(), 1.0f);
  const float splitter_w = gui::ScaledPx(gui::UIConfig::kSplitterWidth);

  bool reset_deferred = false;
  const auto reset_cb = [&]() {
    reset_deferred = true;
  };

  gui::IdScope editor_id_scope(config.editor_id.c_str());

  // 1. Unified Top Bar
  if (config.show_top_bar) {
    const float top_bar_h =
        ImGui::GetFrameHeight() + style.WindowPadding.y * 1.2f;
    if (ImGui::BeginChild("##EditorFrameTopBar", ImVec2(0.0f, top_bar_h),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse)) {
      if (!config.document_title.empty()) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(config.document_title.c_str());
      }
      if (!config.document_subtitle.empty()) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", config.document_subtitle.c_str());
      }
      if (config.draw_context) {
        ImGui::SameLine();
        config.draw_context();
      }

      if (config.draw_tools_menu) {
        ImGui::SameLine();
        if (ImGui::Button(ICON_MD_BUILD " Tools")) {
          ImGui::OpenPopup("##EditorFrameToolsPopup");
        }
        if (ImGui::BeginPopup("##EditorFrameToolsPopup")) {
          config.draw_tools_menu();
          ImGui::EndPopup();
        }
      }

      ImGui::SameLine();
      if (ImGui::Button(ICON_MD_TUNE " View")) {
        ImGui::OpenPopup("##EditorFrameViewPopup");
      }
      if (ImGui::BeginPopup("##EditorFrameViewPopup")) {
        if (ImGui::MenuItem(tr("Left sidebar"), nullptr, state.show_left)) {
          state.show_left = !state.show_left;
          result.layout_changed = true;
          result.layout_dirty_on_release = true;
        }
        if (ImGui::MenuItem(tr("Right sidebar"), nullptr, state.show_right)) {
          state.show_right = !state.show_right;
          result.layout_changed = true;
          result.layout_dirty_on_release = true;
        }
        if (!views.empty()) {
          ImGui::Separator();
          ImGui::TextDisabled("%s", tr("Views"));
          for (const auto& spec : views) {
            auto& runtime = state.views[spec.id];
            if (ImGui::MenuItem(spec.title.c_str(), nullptr, runtime.visible)) {
              runtime.visible = !runtime.visible;
              if (runtime.visible) {
                if (runtime.side == EditorFrameSide::kLeft) {
                  state.show_left = true;
                } else {
                  state.show_right = true;
                }
              }
              result.layout_changed = true;
              result.layout_dirty_on_release = true;
            }
          }
        }
        if (config.draw_view_menu) {
          ImGui::Separator();
          config.draw_view_menu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Reset frame layout"))) {
          reset_cb();
          result.reset_requested = true;
          result.layout_changed = true;
          result.layout_dirty_on_release = true;
        }
        ImGui::EndPopup();
      }

      if (config.on_save) {
        const char* save_label = config.has_unsaved_changes
                                     ? ICON_MD_SAVE " Save*"
                                     : ICON_MD_SAVE " Save";
        const float save_w =
            ImGui::CalcTextSize(save_label).x + style.FramePadding.x * 2.0f;
        ImGui::SameLine();
        const float right_x = ImGui::GetCursorScreenPos().x +
                              ImGui::GetContentRegionAvail().x - save_w;
        if (right_x > ImGui::GetCursorScreenPos().x) {
          ImGui::SetCursorScreenPos(
              ImVec2(right_x, ImGui::GetCursorScreenPos().y));
        }
        gui::DisabledScope disabled(!config.can_save);
        if (ImGui::Button(save_label)) {
          config.on_save();
        }
        if (!config.save_tooltip.empty() &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          ImGui::SetTooltip("%s", config.save_tooltip.c_str());
        }
      }
    }
    ImGui::EndChild();
  }

  std::vector<EditorViewSpec*> left_views;
  std::vector<EditorViewSpec*> right_views;
  for (auto& spec : views) {
    const auto& runtime = state.views[spec.id];
    if (!spec.available || !runtime.visible) {
      continue;
    }
    if (runtime.side == EditorFrameSide::kLeft) {
      left_views.push_back(&spec);
    } else {
      right_views.push_back(&spec);
    }
  }
  auto by_order = [&state](const EditorViewSpec* a, const EditorViewSpec* b) {
    const int order_a = state.views[a->id].order;
    const int order_b = state.views[b->id].order;
    if (order_a != order_b) {
      return order_a < order_b;
    }
    return a->id < b->id;
  };
  std::stable_sort(left_views.begin(), left_views.end(), by_order);
  std::stable_sort(right_views.begin(), right_views.end(), by_order);

  const bool render_left = state.show_left && !left_views.empty();
  const bool render_right = state.show_right && !right_views.empty();
  const float bottom_h =
      config.draw_bottom_bar
          ? ImGui::GetFrameHeight() + style.WindowPadding.y * 1.1f
          : 0.0f;
  const float body_h = std::max(
      em * 6.0f, ImGui::GetContentRegionAvail().y -
                     (bottom_h > 0.0f ? bottom_h + style.ItemSpacing.y : 0.0f));
  const float total_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float splitter_reserve =
      (render_left ? splitter_w + style.ItemSpacing.x * 2.0f : 0.0f) +
      (render_right ? splitter_w + style.ItemSpacing.x * 2.0f : 0.0f);
  const EditorFrameSidebarWidthsPx widths = ResolveEditorFrameSidebarWidthsPx(
      config, state, total_w, em, splitter_reserve, render_left, render_right);
  const float left_w = widths.left_px;
  const float right_w = widths.right_px;
  const float center_w = widths.center_px;

  auto accept_view_drop = [&](EditorFrameSide target_side) {
    if (ImGui::BeginDragDropTarget()) {
      if (const ImGuiPayload* payload =
              ImGui::AcceptDragDropPayload(kDragPayloadViewMove)) {
        if (payload->Data && payload->DataSize > 1) {
          const std::string dropped_id(static_cast<const char*>(payload->Data));
          if (state.MoveViewBefore(dropped_id, target_side, "")) {
            if (target_side == EditorFrameSide::kLeft) {
              state.show_left = true;
            } else {
              state.show_right = true;
            }
            result.layout_changed = true;
            result.layout_dirty_on_release = true;
          }
        }
      }
      ImGui::EndDragDropTarget();
    }
  };

  const ImGuiChildFlags sidebar_flags =
      config.compact_sidebars ? ImGuiChildFlags_AlwaysUseWindowPadding
                              : ImGuiChildFlags_Borders;
  // 2. Left View Stack
  if (render_left) {
    if (ImGui::BeginChild("##EditorFrameLeft", ImVec2(left_w, body_h),
                          sidebar_flags,
                          ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse)) {
      const auto left_res = DrawEditorViewStack(
          "Left", config.automation_prefix, left_views, state, reset_cb,
          config.max_preferred_em, config.compact_sidebars);
      result.layout_changed |= left_res.layout_changed;
      result.layout_dirty_on_release |= left_res.layout_dirty_on_release;
      result.reset_requested |= left_res.reset_requested;
    }
    ImGui::EndChild();
    accept_view_drop(EditorFrameSide::kLeft);

    ImGui::SameLine();
    float left_w_px = left_w;
    gui::VerticalPanelSplitterOptions vopts;
    vopts.width = splitter_w;
    vopts.reset_value = config.default_left_width_em * em;
    vopts.collapse_threshold = widths.min_side_px * 0.55f;
    const auto vres = gui::DrawVerticalPanelSplitter(
        "##LeftSplitter", body_h, &left_w_px, widths.min_side_px,
        widths.max_left_px, vopts);
    if (vres.dragging || vres.reset_requested) {
      state.left_width_em =
          std::clamp(left_w_px / em, config.min_sidebar_width_em,
                     config.max_sidebar_width_em);
      result.layout_changed = true;
    }
    if (vres.collapse_requested) {
      state.show_left = false;
      result.layout_changed = true;
      result.layout_dirty_on_release = true;
    }
    if (vres.deactivated || vres.reset_requested) {
      result.layout_dirty_on_release = true;
    }
    ImGui::SameLine();
  }

  // 3. Center Document Area
  if (ImGui::BeginChild("##EditorFrameCenter", ImVec2(center_w, body_h),
                        ImGuiChildFlags_None, config.center_flags)) {
    if (config.draw_center) {
      config.draw_center();
    }
  }
  ImGui::EndChild();

  // 4. Right View Stack
  if (render_right) {
    ImGui::SameLine();
    float right_w_px = right_w;
    gui::VerticalPanelSplitterOptions vopts;
    vopts.width = splitter_w;
    vopts.invert_delta = true;
    vopts.reset_value = config.default_right_width_em * em;
    vopts.collapse_threshold = widths.min_side_px * 0.55f;
    const auto vres = gui::DrawVerticalPanelSplitter(
        "##RightSplitter", body_h, &right_w_px, widths.min_side_px,
        widths.max_right_px, vopts);
    if (vres.dragging || vres.reset_requested) {
      state.right_width_em =
          std::clamp(right_w_px / em, config.min_sidebar_width_em,
                     config.max_sidebar_width_em);
      result.layout_changed = true;
    }
    if (vres.collapse_requested) {
      state.show_right = false;
      result.layout_changed = true;
      result.layout_dirty_on_release = true;
    }
    if (vres.deactivated || vres.reset_requested) {
      result.layout_dirty_on_release = true;
    }
    ImGui::SameLine();

    if (ImGui::BeginChild("##EditorFrameRight", ImVec2(right_w, body_h),
                          sidebar_flags,
                          ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse)) {
      const auto right_res = DrawEditorViewStack(
          "Right", config.automation_prefix, right_views, state, reset_cb,
          config.max_preferred_em, config.compact_sidebars);
      result.layout_changed |= right_res.layout_changed;
      result.layout_dirty_on_release |= right_res.layout_dirty_on_release;
      result.reset_requested |= right_res.reset_requested;
    }
    ImGui::EndChild();
    accept_view_drop(EditorFrameSide::kRight);
  }

  // 5. Optional Bottom Bar
  if (config.draw_bottom_bar) {
    if (ImGui::BeginChild("##EditorFrameBottomBar", ImVec2(0.0f, bottom_h),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse)) {
      config.draw_bottom_bar();
    }
    ImGui::EndChild();
  }

  if (reset_deferred || result.reset_requested) {
    state.ResetLayout(views, config.default_left_width_em,
                      config.default_right_width_em);
  }
  return result;
}

bool LoadEditorFrameStateFromSettings(const UserSettings& settings,
                                      const std::string& editor_id,
                                      const std::vector<EditorViewSpec>& specs,
                                      EditorFrameState* state) {
  if (!state) {
    return false;
  }
  const auto& frames = settings.prefs().editor_frames;
  const auto it = frames.find(editor_id);
  if (it == frames.end()) {
    state->EnsureViewsInitialized(specs);
    return false;
  }
  const auto& saved = it->second;
  if (std::isfinite(saved.left_width_em) && saved.left_width_em > 0.0f) {
    state->left_width_em = saved.left_width_em;
  }
  if (std::isfinite(saved.right_width_em) && saved.right_width_em > 0.0f) {
    state->right_width_em = saved.right_width_em;
  }
  state->show_left = saved.show_left;
  state->show_right = saved.show_right;
  state->views.clear();
  for (const auto& [view_id, saved_view] : saved.views) {
    EditorViewRuntimeState runtime;
    runtime.side =
        saved_view.side == 1 ? EditorFrameSide::kRight : EditorFrameSide::kLeft;
    runtime.open = saved_view.open;
    runtime.visible = saved_view.visible;
    runtime.preferred_em = (std::isfinite(saved_view.preferred_em) &&
                            saved_view.preferred_em > 0.0f)
                               ? saved_view.preferred_em
                               : 8.0f;
    runtime.order = saved_view.order;
    state->views[view_id] = runtime;
  }
  state->EnsureViewsInitialized(specs);
  return true;
}

void SaveEditorFrameStateToSettings(UserSettings* settings,
                                    const std::string& editor_id,
                                    const EditorFrameState& state) {
  if (!settings || editor_id.empty()) {
    return;
  }
  UserSettings::Preferences::EditorFrameSavedState saved;
  saved.left_width_em = state.left_width_em;
  saved.right_width_em = state.right_width_em;
  saved.show_left = state.show_left;
  saved.show_right = state.show_right;
  for (const auto& [view_id, runtime] : state.views) {
    saved.views[view_id] = UserSettings::Preferences::EditorFrameSavedView{
        .side = runtime.side == EditorFrameSide::kRight ? 1 : 0,
        .open = runtime.open,
        .visible = runtime.visible,
        .preferred_em = runtime.preferred_em,
        .order = runtime.order,
    };
  }
  settings->prefs().editor_frames[editor_id] = std::move(saved);
}

}  // namespace yaze::editor
