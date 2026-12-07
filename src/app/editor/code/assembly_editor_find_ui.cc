#include "app/editor/code/assembly_editor.h"

#include <algorithm>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/text_editor.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {

constexpr const char* kCloseTabConfirmPopupId =
    "Unsaved Assembly Changes##confirm_close_tab";

}  // namespace

std::vector<AsmFindMatch> FindMatchesInLines(
    const std::vector<std::string>& lines, std::string_view query,
    bool case_sensitive) {
  std::vector<AsmFindMatch> matches;
  if (query.empty()) {
    return matches;
  }
  const std::string needle =
      case_sensitive ? std::string(query) : absl::AsciiStrToLower(query);
  const int needle_len = static_cast<int>(needle.size());
  for (size_t line_idx = 0; line_idx < lines.size(); ++line_idx) {
    const std::string haystack = case_sensitive
                                     ? lines[line_idx]
                                     : absl::AsciiStrToLower(lines[line_idx]);
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
      matches.push_back(AsmFindMatch{static_cast<int>(line_idx),
                                     static_cast<int>(pos), needle_len});
      pos += std::max<size_t>(1u, needle.size());
    }
  }
  return matches;
}

void AssemblyEditor::DrawFileTabView() {
  if (active_files_.empty()) {
    return;
  }

  int requested_close_file_id = -1;
  if (gui::BeginThemedTabBar("##OpenFileTabs",
                             ImGuiTabBarFlags_Reorderable |
                                 ImGuiTabBarFlags_AutoSelectNewTabs |
                                 ImGuiTabBarFlags_FittingPolicyScroll)) {
    for (int i = 0; i < active_files_.Size; i++) {
      int file_id = active_files_[i];
      if (file_id < 0 || file_id >= static_cast<int>(files_.size())) {
        continue;
      }

      // Extract just the filename from the path
      std::string filename = files_[file_id];
      size_t pos = filename.find_last_of("/\\");
      if (pos != std::string::npos) {
        filename = filename.substr(pos + 1);
      }

      const bool is_active = (active_file_id_ == file_id);
      const bool dirty = IsFileDirty(file_id);
      ImGuiTabItemFlags flags = is_active ? ImGuiTabItemFlags_SetSelected : 0;
      if (dirty) {
        flags |= ImGuiTabItemFlags_UnsavedDocument;
      }
      const std::string tab_label = absl::StrFormat(
          "%s%s###asm_tab_%d", filename, dirty ? " *" : "", file_id);
      bool tab_open = true;

      if (ImGui::BeginTabItem(tab_label.c_str(), &tab_open, flags)) {
        // When tab is selected, update active file
        if (!is_active) {
          active_file_id_ = file_id;
          current_file_ = util::GetFileName(files_[file_id]);
          if (find_bar_open_) {
            RefreshFindMatches();
          }
        }
        ImGui::EndTabItem();
      }

      // Defer tab close until after the loop so confirmation can guard dirty
      // buffers without mutating active_files_ mid-iteration.
      if (!tab_open && requested_close_file_id < 0) {
        requested_close_file_id = file_id;
      }
    }
    gui::EndThemedTabBar();
  }

  if (requested_close_file_id >= 0) {
    RequestCloseTab(requested_close_file_id);
  }
}

void AssemblyEditor::DrawCloseTabConfirm() {
  if (open_close_confirm_popup_) {
    open_close_confirm_popup_ = false;
    ImGui::OpenPopup(kCloseTabConfirmPopupId);
  }
  if (pending_close_file_id_ < 0 ||
      pending_close_file_id_ >= static_cast<int>(files_.size())) {
    return;
  }

  const std::string filename =
      util::GetFileName(files_[pending_close_file_id_]);
  const bool was_open = ImGui::IsPopupOpen(kCloseTabConfirmPopupId);
  if (ImGui::BeginPopupModal(kCloseTabConfirmPopupId, nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    gui::ColoredTextF(gui::GetWarningColor(), "%s %s", ICON_MD_WARNING,
                      tr("Unsaved changes"));
    ImGui::Separator();
    ImGui::TextWrapped(
        tr("\"%s\" has unsaved edits. Save before closing this tab?"),
        filename.c_str());
    ImGui::Separator();
    if (gui::PrimaryButton(ICON_MD_SAVE " Save & Close", ImVec2(140, 0))) {
      (void)ConfirmCloseTab(/*save_before_close=*/true);
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (gui::ColoredButton(ICON_MD_DELETE_OUTLINE " Discard",
                           gui::ButtonType::Warning, ImVec2(120, 0))) {
      (void)ConfirmCloseTab(/*save_before_close=*/false);
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (gui::ThemedButton(tr("Cancel"), ImVec2(100, 0))) {
      CancelCloseTab();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  } else if (was_open && !ImGui::IsPopupOpen(kCloseTabConfirmPopupId)) {
    CancelCloseTab();
  }
}

void AssemblyEditor::DrawFindBar() {
  ImGui::PushID("asm_find_bar");
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(ICON_MD_SEARCH);
  ImGui::SameLine();

  if (focus_find_input_) {
    ImGui::SetKeyboardFocusHere();
    focus_find_input_ = false;
  }
  ImGui::SetNextItemWidth(std::min(gui::ScaledPx(240.0f),
                                   ImGui::GetContentRegionAvail().x * 0.45f));
  const bool enter_pressed =
      ImGui::InputTextWithHint("##query", tr("Find in file..."), &find_query_,
                               ImGuiInputTextFlags_EnterReturnsTrue);
  const bool query_edited = ImGui::IsItemEdited();
  if (ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    find_bar_open_ = false;
  }
  if (query_edited) {
    RefreshFindMatches();
    if (!find_matches_.empty()) {
      SelectFindMatch(0);
    }
  } else if (enter_pressed) {
    if (find_matches_.empty() && !find_query_.empty()) {
      RefreshFindMatches();
    }
    if (ImGui::GetIO().KeyShift) {
      JumpToPrevFindMatch();
    } else {
      JumpToNextFindMatch();
    }
  }

  ImGui::SameLine();
  if (ImGui::Checkbox("Aa", &find_case_sensitive_)) {
    RefreshFindMatches();
    if (!find_matches_.empty()) {
      SelectFindMatch(0);
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Match case"));
  }

  const bool has_matches = !find_matches_.empty();
  ImGui::SameLine();
  {
    gui::DisabledScope disable_prev(!has_matches);
    if (gui::SmallIconButton(ICON_MD_KEYBOARD_ARROW_UP "##prev_match")) {
      JumpToPrevFindMatch();
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", has_matches ? tr("Previous match (Shift+Enter)")
                                        : tr("No matches to navigate"));
  }

  ImGui::SameLine();
  {
    gui::DisabledScope disable_next(!has_matches);
    if (gui::SmallIconButton(ICON_MD_KEYBOARD_ARROW_DOWN "##next_match")) {
      JumpToNextFindMatch();
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", has_matches ? tr("Next match (Enter)")
                                        : tr("No matches to navigate"));
  }

  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  if (!find_query_.empty()) {
    if (has_matches) {
      gui::ScopedTabularFont tabular;
      ImGui::TextDisabled("%d / %zu", find_match_index_ + 1,
                          find_matches_.size());
    } else {
      gui::ColoredTextF(gui::GetWarningColor(), "%s %s", ICON_MD_SEARCH_OFF,
                        tr("No matches"));
    }
  }

  ImGui::SameLine();
  if (gui::SmallIconButton(ICON_MD_CLOSE "##close_find")) {
    find_bar_open_ = false;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr("Close Find bar (Esc)"));
  }

  ImGui::PopID();
  ImGui::Separator();
}

absl::Status AssemblyEditor::SaveFileById(int file_id) {
  if (file_id < 0 || file_id >= static_cast<int>(files_.size()) ||
      file_id >= static_cast<int>(open_files_.size())) {
    return absl::FailedPreconditionError("No active file to save.");
  }

  const std::string& path = files_[file_id];
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file.is_open()) {
    return absl::InvalidArgumentError(
        absl::StrCat("Cannot write file: ", path));
  }

  const std::string text = open_files_[file_id].GetText();
  file << text;
  file.flush();
  if (!file.good()) {
    return absl::InternalError(absl::StrCat("Failed writing file: ", path));
  }
  file.close();
  if (file_id >= static_cast<int>(saved_file_contents_.size())) {
    saved_file_contents_.resize(file_id + 1);
  }
  saved_file_contents_[file_id] = text;
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        absl::StrCat("Saved ", util::GetFileName(path)), ToastType::kSuccess);
  }
  return absl::OkStatus();
}

absl::Status AssemblyEditor::Save() {
  if (!HasActiveFile()) {
    return absl::FailedPreconditionError("No active file to save.");
  }
  return SaveFileById(active_file_id_);
}

bool AssemblyEditor::IsFileDirty(int file_id) const {
  if (file_id < 0 || file_id >= static_cast<int>(open_files_.size()) ||
      file_id >= static_cast<int>(saved_file_contents_.size())) {
    return false;
  }
  return open_files_[file_id].GetText() != saved_file_contents_[file_id];
}

bool AssemblyEditor::IsActiveFileDirty() const {
  return HasActiveFile() && IsFileDirty(active_file_id_);
}

bool AssemblyEditor::HasUnsavedFiles() const {
  for (int i = 0; i < active_files_.Size; ++i) {
    if (IsFileDirty(active_files_[i])) {
      return true;
    }
  }
  return false;
}

void AssemblyEditor::CloseTabImmediate(int file_id) {
  for (int i = 0; i < active_files_.Size; ++i) {
    if (active_files_[i] == file_id) {
      active_files_.erase(active_files_.Data + i);
      break;
    }
  }
  if (active_file_id_ == file_id) {
    active_file_id_ = active_files_.empty() ? -1 : active_files_[0];
    if (active_file_id_ >= 0 &&
        active_file_id_ < static_cast<int>(files_.size())) {
      current_file_ = util::GetFileName(files_[active_file_id_]);
    } else {
      current_file_.clear();
    }
    find_matches_.clear();
    find_match_index_ = -1;
  }
}

void AssemblyEditor::RequestCloseTab(int file_id) {
  if (file_id < 0 || file_id >= static_cast<int>(files_.size())) {
    return;
  }
  if (!IsFileDirty(file_id)) {
    CloseTabImmediate(file_id);
    return;
  }
  pending_close_file_id_ = file_id;
  open_close_confirm_popup_ = true;
}

bool AssemblyEditor::ConfirmCloseTab(bool save_before_close) {
  if (pending_close_file_id_ < 0) {
    return false;
  }
  const int file_id = pending_close_file_id_;
  if (save_before_close) {
    const absl::Status status = SaveFileById(file_id);
    if (!status.ok()) {
      ReportActionFailure("Save failed", status);
      CancelCloseTab();
      return false;
    }
  }
  CancelCloseTab();
  CloseTabImmediate(file_id);
  return true;
}

void AssemblyEditor::CancelCloseTab() {
  pending_close_file_id_ = -1;
  open_close_confirm_popup_ = false;
}

void AssemblyEditor::SetActiveBufferTextForTest(const std::string& text) {
  GetActiveEditor()->SetText(text);
}

absl::Status AssemblyEditor::Find() {
  find_bar_open_ = true;
  focus_find_input_ = true;
  if (!find_query_.empty()) {
    RefreshFindMatches();
  }
  return absl::OkStatus();
}

void AssemblyEditor::RefreshFindMatches() {
  find_matches_.clear();
  find_match_index_ = -1;
  if (find_query_.empty()) {
    return;
  }
  const TextEditor* editor = GetActiveEditor();
  find_matches_ = FindMatchesInLines(editor->GetTextLines(), find_query_,
                                     find_case_sensitive_);
}

bool AssemblyEditor::SelectFindMatch(int match_index) {
  if (find_matches_.empty()) {
    find_match_index_ = -1;
    return false;
  }
  const int count = static_cast<int>(find_matches_.size());
  find_match_index_ = ((match_index % count) + count) % count;
  const AsmFindMatch& match = find_matches_[find_match_index_];
  TextEditor* editor = GetActiveEditor();
  const TextEditor::Coordinates start(match.line, match.column);
  const TextEditor::Coordinates end(match.line, match.column + match.length);
  editor->SetCursorPosition(start);
  editor->SetSelection(start, end);
  return true;
}

size_t AssemblyEditor::FindInActiveBuffer(std::string_view query,
                                          bool case_sensitive) {
  find_query_ = std::string(query);
  find_case_sensitive_ = case_sensitive;
  find_bar_open_ = true;
  RefreshFindMatches();
  if (!find_matches_.empty()) {
    SelectFindMatch(0);
  }
  return find_matches_.size();
}

bool AssemblyEditor::JumpToNextFindMatch() {
  if (find_matches_.empty()) {
    RefreshFindMatches();
  }
  if (find_matches_.empty()) {
    return false;
  }
  return SelectFindMatch(find_match_index_ + 1);
}

bool AssemblyEditor::JumpToPrevFindMatch() {
  if (find_matches_.empty()) {
    RefreshFindMatches();
  }
  if (find_matches_.empty()) {
    return false;
  }
  const int target = find_match_index_ <= 0
                         ? static_cast<int>(find_matches_.size()) - 1
                         : find_match_index_ - 1;
  return SelectFindMatch(target);
}

}  // namespace yaze::editor
