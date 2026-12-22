#include "app/editor/editor_manager.h"
#include "app/editor/editor_manager_bring_in.h"
#include "app/editor/editor_manager_history.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/shell/coordinator/ui_coordinator.h"
#include "app/editor/shell/windows/private_rom_pictures.h"
#include "app/editor/system/session/pending_rom_model_changes.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "core/proposal_queue.h"
#include "imgui/imgui.h"
#include "rom/private_rom_diff.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {
using State = rom::PrivateRomRangeState;
const char* StateName(State state) {
  switch (state) {
    case State::kApplicable:
      return "Applicable";
    case State::kAlreadyApplied:
      return "Already in current";
    case State::kConflict:
      return "Conflict";
  }
  return "";
}

std::string HexRow(const std::vector<uint8_t>& bytes, size_t start,
                   size_t end) {
  if (start >= bytes.size())
    return "—";
  std::string row;
  for (size_t i = start; i < std::min(end, bytes.size()); ++i) {
    if (!row.empty())
      row += ' ';
    absl::StrAppendFormat(&row, "%02X", bytes[i]);
  }
  return row;
}
}  // namespace

struct PrivateRomDiffView {
  enum class Page { kRooms, kMaps, kPictures, kBytes };
  BringInPage bring_in;
  Page page = Page::kBytes;
  bool pick_page = true;  // Applies `page` to the tabs once.
  bool reading_maps = false;
  // False for the project's own changed file: its byte list is "Show diff".
  bool has_bytes = true;
  bool has_maps = true;
  // Set when this window lists older versions of one room or map instead.
  std::shared_ptr<ItemHistory> history;
  rom::PrivateRomDiff diff;
  bool shown = true;
  bool has_pictures = false;
  PrivateRomPictures pictures;
  size_t session_id = 0;
  std::string project_file, rom_file, title, status, exported;
  std::string exported_sha256;
  enum class Playtest { kNone, kPrivate, kMerged };
  Playtest pending_playtest = Playtest::kNone;
  bool focus = true;
  std::vector<uint8_t> selected;
  size_t selected_count = 0;
  size_t inspect = 0;
  int filter = 0;
  std::vector<size_t> visible;

  void Filter() {
    visible.clear();
    for (size_t i = 0; i < diff.ranges.size(); ++i)
      if (!filter || static_cast<int>(diff.ranges[i].state) == filter - 1)
        visible.push_back(i);
    if (!visible.empty())
      inspect = visible.front();
  }

  void DrawRanges() {
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_ScrollY |
                                      ImGuiTableFlags_RowBg |
                                      ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable(
            "##rom_ranges", 4, flags,
            ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 9)))
      return;
    ImGui::TableSetupColumn("Merge", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("PC offset");
    ImGui::TableSetupColumn("Bytes");
    ImGui::TableSetupColumn("Status");
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(visible.size()));
    while (clip.Step()) {
      for (int row = clip.DisplayStart; row < clip.DisplayEnd; ++row) {
        const size_t index = visible[row];
        const auto& h = diff.ranges[index];
        gui::IdScope row_id(static_cast<int>(index));
        ImGui::TableNextRow(0, ImGui::GetFrameHeightWithSpacing());
        ImGui::TableSetColumnIndex(0);
        if (h.state == State::kApplicable) {
          bool want = selected[index];
          if (ImGui::Checkbox("##include", &want)) {
            selected[index] = want;
            if (want)
              ++selected_count;
            else
              --selected_count;
            inspect = index;
          }
        }
        ImGui::TableSetColumnIndex(1);
        const auto offset = absl::StrFormat("$%06X", h.begin);
        if (ImGui::Selectable(offset.c_str(), inspect == index))
          inspect = index;
        ImGui::TableSetColumnIndex(2);
        ImGui::Text("%zu%s", h.end - h.begin, h.resizes_rom ? " (resize)" : "");
        ImGui::TableSetColumnIndex(3);
        ImGui::TextUnformatted(StateName(h.state));
      }
    }
    ImGui::EndTable();
  }

  void DrawBytes() const {
    if (visible.empty())
      return;
    const auto& h = diff.ranges[inspect];
    ImGui::Text("PC $%06zX–$%06zX", h.begin, h.end - 1);
    constexpr size_t width = 8;
    if (!ImGui::BeginTable(
            "##range_bytes", 4,
            ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_Resizable,
            ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 7)))
      return;
    for (const char* label : {"Offset", "Baseline", "Current", "Private"})
      ImGui::TableSetupColumn(label);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>((h.end - h.begin + width - 1) / width));
    while (clip.Step()) {
      for (int row = clip.DisplayStart; row < clip.DisplayEnd; ++row) {
        const size_t start = h.begin + row * width;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Text("$%06zX", start);
        for (const auto* bytes :
             {&diff.baseline, &diff.current, &diff.candidate}) {
          ImGui::TableNextColumn();
          ImGui::TextUnformatted(
              HexRow(*bytes, start, std::min(start + width, h.end)).c_str());
        }
      }
    }
    ImGui::EndTable();
  }
};

namespace {
absl::Status CheckComparisonSource(const EditorManager& manager) {
  const auto* coordinator = manager.session_coordinator();
  const auto* session =
      coordinator ? static_cast<const RomSession*>(coordinator->GetSession(
                        manager.GetCurrentSessionIndex()))
                  : nullptr;
  if (!session)
    return absl::FailedPreconditionError(
        "Open the project ROM to compare the proposal.");
  if (HasPendingRomModelChanges(*session))
    return absl::FailedPreconditionError(
        "Save your pending editor changes, then reopen the comparison.");
  return absl::OkStatus();
}
}  // namespace

absl::Status EditorManager::OpenPrivateRomDiffForReview(
    const core::ProposalQueueEntry& entry) {
  const Rom* active_rom = GetCurrentRom();
  if (!active_rom || !active_rom->is_loaded())
    return absl::FailedPreconditionError(
        "Open the project ROM to compare the proposal.");
  auto view = std::make_shared<PrivateRomDiffView>();
  ASSIGN_OR_RETURN(
      view->diff,
      rom::LoadPrivateRomDiff(entry.baseline_rom_path, entry.baseline_sha256,
                              entry.candidate_rom_path, entry.candidate_sha256,
                              active_rom->vector(), active_rom->copier_header(),
                              active_rom->filename()));
  view->session_id = GetCurrentSessionId();
  view->rom_file = active_rom->filename();
  view->project_file = current_project_.filepath;
  view->title = entry.title;
  view->has_pictures = true;
  view->bring_in.source = entry.title;
  view->selected.resize(view->diff.ranges.size());
  view->Filter();
  ClosePrivateRomDiff();
  LoadComparisonPages(*view, tr("Private copy"));
  private_rom_diff_view_ = std::move(view);
  return absl::OkStatus();
}

void EditorManager::LoadComparisonPages(PrivateRomDiffView& view,
                                        const std::string& label) {
  LoadBringInRooms(&view.diff.baseline, view.diff.candidate, label,
                   view.bring_in);
  // Maps take a moment to read, so they wait for their tab unless there is
  // nothing to show under Rooms.
  if (view.bring_in.rooms && !view.bring_in.rooms->rooms().empty()) {
    view.page = PrivateRomDiffView::Page::kRooms;
    return;
  }
  LoadBringInMaps(&view.diff.baseline, view.diff.candidate, view.bring_in);
  if (view.bring_in.maps && !view.bring_in.maps->maps().empty())
    view.page = PrivateRomDiffView::Page::kMaps;
}

absl::Status EditorManager::CompareWithRestorePoint(
    const RomFileManager::BackupEntry& point) {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session || !session->rom.is_loaded() || session->rom.filename().empty())
    return absl::FailedPreconditionError("Open the project ROM first.");
  Rom saved, older;
  RETURN_IF_ERROR(saved.LoadFromFile(session->rom.filename()));
  RETURN_IF_ERROR(older.LoadFromFile(point.path));
  auto view = std::make_shared<PrivateRomDiffView>();
  view->has_bytes = false;
  view->page = PrivateRomDiffView::Page::kRooms;
  view->title = absl::StrFormat("%s  %s", RestorePointTime(point),
                                RestorePointName(point));
  view->bring_in.source = view->title;
  view->session_id = session->session_id();
  view->rom_file = session->rom.filename();
  view->project_file = current_project_.filepath;
  // Measured from the saved file, so unsaved edits count as mine and bringing
  // one in puts back what the older copy had.
  view->diff.baseline = saved.vector();
  view->diff.candidate = older.vector();
  ClosePrivateRomDiff();
  LoadComparisonPages(*view, tr("Older copy"));
  private_rom_diff_view_ = std::move(view);
  return absl::OkStatus();
}

absl::Status EditorManager::OpenItemHistory(EditorType type, int id) {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session || !session->rom.is_loaded() || session->rom.filename().empty())
    return absl::FailedPreconditionError("Open the project ROM first.");
  RETURN_IF_ERROR(EnsureEditorAssetsLoaded(type));
  auto view = std::make_shared<PrivateRomDiffView>();
  view->has_bytes = false;
  view->has_maps = false;
  view->page = PrivateRomDiffView::Page::kRooms;
  view->session_id = session->session_id();
  view->rom_file = session->rom.filename();
  view->project_file = current_project_.filepath;
  view->history = StartItemHistory(type, id);
  view->title = view->history->name;
  ClosePrivateRomDiff();
  private_rom_diff_view_ = std::move(view);
  return absl::OkStatus();
}

std::shared_ptr<ItemHistory> EditorManager::OpenedItemHistory() const {
  return private_rom_diff_view_ ? private_rom_diff_view_->history : nullptr;
}

absl::Status EditorManager::OpenSavedFileChanges() {
  auto* session = session_coordinator_
                      ? session_coordinator_->GetActiveRomSession()
                      : nullptr;
  if (!session || !session->rom.is_loaded() || session->rom.filename().empty())
    return absl::FailedPreconditionError("Open the project ROM first.");
  Rom disk;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&disk, session->rom.filename()));
  const std::string disk_sha256 = ComputeRomFileBytesSha256(disk);
  if (const auto page = SavedFileChangesPage();
      page && page->rooms && page->disk_sha256 == disk_sha256) {
    // The same file again: the choices made so far still stand.
    private_rom_diff_view_->shown = true;
    private_rom_diff_view_->focus = true;
    ShowTheirRooms(tr("Saved file"), *page);
    return absl::OkStatus();
  }
  auto view = std::make_shared<PrivateRomDiffView>();
  view->has_bytes = false;
  view->has_maps = false;
  view->page = PrivateRomDiffView::Page::kRooms;
  view->title = tr("Changes in the saved file");
  view->session_id = session->session_id();
  view->rom_file = session->rom.filename();
  view->project_file = current_project_.filepath;
  view->bring_in.disk_path = view->rom_file;
  view->bring_in.disk_sha256 = disk_sha256;
  // The open image is the common start only while it still is what was read
  // from or last written to the file.
  const bool common =
      session->rom_baseline && session->rom_baseline->backing_sha256 ==
                                   ComputeRomFileBytesSha256(session->rom);
  ClosePrivateRomDiff();
  LoadBringInRooms(common ? &session->rom.vector() : nullptr, disk.vector(),
                   tr("Saved file"), view->bring_in);
  private_rom_diff_view_ = std::move(view);
  return absl::OkStatus();
}

std::shared_ptr<BringInPage> EditorManager::SavedFileChangesPage() const {
  const auto& view = private_rom_diff_view_;
  const auto* current = GetCurrentRom();
  if (!view || view->bring_in.disk_sha256.empty() || !current ||
      GetCurrentSessionId() != view->session_id ||
      current_project_.filepath != view->project_file ||
      current->filename() != view->rom_file) {
    return nullptr;
  }
  return {view, &view->bring_in};
}

void EditorManager::ClosePrivateRomDiff() {
  if (!private_rom_diff_view_)
    return;
  EndBringIn(private_rom_diff_view_->session_id);
  private_rom_diff_view_.reset();
}

void EditorManager::CloseSavedFileChanges() {
  if (private_rom_diff_view_ &&
      !private_rom_diff_view_->bring_in.disk_sha256.empty()) {
    ClosePrivateRomDiff();
  }
}

void EditorManager::DrawPrivateRomDiffForReview() {
  auto view = private_rom_diff_view_;
  if (!view || !view->shown)
    return;
  if (view->focus) {
    // Lower right, clear of the canvas and of the inbox entry that opened it.
    const auto* viewport = ImGui::GetMainViewport();
    const float margin = gui::ScaledPx(12.0f);
    const ImVec2 size(
        std::min(gui::ScaledPx(530.0f), viewport->WorkSize.x - 2 * margin),
        std::min(gui::ScaledPx(520.0f), viewport->WorkSize.y - 2 * margin));
    ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - margin,
               viewport->WorkPos.y + viewport->WorkSize.y - margin),
        ImGuiCond_FirstUseEver, ImVec2(1.0f, 1.0f));
    ImGui::SetNextWindowFocus();
    view->focus = false;
  }
  bool open = true;
  const auto window =
      absl::StrFormat("%s###PrivateRomComparison",
                      view->history ? tr("History") : tr("Bring in changes"));
  if (ImGui::Begin(window.c_str(), &open)) {
    ImGui::TextUnformatted(view->title.c_str());
    const auto owns_view = [this, &view]() {
      const auto* current = GetCurrentRom();
      return current && GetCurrentSessionId() == view->session_id &&
             current_project_.filepath == view->project_file &&
             current->filename() == view->rom_file;
    };
    const bool same_session = owns_view();
    // The tabs only pick a page. Each page is drawn after the bar, so its
    // controls keep the window's own IDs.
    if (view->has_maps && ImGui::BeginTabBar("##bring_in_pages")) {
      const auto tab = [&view](const char* label,
                               PrivateRomDiffView::Page page) {
        const bool pick = view->pick_page && view->page == page;
        if (ImGui::BeginTabItem(label, nullptr,
                                pick ? ImGuiTabItemFlags_SetSelected : 0)) {
          if (!view->pick_page)
            view->page = page;
          ImGui::EndTabItem();
        }
      };
      tab(tr("Rooms"), PrivateRomDiffView::Page::kRooms);
      tab(tr("Maps"), PrivateRomDiffView::Page::kMaps);
      if (view->has_pictures)
        tab(tr("Pictures"), PrivateRomDiffView::Page::kPictures);
      if (view->has_bytes)
        tab(tr("ROM bytes"), PrivateRomDiffView::Page::kBytes);
      view->pick_page = false;
      ImGui::EndTabBar();
    }
    if (view->page != PrivateRomDiffView::Page::kBytes) {
      auto& changes = view->bring_in;
      if (view->history) {
        // One copy per frame keeps the editor usable while it reads.
        if (same_session && !view->history->reading &&
            !view->history->Resting()) {
          view->history->reading = true;
          QueueDeferredAction([this, view]() {
            if (private_rom_diff_view_ == view)
              ReadItemHistory(*view->history);
          });
        }
        DrawItemHistory(*view->history, same_session);
      } else if (view->page == PrivateRomDiffView::Page::kRooms) {
        DrawBringInRooms(changes, same_session);
      } else if (view->page == PrivateRomDiffView::Page::kPictures) {
        if (same_session)
          view->pictures.Draw(view->diff.baseline, view->diff.candidate,
                              &current_project_);
        else
          ImGui::TextWrapped("%s",
                             tr("Return to the project this was opened from."));
      } else if (changes.maps || !changes.maps_unavailable.empty()) {
        DrawBringInMaps(changes, same_session);
      } else if (!same_session) {
        ImGui::TextWrapped("%s",
                           tr("Return to the project this was opened from."));
      } else {
        ImGui::TextDisabled("%s", tr("Reading maps..."));
        if (!view->reading_maps) {
          view->reading_maps = true;
          QueueDeferredAction([this, view]() {
            if (private_rom_diff_view_ != view)
              return;
            // Another project may have come to the front since this frame.
            if (GetCurrentSessionId() != view->session_id) {
              view->reading_maps = false;
              return;
            }
            LoadBringInMaps(&view->diff.baseline, view->diff.candidate,
                            view->bring_in);
          });
        }
      }
      ImGui::End();
      if (!open) {
        if (view->bring_in.rooms && !view->bring_in.disk_sha256.empty()) {
          view->shown = false;
          EndBringIn(view->session_id);
        } else {
          ClosePrivateRomDiff();
        }
      }
      return;
    }
    if (ImGui::CollapsingHeader("ROM files")) {
      ImGui::TextWrapped("Baseline  %s",
                         view->diff.baseline_path.string().c_str());
      ImGui::TextWrapped("Current  %s", view->rom_file.c_str());
      ImGui::TextWrapped("Private  %s",
                         view->diff.candidate_path.string().c_str());
      ImGui::TextWrapped(
          "Offsets use loaded ROM bytes. The merged copy keeps the current "
          "ROM's copier header.");
    }
    if (!same_session)
      ImGui::TextWrapped(
          "Return to the original session to export this comparison.");
    if (view->diff.ranges.empty()) {
      ImGui::TextUnformatted("The private ROM matches the baseline.");
    } else {
      const char* labels[] = {"All changes", "Applicable", "Already in current",
                              "Conflict"};
      ImGui::SetNextItemWidth(gui::ScaledPx(155));
      if (ImGui::Combo("##filter", &view->filter, labels, 4))
        view->Filter();
      ImGui::SameLine();
      if (ImGui::SmallButton("Select applicable")) {
        view->selected_count = 0;
        for (size_t i = 0; i < view->selected.size(); ++i) {
          view->selected[i] = view->diff.ranges[i].state == State::kApplicable;
          view->selected_count += view->selected[i];
        }
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("Clear")) {
        std::fill(view->selected.begin(), view->selected.end(), 0);
        view->selected_count = 0;
      }
      view->DrawRanges();
      view->DrawBytes();
      {
        gui::DisabledScope disable_save(!same_session || !view->selected_count);
        if (ImGui::Button("Save merged copy…")) {
          const char* ext = view->diff.current_header.empty() ? "sfc" : "smc";
          const auto ready = CheckComparisonSource(*this);
          std::string path;
          if (ready.ok()) {
            path = util::FileDialogWrapper::ShowSaveFileDialog("merged", ext);
          } else {
            view->status = std::string(ready.message());
          }
          if (!path.empty()) {
            view->exported.clear();
            std::vector<size_t> indices;
            for (size_t i = 0; i < view->selected.size(); ++i)
              if (view->selected[i])
                indices.push_back(i);
            auto status = owns_view() ? CheckComparisonSource(*this)
                                      : absl::FailedPreconditionError(
                                            "Return to the original session to "
                                            "export this comparison.");
            if (status.ok()) {
              const auto* current = GetCurrentRom();
              status = rom::ExportPrivateRomMerge(
                  view->diff, indices, current->vector(),
                  current->copier_header(), path, &view->exported_sha256);
            }
            view->status =
                status.ok() ? "Saved " + path : std::string(status.message());
            if (status.ok())
              view->exported = path;
          }
        }
      }
      ImGui::SameLine();
      ImGui::Text("%zu selected", view->selected_count);
    }
    using Playtest = PrivateRomDiffView::Playtest;
    const auto play = [&](Playtest target) -> absl::Status {
      if (emulator_.is_audio_focus_mode()) {
        return absl::FailedPreconditionError(
            "Stop the music preview before starting a playtest.");
      }
      Rom copy;
      const auto* bytes = &view->diff.candidate;
      if (target == Playtest::kMerged) {
        RETURN_IF_ERROR(rom_file_manager_.LoadRom(&copy, view->exported));
        if (ComputeRomFileBytesSha256(copy) != view->exported_sha256) {
          return absl::FailedPreconditionError(
              "This copy changed after export. Save a new merged copy to "
              "playtest.");
        }
        bytes = &copy.vector();
      }
      RETURN_IF_ERROR(emulator_.ReloadRuntimeRom(*bytes));
      if (ui_coordinator_)
        ui_coordinator_->SetEmulatorVisible(true);
      return absl::OkStatus();
    };
    auto start = Playtest::kNone;
    if (ImGui::Button("Playtest private ROM"))
      start = Playtest::kPrivate;
    if (!view->exported.empty()) {
      ImGui::SameLine();
      if (ImGui::Button("Playtest merged copy"))
        start = Playtest::kMerged;
    }
    if (start != Playtest::kNone && emulator_.IsEmulatorReady()) {
      view->pending_playtest = start;
      start = Playtest::kNone;
      ImGui::OpenPopup("Replace current playtest?");
    }
    if (ImGui::BeginPopupModal("Replace current playtest?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
      if (view->pending_playtest == Playtest::kNone) {
        // A different proposal opened while this confirmation was pending.
        ImGui::CloseCurrentPopup();
      } else {
        ImGui::TextWrapped(
            "Restart the Yaze emulator with %s?",
            view->pending_playtest == Playtest::kPrivate
                ? view->diff.candidate_path.filename().string().c_str()
                : std::filesystem::path(view->exported)
                      .filename()
                      .string()
                      .c_str());
        if (ImGui::Button("Restart playtest")) {
          start = view->pending_playtest;
          view->pending_playtest = Playtest::kNone;
          ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
          view->pending_playtest = Playtest::kNone;
          ImGui::CloseCurrentPopup();
        }
      }
      ImGui::EndPopup();
    }
    if (start != Playtest::kNone) {
      const auto status = play(start);
      const auto& path = start == Playtest::kMerged
                             ? view->exported
                             : view->diff.candidate_path.string();
      view->status =
          status.ok() ? "Playing " + path : std::string(status.message());
    }
    if (!view->status.empty())
      ImGui::TextWrapped("%s", view->status.c_str());
    if (!view->exported.empty() && ImGui::Button("Open merged copy")) {
      const auto status = LoadRomFromPath(view->exported);
      if (!status.ok())
        view->status = std::string(status.message());
      else
        open = false;
    }
  }
  ImGui::End();
  if (!open)
    ClosePrivateRomDiff();
}
}  // namespace yaze::editor
