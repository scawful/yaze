#include "app/editor/annotation/annotation_canvas_tool.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/annotation/annotation_store_registry.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

namespace {

constexpr const char* kNotePopupId = "##annotation_note";
constexpr float kPickPixels = 6.0f;
constexpr float kMarkPixels = 9.0f;
constexpr float kLineThickness = 2.0f;
constexpr size_t kLabelChars = 40;

ImVec4 AnnotationColor(const core::CanvasAnnotation& annotation) {
  if (annotation.status == core::AnnotationStatus::kClosed)
    return gui::GetDisabledColor();
  if (annotation.status == core::AnnotationStatus::kAddressed)
    return gui::GetSuccessColor();
  switch (annotation.priority) {
    case core::AnnotationPriority::kNote:
      return gui::GetInfoColor();
    case core::AnnotationPriority::kBug:
      return gui::GetWarningColor();
    case core::AnnotationPriority::kBlocker:
      return gui::GetErrorColor();
  }
  return gui::GetInfoColor();
}

ImU32 ToU32(ImVec4 color, float alpha) {
  color.w *= alpha;
  return ImGui::GetColorU32(color);
}

ImVec2 ToScreen(const AnnotationCanvasFrame& frame,
                const core::AnnotationPoint& point,
                const core::AnnotationPoint& offset) {
  ImVec2 screen = frame.origin;
  screen.x += static_cast<float>(point.x + offset.x) * frame.pixels_per_unit;
  screen.y += static_cast<float>(point.y + offset.y) * frame.pixels_per_unit;
  return screen;
}

// One shape: a dark under-stroke so the mark reads over any tile art, then
// the colored line. Rectangles and ellipses get a faint fill when emphasized.
void DrawShape(const AnnotationCanvasFrame& frame,
               const core::AnnotationShape& shape,
               const core::AnnotationPoint& offset, ImU32 color, ImU32 shadow,
               bool emphasized) {
  const double mark_size = kMarkPixels / frame.pixels_per_unit;
  const float thickness = emphasized ? kLineThickness + 1.0f : kLineThickness;
  std::vector<ImVec2> screen;
  bool first = true;
  for (const std::vector<core::AnnotationPoint>& line :
       core::AnnotationShapeOutline(shape, mark_size)) {
    screen.clear();
    screen.reserve(line.size());
    for (const core::AnnotationPoint& point : line)
      screen.push_back(ToScreen(frame, point, offset));
    if (screen.size() < 2)
      continue;
    const bool fillable = first && emphasized && screen.size() > 3 &&
                          (shape.type == core::AnnotationShapeType::kRect ||
                           shape.type == core::AnnotationShapeType::kEllipse);
    if (fillable) {
      // The outline repeats its first point to close; the fill must not.
      frame.draw_list->AddConvexPolyFilled(screen.data(),
                                           static_cast<int>(screen.size()) - 1,
                                           (color & 0x00FFFFFF) | 0x33000000);
    }
    frame.draw_list->AddPolyline(screen.data(), static_cast<int>(screen.size()),
                                 shadow, thickness + 2.0f, ImDrawFlags_None);
    frame.draw_list->AddPolyline(screen.data(), static_cast<int>(screen.size()),
                                 color, thickness, ImDrawFlags_None);
    first = false;
  }
}

std::string LabelFor(const core::CanvasAnnotation& annotation) {
  std::string label = annotation.note.substr(0, annotation.note.find('\n'));
  if (label.empty())
    label = tr("(no note)");
  if (label.size() > kLabelChars) {
    // Cut on a character boundary so the label stays valid UTF-8.
    size_t cut = kLabelChars;
    while (cut > 0 && (static_cast<unsigned char>(label[cut]) & 0xC0) == 0x80)
      --cut;
    label = label.substr(0, cut) + "...";
  }
  if (annotation.status == core::AnnotationStatus::kAddressed)
    label += tr(" [addressed]");
  else if (annotation.status == core::AnnotationStatus::kClosed)
    label += tr(" [closed]");
  if (!annotation.replies.empty())
    label +=
        absl::StrFormat(" (%d)", static_cast<int>(annotation.replies.size()));
  return label;
}

const char* ToolHint(AnnotationTool tool) {
  switch (tool) {
    case AnnotationTool::kSelect:
      return tr(
          "Click a mark to select it. Drag to move it. Double-click to "
          "edit its note. Delete removes it.");
    case AnnotationTool::kPin:
      return tr("Click to drop a pin, then type the note.");
    case AnnotationTool::kEllipse:
    case AnnotationTool::kRect:
    case AnnotationTool::kFreehand:
    case AnnotationTool::kArrow:
      return tr(
          "Drag on the canvas to mark an area, then type the note. "
          "Hold Shift to add the shape to the selected annotation.");
  }
  return "";
}

}  // namespace

void AnnotationCanvasTool::Sync(const project::YazeProject* project,
                                const core::AnnotationTarget& target,
                                double extent_w, double extent_h) {
  project_ = project;
  SyncStore(GetAnnotationStore(project), target, extent_w, extent_h);
}

void AnnotationCanvasTool::SyncStore(core::CanvasAnnotationStore* store,
                                     const core::AnnotationTarget& target,
                                     double extent_w, double extent_h) {
  const bool store_changed = controller_.store() != store;
  const bool target_changed = !(controller_.target() == target);
  controller_.SetStore(store);
  controller_.SetTarget(target, extent_w, extent_h);
  if (store_changed || target_changed) {
    // The note box belongs to a shape or annotation on the old target.
    note_request_open_ = false;
    note_open_ = false;
    editing_id_.clear();
    feedback_.clear();
    feedback_is_error_ = false;
  }
  if (store == nullptr) {
    active_ = false;
    return;
  }
  // Agents reply through z3ed while the editor is open: pick their changes
  // up without a restart. One stat per second, and never mid-gesture.
  const double now =
      ImGui::GetCurrentContext() != nullptr ? ImGui::GetTime() : 0.0;
  if (now - last_reload_check_ >= 1.0 && !controller_.gesture_active() &&
      !controller_.has_pending() && !note_open_) {
    last_reload_check_ = now;
    (void)store->ReloadIfChanged();  // Shown through load_status().
  }
}

void AnnotationCanvasTool::set_active(bool active) {
  if (active && controller_.store() == nullptr)
    active = false;
  if (active_ == active)
    return;
  active_ = active;
  if (active_) {
    layer_visible_ = true;
    return;
  }
  controller_.CancelGesture();
  if (controller_.has_pending() && editing_id_.empty()) {
    // Leaving the tool with a finished shape: keep it if a note was typed.
    if (!note_text_.empty()) {
      (void)SaveNote();
    } else {
      CancelNote();
    }
  }
  note_request_open_ = false;
  note_open_ = false;
  editing_id_.clear();
}

bool AnnotationCanvasTool::CanUndo() const {
  return controller_.store() != nullptr && controller_.store()->CanUndo();
}

bool AnnotationCanvasTool::CanRedo() const {
  return controller_.store() != nullptr && controller_.store()->CanRedo();
}

int AnnotationCanvasTool::OpenAnnotationCount() const {
  const core::CanvasAnnotationStore* store = controller_.store();
  if (store == nullptr) {
    return 0;
  }
  int open = 0;
  for (const core::CanvasAnnotation* annotation :
       store->ForTarget(controller_.target())) {
    if (annotation->status != core::AnnotationStatus::kClosed) {
      ++open;
    }
  }
  return open;
}

void AnnotationCanvasTool::Report(const absl::Status& status,
                                  const char* ok_message) {
  feedback_is_error_ = !status.ok();
  feedback_ =
      status.ok() ? std::string(ok_message) : std::string(status.message());
}

absl::Status AnnotationCanvasTool::Undo() {
  if (!CanUndo()) {
    return absl::FailedPreconditionError("No annotation change to undo.");
  }
  absl::Status status = controller_.store()->Undo();
  Report(status, tr("Annotation change undone."));
  return status;
}

absl::Status AnnotationCanvasTool::Redo() {
  if (!CanRedo()) {
    return absl::FailedPreconditionError("No annotation change to redo.");
  }
  absl::Status status = controller_.store()->Redo();
  Report(status, tr("Annotation change redone."));
  return status;
}

void AnnotationCanvasTool::SetNoteDraft(std::string text,
                                        core::AnnotationPriority priority) {
  note_text_ = std::move(text);
  note_priority_ = static_cast<int>(priority);
}

void AnnotationCanvasTool::OpenNoteForPending() {
  editing_id_.clear();
  note_text_.clear();
  note_priority_ = static_cast<int>(core::AnnotationPriority::kNote);
  note_request_open_ = true;
}

void AnnotationCanvasTool::BeginEditSelectedNote() {
  const core::CanvasAnnotation* selected = controller_.Selected();
  if (selected == nullptr || controller_.has_pending())
    return;
  controller_.CancelGesture();
  editing_id_ = selected->id;
  note_text_ = selected->note;
  note_priority_ = static_cast<int>(selected->priority);
  note_request_open_ = true;
}

absl::Status AnnotationCanvasTool::SaveNote() {
  const auto priority =
      static_cast<core::AnnotationPriority>(std::clamp(note_priority_, 0, 2));
  absl::Status status;
  if (!editing_id_.empty()) {
    const core::CanvasAnnotation* existing =
        controller_.store() != nullptr ? controller_.store()->Find(editing_id_)
                                       : nullptr;
    if (existing == nullptr) {
      status = absl::NotFoundError("That annotation no longer exists.");
    } else if (existing->note == note_text_ && existing->priority == priority) {
      status = absl::OkStatus();
    } else {
      core::CanvasAnnotation updated = *existing;
      updated.note = note_text_;
      updated.priority = priority;
      status = controller_.store()->Update(updated);
    }
    Report(status, tr("Note saved to annotations.json."));
  } else {
    std::string rom_sha1 =
        project_ != nullptr ? core::ComputeProjectRomSha1(*project_) : "";
    status =
        controller_.CommitPending(note_text_, priority, std::move(rom_sha1))
            .status();
    Report(status, tr("Annotation saved to annotations.json."));
  }
  if (status.ok()) {
    note_request_open_ = false;
    note_open_ = false;
    editing_id_.clear();
    note_text_.clear();
  }
  return status;
}

void AnnotationCanvasTool::CancelNote() {
  if (editing_id_.empty())
    controller_.DiscardPending();
  note_request_open_ = false;
  note_open_ = false;
  editing_id_.clear();
  note_text_.clear();
}

absl::Status AnnotationCanvasTool::SetSelectedStatus(
    core::AnnotationStatus status) {
  const core::CanvasAnnotation* selected = controller_.Selected();
  if (selected == nullptr || controller_.store() == nullptr) {
    return absl::FailedPreconditionError("Select an annotation first.");
  }
  // Closing is the owner's call, made here in the editor. z3ed cannot do it.
  absl::Status result = controller_.store()->Reply(
      selected->id, {}, status, core::AnnotationActor::kEditorUser);
  Report(result, status == core::AnnotationStatus::kClosed
                     ? tr("Annotation closed. Undo reopens it.")
                     : tr("Annotation reopened."));
  return result;
}

absl::Status AnnotationCanvasTool::DeleteSelected() {
  absl::Status status = controller_.DeleteSelected();
  Report(status, tr("Annotation deleted. Undo restores it."));
  return status;
}

void AnnotationCanvasTool::DrawControls(bool interactive,
                                        bool include_toggles) {
  core::CanvasAnnotationStore* store = controller_.store();
  const bool has_store = store != nullptr;
  if (!include_toggles && !active_) {
    if (has_store && !store->load_status().ok()) {
      gui::ColoredTextF(
          gui::GetErrorColor(),
          tr("annotations.json could not be read and was left unchanged: %s"),
          std::string(store->load_status().message()).c_str());
    }
    return;
  }

  gui::AutoWidgetScope scope("Annotations");
  gui::IdScope tool_id(this);

  if (include_toggles) {
    bool active = active_;
    {
      gui::DisabledScope disabled(!interactive || !has_store);
      if (ImGui::Checkbox(tr("Annotate##annot"), &active))
        set_active(active);
      gui::AutoRegisterLastItem("checkbox", "Annotate",
                                "Draw notes on this canvas");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s",
          has_store
              ? tr("Circle an area and write a note for agents. Marks are "
                   "saved in annotations.json next to the project file, never "
                   "in the ROM.")
              : tr("Open a project to keep annotations. They are saved next to "
                   "the project file."));
    }

    ImGui::SameLine();
    {
      gui::DisabledScope disabled(!has_store);
      ImGui::Checkbox(tr("Notes##annot_layer"), &layer_visible_);
      gui::AutoRegisterLastItem("checkbox", "Notes", "Show annotation marks");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", tr("Show or hide annotation marks."));
    }

    if (has_store) {
      const int open = OpenAnnotationCount();
      if (open > 0) {
        ImGui::SameLine();
        ImGui::TextDisabled(tr("%d open"), open);
      }
    }
  }

  if (has_store && !store->load_status().ok()) {
    gui::ColoredTextF(
        gui::GetErrorColor(),
        tr("annotations.json could not be read and was left unchanged: %s"),
        std::string(store->load_status().message()).c_str());
  }

  if (!active_) {
    return;
  }

  {
    gui::DisabledScope interactive_disabled(!interactive);
    struct ToolButton {
      AnnotationTool tool;
      const char* label;
      const char* automation_label;
    };
    const ToolButton tools[] = {
        {AnnotationTool::kSelect, tr("Select##annot_tool"),
         "Annotation Select"},
        {AnnotationTool::kEllipse, tr("Ellipse##annot_tool"),
         "Annotation Ellipse"},
        {AnnotationTool::kRect, tr("Box##annot_tool"), "Annotation Box"},
        {AnnotationTool::kFreehand, tr("Draw##annot_tool"), "Annotation Draw"},
        {AnnotationTool::kArrow, tr("Arrow##annot_tool"), "Annotation Arrow"},
        {AnnotationTool::kPin, tr("Pin##annot_tool"), "Annotation Pin"},
    };
    bool first = true;
    for (const ToolButton& button : tools) {
      if (!first)
        ImGui::SameLine();
      first = false;
      if (ImGui::RadioButton(button.label, controller_.tool() == button.tool))
        controller_.set_tool(button.tool);
      gui::AutoRegisterLastItem("radio", button.automation_label);
    }

    const bool can_undo = CanUndo();
    {
      gui::DisabledScope undo_disabled(!can_undo);
      if (ImGui::SmallButton(tr("Undo##annot")))
        (void)Undo();
      gui::AutoRegisterLastItem("button", "Annotation Undo");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", can_undo
                                  ? tr("Undo the last annotation change. Room, "
                                       "map and sheet edits are not affected.")
                                  : tr("No annotation change to undo."));
    }
    ImGui::SameLine();
    const bool can_redo = CanRedo();
    {
      gui::DisabledScope redo_disabled(!can_redo);
      if (ImGui::SmallButton(tr("Redo##annot")))
        (void)Redo();
      gui::AutoRegisterLastItem("button", "Annotation Redo");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", can_redo ? tr("Redo the annotation change.")
                                       : tr("No annotation change to redo."));
    }
    ImGui::SameLine();
    bool show_closed = controller_.show_closed();
    if (ImGui::Checkbox(tr("Show closed##annot"), &show_closed))
      controller_.set_show_closed(show_closed);
    gui::AutoRegisterLastItem("checkbox", "Annotation Show Closed");
    if (!include_toggles) {
      ImGui::SameLine();
      if (ImGui::SmallButton(
              absl::StrCat(ICON_MD_CLOSE " ", tr("Done##annot_done"))
                  .c_str())) {
        set_active(false);
      }
      gui::AutoRegisterLastItem("button", "Annotation Done");
    }

    DrawSelectionControls();
  }

  if (!feedback_.empty()) {
    gui::ColoredText(feedback_.c_str(), feedback_is_error_
                                            ? gui::GetErrorColor()
                                            : gui::GetSuccessColor());
  } else {
    ImGui::TextDisabled("%s", ToolHint(controller_.tool()));
  }
}

void AnnotationCanvasTool::DrawSelectionControls() {
  const core::CanvasAnnotation* selected = controller_.Selected();
  if (selected == nullptr)
    return;
  ImGui::TextWrapped("%s", LabelFor(*selected).c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Edit note##annot")))
    BeginEditSelectedNote();
  gui::AutoRegisterLastItem("button", "Annotation Edit Note");
  ImGui::SameLine();
  const bool closed = selected->status == core::AnnotationStatus::kClosed;
  if (ImGui::SmallButton(closed ? tr("Reopen##annot") : tr("Close##annot"))) {
    (void)SetSelectedStatus(closed ? core::AnnotationStatus::kOpen
                                   : core::AnnotationStatus::kClosed);
  }
  gui::AutoRegisterLastItem("button", "Annotation Close");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", closed ? tr("Mark this annotation open again.")
                                   : tr("Mark this annotation done. Closed "
                                        "marks are hidden unless Show closed "
                                        "is on."));
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Delete##annot")))
    (void)DeleteSelected();
  gui::AutoRegisterLastItem("button", "Annotation Delete");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", tr("Delete this annotation. Undo restores it."));
}

bool AnnotationCanvasTool::DrawCanvas(const AnnotationCanvasFrame& frame,
                                      bool interactive) {
  const bool owns_input =
      active_ && interactive && controller_.store() != nullptr;
  if (frame.draw_list == nullptr || frame.pixels_per_unit <= 0.0f)
    return owns_input;
  gui::IdScope canvas_id(this);
  if (owns_input)
    HandleInput(frame);
  if (layer_visible_ || active_)
    DrawLayer(frame, owns_input);
  if (owns_input || note_open_)
    DrawNotePopup(frame);
  return owns_input;
}

void AnnotationCanvasTool::HandleInput(const AnnotationCanvasFrame& frame) {
  const ImGuiIO& io = ImGui::GetIO();
  if (note_open()) {
    controller_.CancelGesture();
    return;
  }
  const double x = (io.MousePos.x - frame.origin.x) / frame.pixels_per_unit;
  const double y = (io.MousePos.y - frame.origin.y) / frame.pixels_per_unit;

  if (frame.shortcut_focus && !io.WantTextInput) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      // One step back per press: gesture, then selection, then the tool.
      if (!controller_.CancelGesture()) {
        if (controller_.Selected() != nullptr) {
          controller_.ClearSelection();
        } else {
          Stop();
          return;
        }
      }
    }
    if (!controller_.gesture_active() && controller_.Selected() != nullptr &&
        !io.KeyCtrl && !io.KeySuper && !io.KeyAlt &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) ||
         ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
      (void)DeleteSelected();
    }
  }

  if (controller_.gesture_active()) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      controller_.Drag(x, y);
      return;
    }
    const bool was_shape = controller_.tool() != AnnotationTool::kSelect;
    controller_.Release(x, y, io.KeyShift);
    if (controller_.has_pending()) {
      OpenNoteForPending();
    } else if (!controller_.last_status().ok()) {
      Report(controller_.last_status(), "");
    } else if (was_shape && io.KeyShift && controller_.Selected() != nullptr) {
      Report(absl::OkStatus(), tr("Shape added to the selected annotation."));
    }
    return;
  }

  // The canvas's own button is the active item on the frame of a press, so the
  // window check must allow that. frame.hovered already excludes other widgets.
  const bool clicked =
      frame.hovered &&
      ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
      !ImGui::IsMouseDown(ImGuiMouseButton_Middle) &&
      !ImGui::IsMouseDown(ImGuiMouseButton_Right);
  if (!clicked)
    return;
  const double tolerance = kPickPixels / frame.pixels_per_unit;
  feedback_.clear();
  feedback_is_error_ = false;
  if (controller_.tool() == AnnotationTool::kSelect &&
      ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    if (const core::CanvasAnnotation* hit =
            controller_.HitTest(x, y, tolerance)) {
      controller_.Select(hit->id);
      BeginEditSelectedNote();
    }
    return;
  }
  controller_.Press(x, y, tolerance);
}

void AnnotationCanvasTool::DrawLayer(const AnnotationCanvasFrame& frame,
                                     bool owns_input) {
  const float alpha = active_ ? 1.0f : 0.65f;
  const ImU32 shadow = ImGui::GetColorU32(ImGuiCol_WindowBg, 0.85f * alpha);
  const core::AnnotationPoint none;
  const ImGuiIO& io = ImGui::GetIO();

  const core::CanvasAnnotation* hovered = nullptr;
  if (owns_input && frame.hovered && !controller_.gesture_active() &&
      !note_open() &&
      ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
    hovered = controller_.HitTest(
        (io.MousePos.x - frame.origin.x) / frame.pixels_per_unit,
        (io.MousePos.y - frame.origin.y) / frame.pixels_per_unit,
        kPickPixels / frame.pixels_per_unit);
  }

  frame.draw_list->PushClipRect(frame.clip_min, frame.clip_max, true);
  const core::CanvasAnnotation* selected = controller_.Selected();
  for (const core::CanvasAnnotation* annotation : controller_.Visible()) {
    const bool is_selected = active_ && annotation == selected;
    const bool emphasized = is_selected || annotation == hovered;
    const core::AnnotationPoint offset =
        is_selected ? controller_.MoveOffset() : none;
    const ImU32 color = ToU32(AnnotationColor(*annotation), alpha);
    for (const core::AnnotationShape& shape : annotation->shapes)
      DrawShape(frame, shape, offset, color, shadow, emphasized);

    core::AnnotationRect bounds;
    if (!core::AnnotationBounds(*annotation, &bounds))
      continue;
    const ImVec2 top_left = ToScreen(frame, {bounds.x0, bounds.y0}, offset);
    const ImVec2 bottom_right = ToScreen(frame, {bounds.x1, bounds.y1}, offset);
    if (is_selected) {
      frame.draw_list->AddRect({top_left.x - 4.0f, top_left.y - 4.0f},
                               {bottom_right.x + 4.0f, bottom_right.y + 4.0f},
                               ToU32(gui::GetSelectedColor(), 0.9f));
    }
    if (!active_)
      continue;  // Outside the tool the layer is marks only, no text.
    const std::string label = LabelFor(*annotation);
    const ImVec2 text_size = ImGui::CalcTextSize(label.c_str());
    ImVec2 text_pos = {top_left.x, top_left.y - text_size.y - 8.0f};
    text_pos.x = std::max(text_pos.x, frame.clip_min.x + 2.0f);
    text_pos.y = std::max(text_pos.y, frame.clip_min.y + 2.0f);
    frame.draw_list->AddRectFilled(
        {text_pos.x - 2.0f, text_pos.y - 1.0f},
        {text_pos.x + text_size.x + 2.0f, text_pos.y + text_size.y + 1.0f},
        ImGui::GetColorU32(ImGuiCol_PopupBg, 0.85f));
    frame.draw_list->AddText(text_pos, color, label.c_str());
  }

  const ImU32 draft = ToU32(gui::GetAccentColor(), 1.0f);
  if (const std::optional<core::AnnotationShape> preview =
          controller_.PreviewShape()) {
    DrawShape(frame, *preview, none, draft, shadow, true);
  }
  if (const core::AnnotationShape* pending = controller_.pending())
    DrawShape(frame, *pending, none, draft, shadow, true);
  frame.draw_list->PopClipRect();

  if (hovered != nullptr) {
    ImGui::BeginTooltip();
    {
      gui::TextWrapScope wrap_scope(ImGui::GetFontSize() * 28.0f);
      ImGui::TextUnformatted(hovered->note.empty() ? tr("(no note)")
                                                   : hovered->note.c_str());
      ImGui::TextDisabled(
          "%s", absl::StrFormat("%s, %s, %s",
                                core::AnnotationPriorityName(hovered->priority),
                                core::AnnotationStatusName(hovered->status),
                                hovered->id)
                    .c_str());
      if (!hovered->replies.empty()) {
        const core::AnnotationReply& reply = hovered->replies.back();
        ImGui::Separator();
        ImGui::TextUnformatted(
            absl::StrFormat("%s: %s", reply.author, reply.text).c_str());
        if (!reply.link.empty())
          ImGui::TextDisabled("%s", reply.link.c_str());
      }
    }
    ImGui::EndTooltip();
  }
}

void AnnotationCanvasTool::DrawPassiveTarget(
    const AnnotationCanvasFrame& frame,
    const core::AnnotationTarget& target) const {
  const core::CanvasAnnotationStore* store = controller_.store();
  if (store == nullptr || frame.draw_list == nullptr ||
      frame.pixels_per_unit <= 0.0f || !(layer_visible_ || active_)) {
    return;
  }
  const float alpha = 0.65f;
  const ImU32 shadow = ImGui::GetColorU32(ImGuiCol_WindowBg, 0.85f * alpha);
  const core::AnnotationPoint none;
  frame.draw_list->PushClipRect(frame.clip_min, frame.clip_max, true);
  for (const core::CanvasAnnotation* annotation : store->ForTarget(target)) {
    if (annotation->status == core::AnnotationStatus::kClosed &&
        !controller_.show_closed()) {
      continue;
    }
    const ImU32 color = ToU32(AnnotationColor(*annotation), alpha);
    for (const core::AnnotationShape& shape : annotation->shapes)
      DrawShape(frame, shape, none, color, shadow, false);
  }
  frame.draw_list->PopClipRect();
}

const std::vector<int>& AnnotationCanvasTool::TargetsWithMarks(
    core::AnnotationTargetKind kind) {
  const core::CanvasAnnotationStore* store = controller_.store();
  if (store == nullptr) {
    marks_ids_.clear();
    marks_valid_ = false;
    return marks_ids_;
  }
  if (marks_valid_ && marks_store_ == store &&
      marks_revision_ == store->revision() && marks_kind_ == kind &&
      marks_show_closed_ == controller_.show_closed()) {
    return marks_ids_;
  }
  marks_ids_.clear();
  for (const core::CanvasAnnotation& annotation :
       store->document().annotations) {
    if (annotation.target.kind != kind || annotation.shapes.empty())
      continue;
    if (annotation.status == core::AnnotationStatus::kClosed &&
        !controller_.show_closed()) {
      continue;
    }
    marks_ids_.push_back(annotation.target.id);
  }
  std::sort(marks_ids_.begin(), marks_ids_.end());
  marks_ids_.erase(std::unique(marks_ids_.begin(), marks_ids_.end()),
                   marks_ids_.end());
  marks_store_ = store;
  marks_revision_ = store->revision();
  marks_kind_ = kind;
  marks_show_closed_ = controller_.show_closed();
  marks_valid_ = true;
  return marks_ids_;
}

void AnnotationCanvasTool::DrawNotePopup(const AnnotationCanvasFrame& frame) {
  if (note_request_open_) {
    note_request_open_ = false;
    note_open_ = true;
    // Next to the mark, so the note reads as belonging to it.
    core::AnnotationRect bounds;
    bool has_bounds = false;
    if (const core::AnnotationShape* pending = controller_.pending()) {
      bounds = core::AnnotationShapeBounds(*pending);
      has_bounds = true;
    } else if (const core::CanvasAnnotation* selected =
                   controller_.Selected()) {
      has_bounds = core::AnnotationBounds(*selected, &bounds);
    }
    if (has_bounds) {
      ImVec2 anchor = ToScreen(frame, {bounds.x1, bounds.y0}, {});
      anchor.x = std::clamp(anchor.x + 12.0f, frame.clip_min.x,
                            std::max(frame.clip_min.x, frame.clip_max.x));
      anchor.y = std::clamp(anchor.y, frame.clip_min.y,
                            std::max(frame.clip_min.y, frame.clip_max.y));
      ImGui::SetNextWindowPos(anchor, ImGuiCond_Appearing);
    }
    ImGui::OpenPopup(kNotePopupId);
  }
  if (!note_open_)
    return;

  if (!ImGui::BeginPopup(kNotePopupId)) {
    // Closed from outside the popup. Escape drops the draft; a click
    // elsewhere keeps what was typed.
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) || note_text_.empty()) {
      CancelNote();
    } else if (!SaveNote().ok()) {
      note_request_open_ = true;  // Keep the text; show the error.
    }
    return;
  }

  bool save = false;
  bool cancel = false;
  {
    // The scope pops its ID when this block ends, before EndPopup().
    gui::AutoWidgetScope scope("AnnotationNote");
    DrawNotePopupBody(&save, &cancel);
  }
  if (cancel) {
    CancelNote();
    ImGui::CloseCurrentPopup();
  } else if (save && SaveNote().ok()) {
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void AnnotationCanvasTool::DrawNotePopupBody(bool* save_out, bool* cancel_out) {
  ImGui::TextUnformatted(editing_id_.empty() ? tr("What should change here?")
                                             : tr("Edit note"));
  if (ImGui::IsWindowAppearing())
    ImGui::SetKeyboardFocusHere();
  const float width = ImGui::GetFontSize() * 22.0f;
  bool save =
      ImGui::InputTextMultiline("##annot_note_text", &note_text_,
                                {width, ImGui::GetTextLineHeight() * 5.0f},
                                ImGuiInputTextFlags_EnterReturnsTrue |
                                    ImGuiInputTextFlags_CtrlEnterForNewLine);
  gui::AutoRegisterLastItem("input", "Annotation Note");
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
  ImGui::Combo(tr("Priority##annot_note"), &note_priority_,
               "Note\0Bug\0Blocker\0");
  gui::AutoRegisterLastItem("combo", "Annotation Priority");
  if (ImGui::Button(tr("Save##annot_note")))
    save = true;
  gui::AutoRegisterLastItem("button", "Annotation Save");
  ImGui::SameLine();
  bool cancel = ImGui::Button(tr("Cancel##annot_note"));
  gui::AutoRegisterLastItem("button", "Annotation Cancel");
  ImGui::SameLine();
  ImGui::TextDisabled("%s", tr("Enter saves. Ctrl+Enter adds a line."));
  if (feedback_is_error_ && !feedback_.empty())
    gui::ColoredText(feedback_.c_str(), gui::GetErrorColor());
  if (ImGui::IsKeyPressed(ImGuiKey_Escape))
    cancel = true;
  *save_out = save;
  *cancel_out = cancel;
}

}  // namespace yaze::editor
