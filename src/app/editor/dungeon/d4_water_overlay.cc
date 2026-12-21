#include "app/editor/dungeon/d4_water_overlay.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/d4_sluice_footing.h"
#include "app/editor/dungeon/d4_spillway_marks.h"
#include "app/editor/dungeon/d4_water_preview.h"
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_mechanic_source.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/dungeon_selection_edit.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/theme_manager.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {
using d4_water::Source;

bool CanPreview(const DungeonCanvasViewer& viewer, int room_id) {
  return d4_water::Supports(room_id) && viewer.project() &&
         viewer.project()->IsOracleCompatible();
}

Source InspectSource(const project::YazeProject& project) {
  if (project.code_folder.empty())
    return Source::kUnavailable;
  const std::filesystem::path root(
      project.GetAbsolutePath(project.code_folder));
  const auto flags = root / "Config/feature_flags.asm";
  const auto water = root / "Dungeons/d4_living_water.asm";
  if (HasMechanicDefinition(flags, "!ENABLE_D4_LIVING_WATER_ROOMS", "0"))
    return Source::kDisabled;
  if (!HasMechanicDefinition(flags, "!ENABLE_D4_LIVING_WATER_ROOMS", "1") ||
      !HasMechanicDefinition(water, "!D4_LIVING_WATER_DEFINED", "1"))
    return Source::kUnavailable;
  if (HasMechanicDefinition(water, "!D4Water_SluiceContract", "$01"))
    return Source::kStar;
  // Only the known pre-contract pair has a verified fixed A area and glint.
  // An absent marker on its own says nothing about a fork's coordinates.
  constexpr char kFixedArea[] =
      "a12aa5e681a08aafcb09ce0b5dff89df5dd1a557aeed01bea21df48947c5cb22";
  constexpr char kFixedGlint[] =
      "145223de4327a628132f733b0403a44350549fe8a8a903c53a084ee86fd391c8";
  if (core::ComputeSourceArtifactFileSha256(water).value_or("") == kFixedArea &&
      core::ComputeSourceArtifactFileSha256(root /
                                            "Dungeons/d4_water_control.asm")
              .value_or("") == kFixedGlint)
    return Source::kFixed;
  return Source::kUnavailable;
}

const char* SourceWarning(Source source) {
  return source == Source::kDisabled
             ? tr("Living water is disabled in this project.")
             : tr("Water preview needs a recognized D4 compiler source.");
}

const char* SluiceMessage(d4_water::Binding binding) {
  switch (binding) {
    case d4_water::Binding::kAmbiguous:
      return tr("Multiple enabled stars. Keep just one for the sluice.");
    case d4_water::Binding::kMissing:
      return tr("Missing sluice. Place one enabled star on the dry deck.");
    case d4_water::Binding::kLower:
      return tr("Sluice inactive. Move the star to the upper plane.");
    case d4_water::Binding::kOutside:
      return tr("Sluice inactive. The whole star must fit in the room.");
    case d4_water::Binding::kReady:
      return tr(
          "Drag the enabled star or use the arrow keys. Undo restores it.");
  }
  return "";
}

void DrawCurrentArrow(ImDrawList& list, ImVec2 center, d4_water::Flow flow,
                      float length, ImU32 color) {
  const float dx = flow == d4_water::Flow::kWest ? -length : 0;
  const float dy = flow == d4_water::Flow::kSouth ? length : 0;
  const ImVec2 tip(center.x + dx, center.y + dy);
  list.AddLine({center.x - dx, center.y - dy}, tip, color, 2.0f);
  list.AddTriangleFilled(tip, {center.x + dy * 0.6f, center.y - dx * 0.6f},
                         {center.x - dy * 0.6f, center.y + dx * 0.6f}, color);
}

}  // namespace

bool AlignFixedSluice(DungeonCanvasViewer& viewer,
                      const d4_water::Sluice& expected) {
  const int id = viewer.current_room_id();
  if (id != 0x38 || !CanPreview(viewer, id) ||
      viewer.water_preview().source != Source::kFixed ||
      !viewer.IsObjectInteractionEnabled() || viewer.header_read_only() ||
      viewer.IsPreviewingRoomState(id) || !expected.valid())
    return false;
  auto& input = viewer.object_interaction();
  auto& coordinator = input.entity_coordinator();
  const auto* context = coordinator.tile_handler().context();
  if (!context || !context->on_selection_edit ||
      !input.IsBoundTo(viewer.rooms()) || context->current_room_id != id)
    return false;
  const auto anchor = d4_water::SwitchForSource(Source::kFixed, {});
  if (expected.x == anchor.x && expected.y == anchor.y)
    return false;
  const auto still_matches = [&] {
    if (!input.IsBoundTo(viewer.rooms()) || context->current_room_id != id ||
        viewer.current_room_id() != id)
      return false;
    const auto* room = viewer.rooms()->GetIfLoaded(id);
    if (!room || room->id() != id)
      return false;
    const auto current = d4_water::FindSluice(id, room->GetTileObjects());
    return current.valid() && current.index == expected.index &&
           current.x == expected.x && current.y == expected.y;
  };
  if (!still_matches())
    return false;
  viewer.ReturnToSelectMode();
  // Releasing a drag can finish an edit. Never retarget another star.
  if (!still_matches())
    return false;
  DungeonSelectionEditRequest move;
  move.kind = DungeonSelectionEditKind::kMove;
  move.objects = {expected.index};
  move.delta_x_pixels = (anchor.x - expected.x) * 8;
  move.delta_y_pixels = (anchor.y - expected.y) * 8;
  input.CancelReplaceSelection();
  return coordinator.CommitSelectionEdit(move).ok();
}

void DrawWaterPreviewControls(DungeonCanvasViewer& viewer) {
  const int id = viewer.current_room_id();
  if (!CanPreview(viewer, id))
    return;
  ImGui::SeparatorText(tr("Water preview"));
  auto& state = viewer.water_preview();
  if (viewer.IsPreviewingRoomState(id)) {
    ImGui::TextDisabled("%s", tr("Return to Saved room for the flow preview."));
    return;
  }
  const auto check = [](const char* label, bool& value) {
    ImGui::Checkbox(tr(label), &value);
    gui::AutoRegisterLastItem("checkbox", label);
  };
  using d4_water::View;
  const auto preset = [&](const char* label, View view) {
    if (ImGui::SmallButton(tr(label)))
      d4_water::SetView(state, view);
    gui::AutoRegisterLastItem("button", label);
  };
  preset("Surface", View::kFlow);
  if (id == 0x37 || id == 0x38) {
    ImGui::SameLine();
    preset("Calm", View::kCalm);
  }
  ImGui::SameLine();
  preset("Dive", View::kDive);
  check("Show flow and footing", state.enabled);
  if (!state.enabled)
    return;
  if (ImGui::IsWindowAppearing() || state.source == Source::kUnchecked)
    state.source = InspectSource(*viewer.project());
  if (state.source == Source::kDisabled ||
      state.source == Source::kUnavailable) {
    ImGui::TextWrapped("%s", SourceWarning(state.source));
    return;
  }
  check("Diving", state.diving);
  if (id == 0x37 || id == 0x38) {
    ImGui::SameLine();
    check("Sluice calm", state.calm);
    if (!state.diving && !state.calm) {
      check("Zora surge", state.surging);
      if (id == 0x37 && !state.surging) {
        constexpr uint8_t kDirections[] = {0, 8, 4, 1, 2, 9, 10, 5, 6};
        const char* directions[] = {
            tr("Neutral"),   tr("North"),     tr("South"),
            tr("East"),      tr("West"),      tr("Northeast"),
            tr("Northwest"), tr("Southeast"), tr("Southwest")};
        int current = 0;
        for (int i = 0; i < IM_ARRAYSIZE(kDirections); ++i) {
          if (kDirections[i] == state.steering)
            current = i;
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
        if (ImGui::Combo(tr("Steer"), &current, directions,
                         IM_ARRAYSIZE(directions)))
          state.steering = kDirections[current];
        gui::AutoRegisterLastItem("combo", "Steer");
      }
    }
  }
  if (id == 0x36) {
    check("Drain open", state.drained);
    ImGui::SetItemTooltip(
        "%s", tr("Tests the dive gate, drain plug, and rim valve hitboxes. "
                 "The drawn room stays unchanged."));
  }
  ImGui::TextDisabled("%s", tr("Preview only. Water Fill stays unchanged."));
  if (!state.diving)
    ImGui::TextDisabled("%s",
                        tr("Arrows flow, dots rest, gold marks shallows."));
  if (!viewer.rooms())
    return;
  const auto* room = viewer.rooms()->GetIfLoaded(id);
  if (!room)
    return;
  auto& collision = viewer.mechanic_collision();
  // Controls may run before the canvas revalidates a bound room.
  if (!collision.build_sha().empty())
    collision.ForRoom(*room);
  if (id == 0x36 || id == 0x37) {
    // Their runtime object stream depends on the drain or inlet state.
    // Never bind the ordinary object table as if it were that stream.
    if (id == 0x36) {
      ImGui::TextWrapped(
          "%s", tr("Saved center pool. Opening the drain here tests the dive "
                   "gate only. The drained room loads separate objects."));
    } else {
      ImGui::TextWrapped(
          "%s", tr("Saved spillway. Calm changes the current only. Closing "
                   "the inlet loads separate objects and collision."));
    }
  } else {
    if (collision.build_sha().empty()) {
      if (ImGui::Button(tr("Use Build collision")))
        collision.UseBuild(*viewer.project(), *room);
      gui::AutoRegisterLastItem("button", "Use Build collision");
      ImGui::SetItemTooltip(
          "%s", tr("Check the last matching Save and Build for this room."));
    } else {
      if (ImGui::Button(tr("Use editable collision")))
        collision.UseEditable();
      gui::AutoRegisterLastItem("button", "Use editable collision");
    }
    if (!collision.build_sha().empty())
      ImGui::TextDisabled(tr("Build %.12s"), collision.build_sha().c_str());
    if (!collision.build_warning().empty())
      ImGui::TextWrapped("%s", collision.build_warning().c_str());
  }
  if (id != 0x38)
    return;
  const auto star = d4_water::FindSluice(id, room->GetTileObjects());
  auto& input = viewer.object_interaction();
  const auto* context = input.entity_coordinator().tile_handler().context();
  const bool editable = viewer.IsObjectInteractionEnabled() &&
                        !viewer.header_read_only() &&
                        input.IsBoundTo(viewer.rooms()) && context &&
                        context->current_room_id == id;
  if (state.source == Source::kFixed) {
    const auto anchor = d4_water::SwitchForSource(state.source, {});
    ImGui::TextWrapped(tr("The switch and sparkle stay at (%d, %d)."), anchor.x,
                       anchor.y);
    if (!star.valid()) {
      ImGui::TextWrapped(
          "%s",
          tr("To align the art, keep one enabled star on the upper floor."));
    } else if (star.x != anchor.x || star.y != anchor.y) {
      ImGui::Text(tr("Star at (%d, %d)"), star.x, star.y);
      if (editable && context->on_selection_edit) {
        if (ImGui::Button(tr("Align star to switch"))) {
          // A source change since opening the overlay invalidates this action.
          state.source = InspectSource(*viewer.project());
          if (state.source == Source::kFixed)
            AlignFixedSluice(viewer, star);
        }
        gui::AutoRegisterLastItem("button", "Align star to switch");
        ImGui::SetItemTooltip("%s", tr("Move only the star. Check the dry path "
                                       "from the stair before saving."));
      }
    } else {
      ImGui::TextDisabled("%s", tr("Star aligned. Check the dry approach."));
    }
    return;
  }
  ImGui::TextWrapped("%s", SluiceMessage(star.binding));
  if (!star.valid())
    return;
  if (editable) {
    if (ImGui::Button(tr("Select sluice"))) {
      // Selection alone leaves the old paint tool consuming the next drag.
      viewer.ReturnToSelectMode();
      input.CancelReplaceSelection();
      const auto current = d4_water::FindSluice(id, room->GetTileObjects());
      if (current.valid())
        input.SetSelectedObjects({current.index});
    }
    gui::AutoRegisterLastItem("button", "Select sluice");
    ImGui::SetItemTooltip(
        "%s",
        tr("Drag the star or use arrows. Green shows dry positions for A."));
  } else {
    ImGui::TextWrapped("%s",
                       tr("Open the editable room to move the sluice star."));
  }
  if (collision.build_sha().empty()) {
    ImGui::TextDisabled(tr("Star (%d, %d) requires a matching Build."), star.x,
                        star.y);
  } else {
    ImGui::TextDisabled(tr("Star (%d, %d) uses Build collision."), star.x,
                        star.y);
  }
}

void DrawWaterPreviewOverlay(DungeonCanvasViewer& viewer,
                             const gui::CanvasRuntime& rt,
                             const zelda3::Room& room, int room_id) {
  auto& state = viewer.water_preview();
  if (!rt.draw_list || !CanPreview(viewer, room_id)) {
    state.star_selected = false;
    return;
  }
  const auto& objects = room.GetTileObjects();
  const auto marker = d4_water::FindSluice(room_id, objects);
  auto& input = viewer.object_interaction();
  const bool selected = room_id == 0x38 && [&] {
    const auto selection = input.GetSelectedObjectIndices();
    return selection.size() == 1 && selection.front() < objects.size() &&
           !objects[selection.front()].is_expanded_ &&
           objects[selection.front()].id_ == 0x11F;
  }();
  if (selected && !state.star_selected)
    state.enabled = true;
  state.star_selected = selected;
  if (!state.enabled)
    return;
  if (state.source == Source::kUnchecked)
    state.source = InspectSource(*viewer.project());
  const auto star = d4_water::SwitchForSource(state.source, marker);

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto& list = *rt.draw_list;
  const bool available =
      state.source == Source::kFixed || state.source == Source::kStar;
  auto& collision = viewer.mechanic_collision();
  const auto* maps = available ? collision.ForRoom(room) : nullptr;
  const DungeonCanvasTransform tf(rt.canvas_p0, rt.scrolling, rt.scale);
  const auto at = [&](int x, int y) {
    return tf.RoomPixelsToScreen(
        {static_cast<float>(x), static_cast<float>(y)});
  };
  const ImU32 warning =
      ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.warning));
  const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
  const ImVec2 max(rt.canvas_p0.x + rt.canvas_sz.x,
                   rt.canvas_p0.y + rt.canvas_sz.y);
  list.PushClipRect(rt.canvas_p0, max, true);
  std::string label =
      !maps          ? tr("Water preview needs a drawn room")
      : state.diving ? tr("Dive   /   red blocks surfacing")
                     : tr("Surface   /   arrows flow, dots rest, gold wades");
  bool warn = !maps;
  if (!available)
    label = SourceWarning(state.source);
  if (maps) {
    const auto& map = maps->attributes;
    const bool deck_tag = static_cast<int>(room.tag1()) == 0x39;
    const char* phase = state.calm                       ? tr("calm")
                        : state.surging && !state.diving ? tr("surging")
                                                         : tr("open");
    bool has_deep = false;
    for (int y = 0; y < 512; y += 8) {
      for (int x = 0; x < 512; x += 8) {
        // Place marks at the sampled foot center. Surface direction still
        // uses the unshifted Link origin, unlike dive and cover tests.
        const auto cell =
            d4_water::Sample(room_id, x - 4, y - 8, state, map, deck_tag);
        has_deep |= cell.deep;
        if (state.diving && room_id == 0x37 && cell.deep) {
          d4_water::VisitSpillwaySpikeMarks(
              x, y, state, map, [&](d4_water::Rect r) {
                list.AddRectFilled(
                    at(r.left, r.top), at(r.right, r.bottom),
                    // yaze-lint: allow-color: Canvas overlay legend.
                    IM_COL32(240, 82, 78, 95));
              });
        } else if (state.diving && cell.blocked_surface &&
                   (cell.deep || cell.barrier || cell.in_undertow ||
                    d4_water::Lower(map, x, y) == 0x44)) {
          list.AddRectFilled(at(x, y), at(x + 8, y + 8),
                             // yaze-lint: allow-color: Canvas overlay legend.
                             IM_COL32(240, 82, 78, 95));
        }
        if (cell.flow != d4_water::Flow::kStill) {
          list.AddRectFilled(at(x, y), at(x + 8, y + 8),
                             // yaze-lint: allow-color: Canvas overlay legend.
                             IM_COL32(34, 147, 238, 70));
          if (x % 24 == 0 && y % 24 == 0)
            DrawCurrentArrow(list, at(x + 4, y + 4), cell.flow,
                             std::max(3.0f, tf.scale() * 6),
                             // yaze-lint: allow-color: Canvas overlay legend.
                             IM_COL32(180, 244, 255, 255));
        }
        if (!state.diving && x % 16 == 0 && y % 16 == 0) {
          if (cell.shallow) {
            list.AddLine(at(x + 2, y + 4), at(x + 6, y + 4),
                         // yaze-lint: allow-color: Canvas overlay legend.
                         IM_COL32(255, 208, 120, 210), 1.5f);
          } else if (cell.deep && cell.flow == d4_water::Flow::kStill) {
            list.AddCircleFilled(
                at(x + 4, y + 4), std::max(1.2f, tf.scale()),
                // yaze-lint: allow-color: Canvas overlay legend.
                IM_COL32(184, 241, 248, 197));
          }
        }
      }
    }
    if (room_id == 0x37 || room_id == 0x38)
      label += absl::StrFormat("   /   %s", phase);
    if (room_id == 0x45 && state.diving && !has_deep) {
      label = tr("Dive curtain only. No deep water on the saved lower plane.");
      warn = true;
    }
    if (room_id == 0x36) {
      for (const auto& control : d4_water::Room36Controls()) {
        const bool active = (control.requires_drained == state.drained) &&
                            (control.requires_dive == state.diving);
        const auto& box = control.rect;
        const ImVec2 p0 = at(box.left, box.top);
        const ImVec2 p1 = at(box.right, box.bottom);
        const ImU32 fill_col =
            active
                // yaze-lint: allow-color: Canvas overlay legend.
                ? IM_COL32(72, 228, 154, 72)
                // yaze-lint: allow-color: Canvas overlay legend.
                : IM_COL32(160, 176, 192, 28);
        const ImU32 border_col =
            active
                // yaze-lint: allow-color: Canvas overlay legend.
                ? IM_COL32(72, 228, 154, 235)
                // yaze-lint: allow-color: Canvas overlay legend.
                : IM_COL32(200, 210, 220, 130);
        list.AddRectFilled(p0, p1, fill_col);
        list.AddRect(p0, p1, border_col, 0.0f, active ? 2.0f : 1.0f);
        if (p1.x - p0.x >= 28.0f) {
          const char* short_tag =
              control.kind == d4_water::Room36ControlKind::kDrainPlug
                  ? (active ? tr("Plug [A]") : tr("Plug (dive)"))
                  : (active ? tr("Valve [A]") : tr("Valve (surface)"));
          const ImVec2 tag_sz = ImGui::CalcTextSize(short_tag);
          const ImVec2 tag_pos(
              p0.x, std::max(rt.canvas_p0.y + 2.0f, p0.y - tag_sz.y - 3.0f));
          list.AddRectFilled(
              {tag_pos.x - 2.0f, tag_pos.y - 1.0f},
              {tag_pos.x + tag_sz.x + 2.0f, tag_pos.y + tag_sz.y + 1.0f},
              ImGui::GetColorU32(ImGuiCol_PopupBg), 2.0f);
          list.AddText(tag_pos, active ? border_col : text, short_tag);
        }
      }
      if (rt.hovered) {
        const auto [hx, hy] =
            tf.ScreenToRoomPixelCoordinates(ImGui::GetMousePos());
        const auto hit = d4_water::CheckRoom36Control(state, hx, hy);
        if (hit.kind != d4_water::Room36ControlKind::kNone) {
          label =
              absl::StrFormat("%s   /   %s", tr(hit.hint), tr("fixed A rect"));
          warn = !hit.active;
        } else {
          label += tr("   /   fixed plug & valve rects");
        }
      } else {
        label += tr("   /   fixed plug & valve rects");
      }
    }
    if (room_id == 0x38 && !star.valid()) {
      label = SluiceMessage(star.binding);
      warn = true;
    } else if (room_id == 0x38 && !state.diving) {
      const auto deck = d4_water::DeckFromStairs(objects, map);
      const auto& box = star.activation;
      int count = 0;
      for (int y = 0; y <= 496; y += 8) {
        for (int x = 0; x <= 496; x += 8) {
          if (!deck.test(y * 8 + x / 8))
            continue;
          if (d4_water::Footing(star, x, y, map))
            ++count;
          d4_water::VisitDryOrigins(star, x, y, map, [&](d4_water::Rect r) {
            list.AddRectFilled(at(r.left, r.top), at(r.right, r.bottom),
                               // yaze-lint: allow-color: Canvas overlay legend.
                               IM_COL32(72, 228, 154, 98));
          });
        }
      }
      list.AddRect(at(std::max(0, box.left), std::max(0, box.top)),
                   at(std::min(512, box.right), std::min(512, box.bottom)),
                   warning, 0.0f, 2.0f);
      list.AddRect(at(star.x * 8, star.y * 8),
                   at(star.x * 8 + 16, star.y * 8 + 16), text, 1.0f, 2.0f);
      if (state.source == Source::kFixed) {
        label = tr("Old compiler. A and sparkle stay at (51, 47).");
        warn = true;
      } else if (!count || !deck.test(star.y * 64 + star.x)) {
        label = tr("Check the dry path from the swim stair to the star");
        warn = true;
      } else {
        const auto [x, y] =
            rt.hovered ? tf.ScreenToRoomPixelCoordinates(ImGui::GetMousePos())
                       : std::pair{-1, -1};
        using d4_water::SluiceHint;
        const auto approach =
            d4_water::CheckSluiceApproach(star, x, y, map, deck);
        std::string hint;
        switch (approach) {
          case SluiceHint::kReachable:
            hint = tr("A in reach here");
            break;
          case SluiceHint::kTooFar:
            hint = tr("A out of reach here");
            break;
          case SluiceHint::kNoFooting:
            hint = tr("A needs dry 16x16 footing");
            break;
          case SluiceHint::kDisconnected:
            hint = tr("No dry path from the stair");
            break;
          case SluiceHint::kNone:
            hint = absl::StrFormat("%d %s", count,
                                   tr("dry A positions on the 8px grid"));
            break;
        }
        if (approach != SluiceHint::kNone) {
          list.AddRect(at(x, y), at(x + 16, y + 16),
                       approach == SluiceHint::kReachable
                           // yaze-lint: allow-color: Canvas overlay legend.
                           ? IM_COL32(72, 228, 154, 245)
                           : warning,
                       0.0f, 1.5f);
        }
        label = absl::StrFormat("%s (%d, %d)   /   %s   /   %s", tr("Sluice"),
                                star.x, star.y, phase, hint);
      }
    }
    // Probe the same foot center in all three views. Keep the bottom line
    // fixed while moving the cursor and leave the star footing readout alone.
    if (rt.hovered && !warn && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      const auto [fx, fy] =
          tf.ScreenToRoomPixelCoordinates(ImGui::GetMousePos());
      if (fx >= 8 && fy >= 12 && fx < 512 && fy < 512) {
        const auto probe =
            d4_water::CompareAtFoot(room_id, fx, fy, state, map, deck_tag);
        const auto& surface = probe.flowing;
        const auto& dive = probe.dive;
        if (surface.deep || surface.shallow || dive.barrier ||
            dive.in_undertow) {
          const char* flow = surface.flow == d4_water::Flow::kWest ? tr("west")
                             : surface.flow == d4_water::Flow::kSouth
                                 ? tr("south")
                             : surface.sheltered ? tr("sheltered")
                             : surface.shallow   ? tr("shallow")
                             : surface.deep      ? tr("still")
                                                 : tr("dry");
          const char* gate = dive.barrier           ? tr("curtain")
                             : dive.blocked_surface ? tr("cannot surface")
                             : !dive.deep           ? tr("no deep water")
                             : dive.flow == d4_water::Flow::kWest
                                 ? tr("west undertow")
                                 : tr("no dive barrier");
          std::string probe_text =
              absl::StrFormat("(%d,%d)   %s %s", fx, fy, tr("Open"), flow);
          if (surface.flow != probe.calm.flow)
            probe_text += tr("   /   Calm still");
          probe_text += absl::StrFormat("   /   %s %s", tr("Dive"), gate);
          const auto text_size = ImGui::CalcTextSize(probe_text.c_str());
          if (text_size.x + 16 < rt.canvas_sz.x &&
              rt.canvas_sz.y > text_size.y * 4 + 38) {
            const ImVec2 p(rt.canvas_p0.x + 8, max.y - 2 * text_size.y - 26);
            list.AddRectFilled({p.x - 4, p.y - 3},
                               {p.x + text_size.x + 4, p.y + text_size.y + 3},
                               ImGui::GetColorU32(ImGuiCol_PopupBg), 3.0f);
            list.AddText(p, text, probe_text.c_str());
          }
        }
      }
    }
    if (collision.build_sha().empty())
      label += tr("   /   estimate · View");
    else
      label +=
          absl::StrFormat("   /   %s %.8s", tr("Build"), collision.build_sha());
  }
  const auto size = ImGui::CalcTextSize(label.c_str());
  const ImVec2 pos(rt.canvas_p0.x + 8, max.y - size.y - 16);
  list.AddRectFilled({pos.x - 4, pos.y - 3},
                     {pos.x + size.x + 4, pos.y + size.y + 3},
                     ImGui::GetColorU32(ImGuiCol_PopupBg), 3.0f);
  list.AddText(pos, warn ? warning : text, label.c_str());
  list.PopClipRect();
}

}  // namespace yaze::editor
