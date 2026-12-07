#include "app/editor/oracle/panels/annotation_overlay_panel.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/annotation/annotation_store_registry.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

namespace {

ImVec4 RowColor(const core::CanvasAnnotation& annotation) {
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

std::string FirstLine(const std::string& note) {
  std::string line = note.substr(0, note.find('\n'));
  if (line.empty())
    line = tr("(no note)");
  return line;
}

bool ContainsCaseInsensitive(std::string haystack, std::string needle) {
  const auto lower = [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  };
  std::transform(haystack.begin(), haystack.end(), haystack.begin(), lower);
  std::transform(needle.begin(), needle.end(), needle.begin(), lower);
  return haystack.find(needle) != std::string::npos;
}

}  // namespace

void AnnotationOverlayPanel::Report(const absl::Status& status,
                                    const char* ok_message) {
  feedback_is_error_ = !status.ok();
  feedback_ =
      status.ok() ? std::string(ok_message) : std::string(status.message());
}

bool AnnotationOverlayPanel::PassesFilters(
    const core::CanvasAnnotation& annotation) const {
  if (filter_kind_ > 0 &&
      static_cast<int>(annotation.target.kind) != filter_kind_ - 1) {
    return false;
  }
  if (filter_id_ >= 0 && annotation.target.id != filter_id_)
    return false;
  if (filter_status_ == 0 &&
      annotation.status == core::AnnotationStatus::kClosed) {
    return false;
  }
  if (filter_status_ >= 2 &&
      static_cast<int>(annotation.status) != filter_status_ - 2) {
    return false;
  }
  if (filter_priority_ > 0 &&
      static_cast<int>(annotation.priority) != filter_priority_ - 1) {
    return false;
  }
  if (!search_filter_.empty()) {
    bool match = ContainsCaseInsensitive(annotation.note, search_filter_) ||
                 ContainsCaseInsensitive(
                     core::AnnotationTargetToString(annotation.target),
                     search_filter_) ||
                 ContainsCaseInsensitive(annotation.id, search_filter_);
    if (!match) {
      for (const auto& reply : annotation.replies) {
        if (ContainsCaseInsensitive(reply.text, search_filter_) ||
            ContainsCaseInsensitive(reply.link, search_filter_)) {
          match = true;
          break;
        }
      }
    }
    if (!match) {
      return false;
    }
  }
  return true;
}

void AnnotationOverlayPanel::Draw(bool* /*p_open*/) {
  const project::YazeProject* project =
      ContentRegistry::Context::current_project();
  core::CanvasAnnotationStore* store = GetAnnotationStore(project);
  if (store == nullptr) {
    gui::EmptyStateOptions empty = gui::EmptyNoProject();
    empty.detail =
        tr("Annotations are saved in annotations.json next to the "
           "project file. Open a project to draw and list them.");
    gui::DrawEmptyState(empty);
    return;
  }
  // Agents reply through z3ed while the editor is open.
  const double now = ImGui::GetTime();
  if (now - last_reload_check_ >= 1.0) {
    last_reload_check_ = now;
    (void)store->ReloadIfChanged();  // Shown through load_status() below.
  }
  DrawForStore(store, GetLegacyAnnotationImportStatus(project));
}

void AnnotationOverlayPanel::DrawForStore(
    core::CanvasAnnotationStore* store,
    const absl::Status& legacy_import_status) {
  if (store == nullptr)
    return;
  if (!store->load_status().ok()) {
    gui::ColoredTextF(
        gui::GetErrorColor(),
        tr("annotations.json could not be read and was left unchanged: %s"),
        std::string(store->load_status().message()).c_str());
    ImGui::TextWrapped("%s", store->path().string().c_str());
    return;
  }
  if (!legacy_import_status.ok()) {
    gui::ColoredTextF(
        gui::GetWarningColor(),
        tr("Older room notes in the code folder were not imported: %s"),
        std::string(legacy_import_status.message()).c_str());
  }

  DrawWorkflowPanelStrip("oracle.annotations");
  DrawHoverDetailsToggle(&show_hover_details_, "##AnnotationHover");
  ImGui::Separator();
  DrawFilters();
  ImGui::Separator();
  DrawList(store);
  ImGui::Separator();
  DrawDetail(store);
  DrawAddRoomNote(store);

  if (!feedback_.empty()) {
    gui::ColoredText(feedback_.c_str(), feedback_is_error_
                                            ? gui::GetErrorColor()
                                            : gui::GetSuccessColor());
  }
}

void AnnotationOverlayPanel::DrawFilters() {
  const float width = ImGui::GetFontSize() * 7.0f;
  ImGui::SetNextItemWidth(width);
  ImGui::Combo(tr("Where##annot_filter_kind"), &filter_kind_,
               "All\0Rooms\0Maps\0Sheets\0");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(width);
  ImGui::InputInt(tr("Id##annot_filter_id"), &filter_id_, 1, 16,
                  ImGuiInputTextFlags_CharsHexadecimal);
  filter_id_ = std::max(filter_id_, -1);
  if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details_))
    ImGui::SetTooltip("%s", tr("Room, map or sheet id in hex. -1 shows all."));
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Any##annot_filter_any")))
    filter_id_ = -1;
  ImGui::SetNextItemWidth(width * 1.4f);
  ImGui::Combo(tr("Status##annot_filter_status"), &filter_status_,
               "Not closed\0All\0Open\0Addressed\0Closed\0");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(width);
  ImGui::Combo(tr("Priority##annot_filter_priority"), &filter_priority_,
               "All\0Note\0Bug\0Blocker\0");
  ImGui::SetNextItemWidth(width * 2.2f);
  ImGui::InputTextWithHint(
      "##annot_search", tr("Filter note, target, reply..."), &search_filter_);
  if (!search_filter_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearAnnotSearch",
                                ImGui::GetFrameHeight())) {
      search_filter_.clear();
    }
  }
}

void AnnotationOverlayPanel::DrawList(core::CanvasAnnotationStore* store) {
  rows_.clear();
  for (const core::CanvasAnnotation& annotation :
       store->document().annotations) {
    if (PassesFilters(annotation))
      rows_.push_back(&annotation);
  }

  const float list_height =
      std::max(ImGui::GetTextLineHeightWithSpacing() * 5.0f,
               ImGui::GetContentRegionAvail().y * 0.4f);
  if (ImGui::BeginChild("annotation_list", {0.0f, list_height},
                        ImGuiChildFlags_Borders)) {
    if (rows_.empty()) {
      gui::EmptyStateOptions empty;
      empty.icon = ICON_MD_NOTES;
      empty.compact = true;
      if (store->document().annotations.empty()) {
        empty.title = tr("No annotations yet");
        empty.detail =
            tr("Turn on Annotate above a room, map or sheet "
               "canvas, circle an area and type a note.");
      } else {
        empty.title = tr("No annotations match the filters");
        empty.action_label = tr("Show all");
        empty.on_action = [this]() {
          filter_kind_ = 0;
          filter_id_ = -1;
          filter_status_ = 1;
          filter_priority_ = 0;
          search_filter_.clear();
        };
      }
      gui::DrawEmptyState(empty);
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows_.size()));
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const core::CanvasAnnotation& annotation = *rows_[i];
        gui::IdScope row_id(annotation.id.c_str());
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        const float line = ImGui::GetTextLineHeight();
        ImGui::GetWindowDrawList()->AddCircleFilled(
            {cursor.x + line * 0.5f, cursor.y + line * 0.5f}, line * 0.3f,
            ImGui::GetColorU32(RowColor(annotation)));
        ImGui::Dummy({line, line});
        ImGui::SameLine();
        std::string label = absl::StrFormat(
            "%s  %s", core::AnnotationTargetToString(annotation.target),
            FirstLine(annotation.note));
        if (annotation.status != core::AnnotationStatus::kOpen) {
          label += absl::StrFormat(
              "  [%s]", core::AnnotationStatusName(annotation.status));
        }
        if (!annotation.replies.empty()) {
          label += absl::StrFormat("  (%d)",
                                   static_cast<int>(annotation.replies.size()));
        }
        if (annotation.shapes.empty())
          label += tr("  (no mark)");
        if (ImGui::Selectable(label.c_str(), selected_id_ == annotation.id))
          selected_id_ = annotation.id;
      }
    }
  }
  ImGui::EndChild();
}

void AnnotationOverlayPanel::DrawDetail(core::CanvasAnnotationStore* store) {
  const bool can_undo = store->CanUndo();
  {
    gui::DisabledScope disabled(!can_undo);
    if (ImGui::SmallButton(tr("Undo##annot_panel")))
      Report(store->Undo(), tr("Annotation change undone."));
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
      ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("%s", can_undo ? tr("Undo the last annotation change.")
                                     : tr("No annotation change to undo."));
  }
  ImGui::SameLine();
  const bool can_redo = store->CanRedo();
  {
    gui::DisabledScope disabled(!can_redo);
    if (ImGui::SmallButton(tr("Redo##annot_panel")))
      Report(store->Redo(), tr("Annotation change redone."));
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
      ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("%s", can_redo ? tr("Redo the annotation change.")
                                     : tr("No annotation change to redo."));
  }

  const core::CanvasAnnotation* selected = store->Find(selected_id_);
  if (selected == nullptr) {
    seeded_id_.clear();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", tr("Select an annotation to read its replies."));
    return;
  }
  // Fill the edit buffers when the selection changes, or when the stored
  // annotation changed under an untouched buffer (undo, agent reply).
  if (seeded_id_ != selected->id || seeded_revision_ != store->revision()) {
    const bool same = seeded_id_ == selected->id;
    if (!same || !ImGui::IsAnyItemActive()) {
      if (!same)
        reply_text_.clear();
      edit_note_ = selected->note;
      edit_priority_ = static_cast<int>(selected->priority);
      seeded_id_ = selected->id;
      seeded_revision_ = store->revision();
    }
  }

  ImGui::SameLine();
  const std::string target_str =
      core::AnnotationTargetToString(selected->target);
  if (ImGui::SmallButton((std::string(ICON_MD_OPEN_IN_NEW " Open ") +
                          target_str + "##annot_open_target")
                             .c_str())) {
    (void)DispatchProjectWorkflowTargetJump(target_str);
  }
  ImGui::SameLine();
  ImGui::TextDisabled(
      "%s", absl::StrFormat("%s  %s  %s  %d %s  %s", target_str,
                            core::AnnotationStatusName(selected->status),
                            selected->created_at,
                            static_cast<int>(selected->shapes.size()),
                            selected->shapes.size() == 1 ? "mark" : "marks",
                            selected->rom_sha1.empty()
                                ? std::string()
                                : "rom " + selected->rom_sha1.substr(0, 8))
                .c_str());

  ImGui::InputTextMultiline("##annot_panel_note", &edit_note_,
                            {-1.0f, ImGui::GetTextLineHeight() * 4.0f});
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
  ImGui::Combo(tr("Priority##annot_panel_priority"), &edit_priority_,
               "Note\0Bug\0Blocker\0");
  ImGui::SameLine();
  const bool changed = edit_note_ != selected->note ||
                       edit_priority_ != static_cast<int>(selected->priority);
  {
    gui::DisabledScope disabled(!changed);
    if (ImGui::Button(tr("Save note##annot_panel"))) {
      core::CanvasAnnotation updated = *selected;
      updated.note = edit_note_;
      updated.priority = static_cast<core::AnnotationPriority>(
          std::clamp(edit_priority_, 0, 2));
      Report(store->Update(updated), tr("Note saved to annotations.json."));
      selected = store->Find(selected_id_);
      if (selected == nullptr)
        return;
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !changed &&
      ShouldShowHoverDetails(show_hover_details_))
    ImGui::SetTooltip("%s", tr("The note and priority are unchanged."));

  ImGui::SameLine();
  const bool closed = selected->status == core::AnnotationStatus::kClosed;
  if (ImGui::Button(closed ? tr("Reopen##annot_panel")
                           : tr("Close##annot_panel"))) {
    // Closing is the owner's call, made here in the editor. z3ed cannot.
    Report(store->Reply(selected_id_, {},
                        closed ? core::AnnotationStatus::kOpen
                               : core::AnnotationStatus::kClosed,
                        core::AnnotationActor::kEditorUser),
           closed ? tr("Annotation reopened.")
                  : tr("Annotation closed. Undo reopens it."));
    selected = store->Find(selected_id_);
    if (selected == nullptr)
      return;
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Delete##annot_panel"))) {
    Report(store->Remove(selected_id_),
           tr("Annotation deleted. Undo restores it."));
    return;
  }

  for (const core::AnnotationReply& reply : selected->replies) {
    ImGui::Separator();
    ImGui::TextDisabled("%s  %s", reply.author.c_str(),
                        reply.created_at.c_str());
    if (!reply.text.empty())
      ImGui::TextWrapped("%s", reply.text.c_str());
    if (!reply.link.empty()) {
      gui::IdScope reply_id(&reply);
      gui::ColoredText(reply.link.c_str(), gui::GetInfoColor());
      if (ResolveWorkflowTarget(reply.link).kind !=
          WorkflowTargetKind::kUnknown) {
        ImGui::SameLine();
        if (ImGui::SmallButton(tr("Open##annot_reply_open"))) {
          (void)DispatchProjectWorkflowTargetJump(reply.link);
        }
      }
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_CONTENT_COPY "##CopyAnnotReplyLink",
                                  ImGui::GetFrameHeight())) {
        ImGui::SetClipboardText(reply.link.c_str());
      }
    }
  }

  ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 6.0f);
  const bool enter = ImGui::InputTextWithHint(
      "##annot_panel_reply", tr("Reply to the agent"), &reply_text_,
      ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine();
  bool send = false;
  {
    gui::DisabledScope disabled(reply_text_.empty());
    send = ImGui::Button(tr("Reply##annot_panel"));
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
      reply_text_.empty() && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("%s", tr("Type a reply first."));
  }
  if ((enter || send) && !reply_text_.empty()) {
    core::AnnotationReply reply;
    reply.author = "scawful";
    reply.text = reply_text_;
    absl::Status status =
        store->Reply(selected_id_, std::move(reply), std::nullopt,
                     core::AnnotationActor::kEditorUser);
    Report(status, tr("Reply saved to annotations.json."));
    if (status.ok())
      reply_text_.clear();
  }
}

void AnnotationOverlayPanel::DrawAddRoomNote(
    core::CanvasAnnotationStore* store) {
  if (!ImGui::CollapsingHeader(tr("Add a room note without a mark")))
    return;
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
  ImGui::InputInt(tr("Room##annot_new_room"), &new_room_id_, 1, 16,
                  ImGuiInputTextFlags_CharsHexadecimal);
  new_room_id_ = std::clamp(new_room_id_, 0, core::kAnnotationMaxRoomId);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
  ImGui::Combo(tr("Priority##annot_new_priority"), &new_room_priority_,
               "Note\0Bug\0Blocker\0");
  ImGui::InputTextMultiline("##annot_new_note", &new_room_note_,
                            {-1.0f, ImGui::GetTextLineHeight() * 3.0f});
  {
    gui::DisabledScope disabled(new_room_note_.empty());
    if (ImGui::Button(tr("Add note##annot_new"))) {
      core::CanvasAnnotation annotation;
      annotation.target = {core::AnnotationTargetKind::kRoom, new_room_id_};
      annotation.note = new_room_note_;
      annotation.priority = static_cast<core::AnnotationPriority>(
          std::clamp(new_room_priority_, 0, 2));
      if (const project::YazeProject* project =
              ContentRegistry::Context::current_project()) {
        annotation.rom_sha1 = core::ComputeProjectRomSha1(*project);
      }
      auto id = store->Add(std::move(annotation));
      Report(id.status(), tr("Room note saved to annotations.json."));
      if (id.ok()) {
        selected_id_ = *id;
        new_room_note_.clear();
      }
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
      new_room_note_.empty() && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("%s", tr("Type the note first."));
  }
}

// Auto-register AnnotationOverlayPanel with ContentRegistry
REGISTER_PANEL(AnnotationOverlayPanel);

}  // namespace yaze::editor
