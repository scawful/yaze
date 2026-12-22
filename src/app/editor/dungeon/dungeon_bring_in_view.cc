#include "app/editor/dungeon/dungeon_bring_in_view.h"

#include <algorithm>
#include <array>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_bring_in.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {

constexpr double kRefreshSeconds = 0.5;

struct StateText {
  const char* icon;
  const char* label;
  const char* help;
  ImVec4 color;
};

StateText Describe(BringInRoomState state) {
  switch (state) {
    case BringInRoomState::kReady:
      return {ICON_MD_CALL_MERGE, tr("Ready"),
              tr("Nothing of yours is in the way."), gui::GetInfoColor()};
    case BringInRoomState::kConflict:
      return {ICON_MD_WARNING, tr("Choose"),
              tr("You both changed the same part. Pick Mine or Theirs below."),
              gui::GetWarningColor()};
    case BringInRoomState::kBroughtIn:
      return {ICON_MD_CHECK, tr("In"), tr("Your room has these changes."),
              gui::GetSuccessColor()};
    case BringInRoomState::kKeptMine:
      return {ICON_MD_PERSON, tr("Kept mine"),
              tr("You turned these changes down."), gui::GetDisabledColor()};
    case BringInRoomState::kUnsupported:
      return {ICON_MD_BLOCK, tr("Can't bring in"), "", gui::GetDisabledColor()};
  }
  return {};
}

void Tooltip(const std::string& text) {
  if (!text.empty() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled |
                           ImGuiHoveredFlags_DelayShort)) {
    ImGui::SetTooltip("%s", text.c_str());
  }
}

std::string ChangedParts(const BringInRoom& room) {
  std::string text;
  for (size_t i = 0; i < kDungeonRoomPartCount; ++i) {
    const auto part = static_cast<DungeonRoomPart>(i);
    const auto state = room.status.at(part);
    if (state == RoomPartState::kSame || state == RoomPartState::kMine)
      continue;
    if (!text.empty())
      text += ", ";
    text += DungeonRoomPartName(part);
  }
  return text;
}

int PartRows(const BringInRoom* room) {
  if (!room || !room->theirs || !room->mine)
    return 0;
  return static_cast<int>(std::count_if(
      room->status.parts.begin(), room->status.parts.end(),
      [](RoomPartState state) {
        return state != RoomPartState::kSame && state != RoomPartState::kMine;
      }));
}

}  // namespace

void DungeonBringInView::Draw(DungeonBringIn& changes, const Host& host) {
  if (host.editor && ImGui::GetTime() >= next_refresh_) {
    changes.Refresh(*host.editor);
    next_refresh_ = ImGui::GetTime() + kRefreshSeconds;
  }
  if (changes.rooms().empty()) {
    gui::EmptyStateOptions empty;
    empty.icon = ICON_MD_CHECK;
    empty.title = tr("No room changes");
    empty.detail = tr("Every room in that copy matches yours.");
    empty.compact = true;
    gui::DrawEmptyState(empty);
    return;
  }
  if (!changes.Find(selected_room_))
    selected_room_ = -1;

  DrawActions(changes, host);
  const auto* selected = changes.Find(selected_room_);
  const float row = ImGui::GetFrameHeightWithSpacing();
  const float detail =
      selected ? row * static_cast<float>(1 + PartRows(selected)) + row : row;
  const float height =
      std::max(row * 4.0f, ImGui::GetContentRegionAvail().y - detail);
  DrawRooms(changes, host, height);
  DrawParts(changes, host);
}

void DungeonBringInView::DrawActions(DungeonBringIn& changes,
                                     const Host& host) {
  const int ready = changes.Count(BringInRoomState::kReady);
  const int conflicts = changes.Count(BringInRoomState::kConflict);
  {
    gui::DisabledScope disabled(!host.editor || ready == 0);
    const auto label =
        absl::StrFormat("%s %s (%d)###BringInReady", ICON_MD_CALL_MERGE,
                        tr("Bring in ready"), ready);
    if (gui::PrimaryButton(label.c_str())) {
      const auto result = changes.BringInAll(*host.editor);
      failed_ = !result.status.ok();
      message_ = absl::StrFormat("%s: %d. %s", tr("Rooms brought in"),
                                 result.brought_in,
                                 tr("Undo takes them back one at a time."));
      if (failed_)
        message_ += " " + std::string(result.status.message());
    }
  }
  Tooltip(!host.editor ? tr("Return to the project this was opened from.")
          : ready == 0
              ? tr("Nothing is ready. Rooms marked Choose need a pick first.")
              : tr("Adds every room marked Ready to your open project. Your "
                   "other edits stay. Nothing is saved until File > Save."));
  if (conflicts > 0) {
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    gui::ColoredText(
        absl::StrFormat("%d %s", conflicts, tr("to choose")).c_str(),
        gui::GetWarningColor());
  }
  if (!changes.has_base()) {
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", tr("No common start"));
    Tooltip(
        tr("Yaze does not have the version both copies started from, so it "
           "asks about every difference."));
  }
}

void DungeonBringInView::DrawRooms(const DungeonBringIn& changes,
                                   const Host& host, float height) {
  constexpr ImGuiTableFlags kFlags =
      ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable;
  if (!ImGui::BeginTable("##bring_in_rooms", 3, kFlags, ImVec2(0, height)))
    return;
  ImGui::TableSetupColumn(tr("Room"), ImGuiTableColumnFlags_WidthStretch, 3);
  ImGui::TableSetupColumn(tr("Changed"), ImGuiTableColumnFlags_WidthStretch, 3);
  ImGui::TableSetupColumn(tr("Status"), ImGuiTableColumnFlags_WidthFixed,
                          gui::ScaledPx(120.0f));
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableHeadersRow();
  ImGuiListClipper clip;
  clip.Begin(static_cast<int>(changes.rooms().size()));
  while (clip.Step()) {
    for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
      const auto& room = changes.rooms()[i];
      gui::IdScope id(room.room_id);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      const auto name = absl::StrFormat(
          "$%03X %s###room", room.room_id,
          host.room_name ? host.room_name(room.room_id) : std::string());
      if (ImGui::Selectable(name.c_str(), selected_room_ == room.room_id,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        selected_room_ = room.room_id;
        if (host.editor && host.show_room && room.mine)
          host.show_room(room.room_id);
      }
      ImGui::TableNextColumn();
      const auto parts = ChangedParts(room);
      ImGui::TextUnformatted(parts.c_str());
      ImGui::TableNextColumn();
      const auto text = Describe(room.state());
      gui::ColoredText(absl::StrFormat("%s %s", text.icon, text.label).c_str(),
                       text.color);
      Tooltip(room.reason.empty() ? text.help : room.reason);
    }
  }
  ImGui::EndTable();
}

void DungeonBringInView::BringIn(DungeonBringIn& changes, const Host& host,
                                 int room_id) {
  const auto status = changes.BringIn(*host.editor, room_id);
  failed_ = !status.ok();
  message_ = failed_ ? std::string(status.message())
                     : absl::StrFormat("$%03X: %s", room_id,
                                       tr("Brought in. Undo takes it back."));
}

void DungeonBringInView::DrawParts(DungeonBringIn& changes, const Host& host) {
  const auto* room = changes.Find(selected_room_);
  if (!room) {
    if (message_.empty()) {
      ImGui::TextDisabled("%s", tr("Select a room to compare it."));
      return;
    }
  } else if (!room->theirs || !room->mine) {
    ImGui::TextWrapped("%s", room->reason.c_str());
  } else if (ImGui::BeginTable("##bring_in_parts", 3,
                               ImGuiTableFlags_SizingFixedFit)) {
    ImGui::TableSetupColumn("part");
    ImGui::TableSetupColumn("choice");
    ImGui::TableSetupColumn("change", ImGuiTableColumnFlags_WidthStretch);
    for (size_t i = 0; i < kDungeonRoomPartCount; ++i) {
      const auto part = static_cast<DungeonRoomPart>(i);
      const auto state = room->status.at(part);
      if (state == RoomPartState::kSame || state == RoomPartState::kMine)
        continue;
      gui::IdScope id(static_cast<int>(i));
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(DungeonRoomPartName(part));
      ImGui::TableNextColumn();
      if (state == RoomPartState::kBroughtIn) {
        ImGui::AlignTextToFramePadding();
        gui::ColoredText(ICON_MD_CHECK, gui::GetSuccessColor());
        Tooltip(tr("Yours already matches."));
        ImGui::TableNextColumn();
        continue;
      }
      const bool blocked = room->blocked[i];
      const auto choice = room->choices[i];
      const bool theirs = !blocked && (choice == RoomPartChoice::kTheirs ||
                                       (choice == RoomPartChoice::kDefault &&
                                        state == RoomPartState::kTheirs));
      const bool mine = blocked || choice == RoomPartChoice::kMine;
      {
        gui::DisabledScope disabled(blocked || !host.editor);
        if (gui::ToggleButton(tr("Mine"), mine))
          changes.Choose(room->room_id, part, RoomPartChoice::kMine);
        Tooltip(blocked ? room->reason : tr("Keep this part as you have it."));
        ImGui::SameLine();
        if (gui::ToggleButton(tr("Theirs"), theirs))
          changes.Choose(room->room_id, part, RoomPartChoice::kTheirs);
        Tooltip(blocked ? room->reason : tr("Use their version of this part."));
      }
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      if (state == RoomPartState::kConflict) {
        gui::ColoredText(ICON_MD_WARNING, gui::GetWarningColor());
        Tooltip(changes.has_base() ? tr("You both changed this.")
                                   : tr("The two copies differ here."));
        ImGui::SameLine();
      }
      const auto change =
          DescribeDungeonRoomPartChange(part, *room->mine, *room->theirs);
      ImGui::TextUnformatted(change.c_str());
      Tooltip(tr("Yours -> theirs"));
    }
    ImGui::EndTable();
  }

  if (room && room->theirs && room->mine) {
    const auto state = room->state();
    gui::DisabledScope disabled(!host.editor ||
                                state != BringInRoomState::kReady);
    if (ImGui::Button(tr("Bring in this room")))
      BringIn(changes, host, room->room_id);
    Tooltip(state == BringInRoomState::kConflict
                ? tr("Pick Mine or Theirs for each marked part first.")
                : Describe(state).help);
    ImGui::SameLine();
  }
  if (!message_.empty()) {
    ImGui::AlignTextToFramePadding();
    gui::StyleColorGuard color(
        ImGuiCol_Text, failed_ ? gui::GetErrorColor()
                               : ImGui::GetStyleColorVec4(ImGuiCol_Text));
    ImGui::TextWrapped("%s", message_.c_str());
  } else {
    ImGui::NewLine();
  }
}

}  // namespace yaze::editor
