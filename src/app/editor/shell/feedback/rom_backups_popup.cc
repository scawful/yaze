#include <algorithm>
#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/editor_manager.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

void PopupManager::DrawRomBackupManagerPopup() {
  auto* toast = editor_manager_->toast_manager();
  const auto report = [toast](const absl::Status& status, const char* done) {
    if (!toast)
      return;
    if (status.ok())
      toast->Show(done, ToastType::kSuccess);
    else
      toast->Show(std::string(status.message()), ToastType::kError);
  };
  const auto tip = [](const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("%s", text);
  };

  auto* rom = editor_manager_->GetCurrentRom();
  if (!rom || !rom->is_loaded()) {
    ImGui::TextUnformatted(tr("No ROM loaded."));
    if (ImGui::Button(tr("Close")))
      Hide(PopupID::kRomBackups);
    return;
  }

  // Listing walks the whole backup folder, so it runs when something changes
  // and not every frame.
  auto& list = restore_points_;
  if (ImGui::IsWindowAppearing() || list.rom != rom->filename())
    list = {.rom = rom->filename(),
            .entries = editor_manager_->GetRestorePoints()};
  bool changed = false;

  if (editor_manager_->IsRomBackupRestorePending()) {
    ImGui::TextUnformatted(tr("Older copy open. Save to keep it."));
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_UNDO " Discard"))
      report(editor_manager_->DiscardPendingRomBackupRestore(),
             tr("Back to the saved file"));
    ImGui::Separator();
  }

  ImGui::SetNextItemWidth(gui::ScaledPx(280.0f));
  ImGui::InputTextWithHint("##restore_point_name", tr("Name"), &list.name);
  ImGui::SameLine();
  {
    gui::DisabledScope unnamed(list.name.empty());
    if (ImGui::Button(ICON_MD_BOOKMARK_ADD " Save restore point")) {
      const auto status = editor_manager_->SaveRestorePoint(list.name);
      report(status, tr("Restore point saved"));
      if (status.ok()) {
        list.name.clear();
        changed = true;
      }
    }
  }
  tip(list.name.empty()
          ? tr("Type a name first.")
          : tr("Keeps a copy of the saved file. Open edits are not in it until "
               "you save."));
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_DELETE_SWEEP "##prune")) {
    report(editor_manager_->PruneRomBackups(), tr("Old backups removed"));
    changed = true;
  }
  tip(
      tr("Remove old automatic backups. Named restore points and copies made "
         "elsewhere stay."));

  const float footer = ImGui::GetFrameHeightWithSpacing();
  if (list.entries.empty()) {
    ImGui::TextDisabled("%s", tr("No backups found."));
  } else if (ImGui::BeginTable(
                 "RomBackupTable", 3,
                 ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                     ImGuiTableFlags_BordersInnerH,
                 ImVec2(0.0f,
                        std::max(gui::ScaledPx(120.0f),
                                 ImGui::GetContentRegionAvail().y - footer)))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("When"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(tr("Restore point"),
                            ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(list.entries.size()));
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const auto& point = list.entries[row];
        gui::IdScope id(row);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(RestorePointTime(point).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(RestorePointName(point).c_str());
        tip(point.path.c_str());
        ImGui::TableNextColumn();
        if (ImGui::Button(ICON_MD_COMPARE " Compare")) {
          const auto status = editor_manager_->CompareWithRestorePoint(point);
          if (status.ok())
            Hide(PopupID::kRomBackups);
          else
            report(status, "");
        }
        tip(tr("Bring back single rooms or maps from this copy."));
        ImGui::SameLine();
        {
          gui::DisabledScope unmanaged(!point.managed);
          if (ImGui::Button(ICON_MD_RESTORE "##restore"))
            report(editor_manager_->RestoreRomBackup(point.path),
                   tr("Older copy open. Save to keep it."));
        }
        tip(point.managed
                ? tr("Open this whole copy in place of the project ROM.")
                : tr("Yaze did not make this copy, so it can't replace the "
                     "whole project ROM. Compare brings back rooms and maps."));
        ImGui::SameLine();
        if (ImGui::Button(ICON_MD_OPEN_IN_NEW "##open")) {
          const auto status = editor_manager_->OpenRomOrProject(
              point.path, EditorManager::LoadOptionsPrompt::kAskBackupCopy);
          if (!status.ok())
            report(status, "");
        }
        tip(tr("Open this copy on its own."));
        ImGui::SameLine();
        if (ImGui::Button(ICON_MD_CONTENT_COPY "##copy"))
          ImGui::SetClipboardText(point.path.c_str());
        tip(tr("Copy its path."));
      }
    }
    ImGui::EndTable();
  }
  if (changed)
    list.entries = editor_manager_->GetRestorePoints();

  if (ImGui::Button(tr("Close")))
    Hide(PopupID::kRomBackups);
}

}  // namespace yaze::editor
