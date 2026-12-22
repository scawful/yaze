#include "app/editor/graphics/gfx_group_editor.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/graphics_sheet_labels.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/macro.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::editor {
namespace {

class GraphicsSheetAssignmentAction final : public UndoAction {
 public:
  using Apply = std::function<absl::Status(uint8_t, uint8_t)>;
  GraphicsSheetAssignmentAction(const char* kind, int group, int slot,
                                uint8_t before, uint8_t after, Apply apply)
      : description_(absl::StrFormat("%s graphics group %02X slot %d", kind,
                                     group, slot)),
        before_(before),
        after_(after),
        apply_(std::move(apply)) {}
  absl::Status Undo() override { return apply_(after_, before_); }
  absl::Status Redo() override { return apply_(before_, after_); }
  std::string Description() const override { return description_; }
  size_t MemoryUsage() const override { return sizeof(*this); }

 private:
  std::string description_;
  uint8_t before_;
  uint8_t after_;
  Apply apply_;
};

void DrawIds(const char* label, const std::vector<int>& ids, int digits) {
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextWrapped("%s (%zu)", label, ids.size());
  }
  std::string text;
  for (const int id : ids) {
    if (!text.empty())
      text += ", ";
    text += absl::StrFormat("$%0*X", digits, id);
  }
  gui::ScopedTabularFont tabular_font;
  ImGui::TextWrapped("%s", text.empty() ? "None" : text.c_str());
}

}  // namespace

GfxGroupEditor::~GfxGroupEditor() {
  ResetSheetPicker();
  for (auto& preview : blockset_previews_)
    gfx::Arena::Get().RetireBitmap(preview);
  for (auto& preview : roomset_previews_)
    gfx::Arena::Get().RetireBitmap(preview);
  for (auto& preview : spriteset_previews_)
    gfx::Arena::Get().RetireBitmap(preview);
  for (auto& preview : actor_previews_)
    gfx::Arena::Get().RetireBitmap(preview);
}

void GfxGroupEditor::ResetSheetPicker() {
  show_sheet_picker_ = false;
  replacement_search_[0] = '\0';
  pending_sheet_ = -1;
  picker_group_ = -1;
  for (auto& [id, preview] : picker_previews_)
    gfx::Arena::Get().RetireBitmap(preview);
  picker_previews_.clear();
  assignment_error_.clear();
}

void GfxGroupEditor::SetRom(Rom* rom) {
  if (rom_ != rom) {
    ++assignment_session_->generation;
    ResetSheetPicker();
    usage_areas_.reset();
    usage_rooms_.reset();
    current_palette_ = nullptr;
    baseline_captured_ = false;
    open_reset_confirm_modal_ = false;
    pending_reset_group_ = -1;
  }
  rom_ = rom;
  assignment_session_->rom = rom;
}

void GfxGroupEditor::SetGameData(zelda3::GameData* data) {
  // EditorSet rebinds after ROM replacement/load, including in-place reloads
  // and rollback where both pointer addresses are unchanged. Every binding
  // notification starts a new assignment generation.
  ++assignment_session_->generation;
  ResetSheetPicker();
  usage_areas_.reset();
  usage_rooms_.reset();
  requirements_path_.clear();
  source_root_.clear();
  build_assignments_ = {};
  actor_catalog_.reset();
  scene_index_ = 0;
  current_palette_ = nullptr;
  baseline_captured_ = false;
  open_reset_confirm_modal_ = false;
  pending_reset_group_ = -1;
  game_data_ = data;
  assignment_session_->data = data;
}

void GfxGroupEditor::DetachRuntimeContext() {
  SetRom(nullptr);
  SetGameData(nullptr);
  undo_ = nullptr;
  main_usage_ = {};
  roomset_usage_ = {};
  sprite_usage_ = {};
  last_assignments_ = {};
  workspace_ = nullptr;
}

absl::Status GfxGroupEditor::EditMainGraphicsSheet(int group, int slot,
                                                   int sheet) {
  return EditGraphicsSheet(GroupKind::kMain, group, slot, sheet);
}

absl::Status GfxGroupEditor::EditRoomsetGraphicsSheet(int group, int entry,
                                                      int sheet) {
  return EditGraphicsSheet(GroupKind::kRoomset, group, entry, sheet);
}

absl::Status GfxGroupEditor::EditSpritesetGraphicsSheet(int group, int slot,
                                                        int sheet) {
  return EditGraphicsSheet(GroupKind::kSpriteset, group, slot, sheet);
}

void GfxGroupEditor::EnsureBaselineCaptured() {
  if (baseline_captured_ || !game_data_ || !game_data_->gfx_groups_loaded) {
    return;
  }
  baseline_main_blocksets_ = game_data_->main_blockset_ids;
  baseline_room_blocksets_ = game_data_->room_blockset_ids;
  baseline_spritesets_ = game_data_->spriteset_ids;
  baseline_captured_ = true;
}

uint8_t GfxGroupEditor::BaselineEntry(GroupKind kind, int group,
                                      int slot) const {
  if (!baseline_captured_) {
    return 0;
  }
  switch (kind) {
    case GroupKind::kMain:
      if (group >= 0 &&
          group < static_cast<int>(baseline_main_blocksets_.size()) &&
          slot >= 0 && slot < 8) {
        return baseline_main_blocksets_[group][slot];
      }
      break;
    case GroupKind::kRoomset:
      if (group >= 0 &&
          group < static_cast<int>(baseline_room_blocksets_.size()) &&
          slot >= 0 && slot < 4) {
        return baseline_room_blocksets_[group][slot];
      }
      break;
    case GroupKind::kSpriteset:
      if (group >= 0 && group < static_cast<int>(baseline_spritesets_.size()) &&
          slot >= 0 && slot < 4) {
        return baseline_spritesets_[group][slot];
      }
      break;
  }
  return 0;
}

bool GfxGroupEditor::IsSlotModified(GroupKind kind, int group, int slot) const {
  if (!baseline_captured_ || !game_data_ || !game_data_->gfx_groups_loaded) {
    return false;
  }
  switch (kind) {
    case GroupKind::kMain:
      if (group < 0 ||
          group >= static_cast<int>(game_data_->main_blockset_ids.size()) ||
          slot < 0 || slot >= 8) {
        return false;
      }
      return game_data_->main_blockset_ids[group][slot] !=
             baseline_main_blocksets_[group][slot];
    case GroupKind::kRoomset:
      if (group < 0 ||
          group >= static_cast<int>(game_data_->room_blockset_ids.size()) ||
          slot < 0 || slot >= 4) {
        return false;
      }
      return game_data_->room_blockset_ids[group][slot] !=
             baseline_room_blocksets_[group][slot];
    case GroupKind::kSpriteset:
      if (group < 0 ||
          group >= static_cast<int>(game_data_->spriteset_ids.size()) ||
          slot < 0 || slot >= 4) {
        return false;
      }
      return game_data_->spriteset_ids[group][slot] !=
             baseline_spritesets_[group][slot];
  }
  return false;
}

bool GfxGroupEditor::IsMainSlotModified(int group, int slot) const {
  return IsSlotModified(GroupKind::kMain, group, slot);
}

bool GfxGroupEditor::IsRoomsetSlotModified(int group, int entry) const {
  return IsSlotModified(GroupKind::kRoomset, group, entry);
}

bool GfxGroupEditor::IsSpritesetSlotModified(int group, int slot) const {
  return IsSlotModified(GroupKind::kSpriteset, group, slot);
}

int GfxGroupEditor::ModifiedSlotCount(GroupKind kind, int group) const {
  const int slots = (kind == GroupKind::kMain) ? 8 : 4;
  int count = 0;
  for (int i = 0; i < slots; ++i) {
    if (IsSlotModified(kind, group, i)) {
      ++count;
    }
  }
  return count;
}

int GfxGroupEditor::ModifiedSlotCountForBlockset(int group) const {
  return ModifiedSlotCount(GroupKind::kMain, group);
}

int GfxGroupEditor::ModifiedSlotCountForRoomset(int group) const {
  return ModifiedSlotCount(GroupKind::kRoomset, group);
}

int GfxGroupEditor::ModifiedSlotCountForSpriteset(int group) const {
  return ModifiedSlotCount(GroupKind::kSpriteset, group);
}

absl::Status GfxGroupEditor::ResetGroupToBaseline(GroupKind kind, int group) {
  EnsureBaselineCaptured();
  if (!baseline_captured_ || !game_data_ || !game_data_->gfx_groups_loaded) {
    return absl::FailedPreconditionError("No baseline graphics group loaded");
  }
  const int slots = (kind == GroupKind::kMain) ? 8 : 4;
  for (int slot = 0; slot < slots; ++slot) {
    if (!IsSlotModified(kind, group, slot)) {
      continue;
    }
    const uint8_t target_raw = BaselineEntry(kind, group, slot);
    const int sheet_id = (kind == GroupKind::kSpriteset)
                             ? (115 + static_cast<int>(target_raw))
                             : static_cast<int>(target_raw);
    if (undo_ != nullptr && rom_ != nullptr && rom_->is_loaded()) {
      RETURN_IF_ERROR(EditGraphicsSheet(kind, group, slot, sheet_id));
    } else {
      switch (kind) {
        case GroupKind::kMain:
          game_data_->main_blockset_ids[group][slot] = target_raw;
          break;
        case GroupKind::kRoomset:
          game_data_->room_blockset_ids[group][slot] = target_raw;
          break;
        case GroupKind::kSpriteset:
          game_data_->spriteset_ids[group][slot] = target_raw;
          break;
      }
      if (rom_ != nullptr && rom_->is_loaded()) {
        rom_->set_dirty(true);
      }
      if (assignment_changed_ && kind != GroupKind::kSpriteset) {
        assignment_changed_(kind == GroupKind::kRoomset, group);
      }
    }
  }
  return absl::OkStatus();
}

absl::Status GfxGroupEditor::ResetBlocksetToBaseline(int group) {
  return ResetGroupToBaseline(GroupKind::kMain, group);
}

absl::Status GfxGroupEditor::ResetRoomsetToBaseline(int group) {
  return ResetGroupToBaseline(GroupKind::kRoomset, group);
}

absl::Status GfxGroupEditor::ResetSpritesetToBaseline(int group) {
  return ResetGroupToBaseline(GroupKind::kSpriteset, group);
}

void GfxGroupEditor::DrawResetGroupControls(GroupKind kind, int group) {
  EnsureBaselineCaptured();
  const int modified_slots = ModifiedSlotCount(kind, group);
  if (modified_slots > 0) {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_EDIT " Modified (%d slot%s)", modified_slots,
                       modified_slots == 1 ? "" : "s");
    ImGui::SameLine();
  }
  {
    gui::DisabledScope disabled(modified_slots == 0);
    if (ImGui::SmallButton(ICON_MD_RESTORE " Reset Group...##GfxResetGroup")) {
      pending_reset_kind_ = kind;
      pending_reset_group_ = group;
      open_reset_confirm_modal_ = true;
      ImGui::OpenPopup("Reset Graphics Group?###ConfirmResetGfxGroup");
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    if (modified_slots == 0) {
      ImGui::SetTooltip(
          "%s", tr("Disabled: all slots match the loaded ROM baseline."));
    } else {
      ImGui::SetTooltip(
          "%s", tr("Restore modified slots in this group back to the loaded "
                   "ROM baseline (confirmation required)."));
    }
  }
  DrawResetGroupConfirmModal();
}

void GfxGroupEditor::DrawResetGroupConfirmModal() {
  if (!ImGui::BeginPopupModal("Reset Graphics Group?###ConfirmResetGfxGroup",
                              &open_reset_confirm_modal_,
                              ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    open_reset_confirm_modal_ = false;
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  const GroupKind kind = pending_reset_kind_;
  const int group = pending_reset_group_;
  const char* kind_name =
      kind == GroupKind::kRoomset
          ? "Roomset"
          : (kind == GroupKind::kSpriteset ? "Spriteset" : "Blockset");
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_WARNING " Reset %s $%02X to ROM baseline?",
                       kind_name, group);
  }
  ImGui::TextWrapped("%s",
                     tr("The following modified slots will be reverted:"));
  ImGui::Separator();
  const int slots = (kind == GroupKind::kMain) ? 8 : 4;
  {
    gui::ScopedTabularFont tabular_font;
    for (int slot = 0; slot < slots; ++slot) {
      if (!IsSlotModified(kind, group, slot)) {
        continue;
      }
      const int display_slot = (kind == GroupKind::kRoomset) ? slot + 3 : slot;
      const uint8_t curr_raw =
          kind == GroupKind::kRoomset
              ? game_data_->room_blockset_ids[group][slot]
              : (kind == GroupKind::kSpriteset
                     ? game_data_->spriteset_ids[group][slot]
                     : game_data_->main_blockset_ids[group][slot]);
      const uint8_t base_raw = BaselineEntry(kind, group, slot);
      const auto fmt_entry = [&](uint8_t raw) -> std::string {
        if (kind == GroupKind::kRoomset && raw == 0) {
          return "Inherit ($00)";
        }
        if (kind == GroupKind::kSpriteset) {
          return absl::StrFormat("$%02X (sheet $%02X)", raw,
                                 115 + static_cast<int>(raw));
        }
        return absl::StrFormat("$%02X", raw);
      };
      ImGui::Text("Slot %d: %s  %s  %s", display_slot,
                  fmt_entry(curr_raw).c_str(), ICON_MD_ARROW_FORWARD,
                  fmt_entry(base_raw).c_str());
    }
  }
  ImGui::Separator();
  if (gui::DangerButton(ICON_MD_RESTORE " Reset Group##ConfirmResetBtn")) {
    const auto status = ResetGroupToBaseline(kind, group);
    assignment_error_ = status.ok() ? "" : std::string(status.message());
    open_reset_confirm_modal_ = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::SameLine();
  if (ImGui::Button("Cancel##CancelResetBtn")) {
    open_reset_confirm_modal_ = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

absl::Status GfxGroupEditor::EditGraphicsSheet(GroupKind kind, int group,
                                               int slot, int sheet) {
  if (!rom_ || !rom_->is_loaded() || !game_data_ ||
      !game_data_->gfx_groups_loaded || !undo_) {
    return absl::FailedPreconditionError("No editable graphics session");
  }
  EnsureBaselineCaptured();
  const bool roomset = kind == GroupKind::kRoomset;
  const bool spriteset = kind == GroupKind::kSpriteset;
  const int groups =
      roomset     ? static_cast<int>(game_data_->room_blockset_ids.size())
      : spriteset ? static_cast<int>(game_data_->spriteset_ids.size())
                  : static_cast<int>(game_data_->main_blockset_ids.size());
  if (group < 0 || group >= groups || slot < 0 ||
      slot >= (roomset || spriteset ? 4 : 8) || sheet < 0 ||
      sheet >= zelda3::GraphicsSheetStore::kSheetCount) {
    return absl::InvalidArgumentError(
        "Choose a valid graphics group, slot and sheet");
  }
  if (spriteset && build_assignments_.RawByte(group, slot)) {
    return absl::FailedPreconditionError("Build assigns this sprite slot");
  }
  if (spriteset && sheet < 115) {
    return absl::InvalidArgumentError(
        "Spriteset slots require sheet $73 (115) or higher");
  }
  if (!(roomset && sheet == 0) &&
      (!game_data_->sheet_store.HasSheet(sheet) ||
       zelda3::GetGfxSheetStorageKind(sheet) ==
           zelda3::GfxSheetStorageKind::kCompressed2bpp)) {
    return absl::InvalidArgumentError(
        "Group slots require a loaded 3bpp sheet");
  }
  const uint8_t before = roomset ? game_data_->room_blockset_ids[group][slot]
                         : spriteset
                             ? game_data_->spriteset_ids[group][slot]
                             : game_data_->main_blockset_ids[group][slot];
  const uint8_t after = static_cast<uint8_t>(spriteset ? (sheet - 115) : sheet);
  if (before == after)
    return absl::OkStatus();
  const std::weak_ptr<AssignmentSession> weak = assignment_session_;
  auto apply = [weak, generation = assignment_session_->generation, group, slot,
                kind](uint8_t expected, uint8_t value) -> absl::Status {
    const auto session = weak.lock();
    if (!session || session->generation != generation || !session->rom ||
        !session->rom->is_loaded() || !session->data ||
        !session->data->gfx_groups_loaded) {
      return absl::FailedPreconditionError(
          "Graphics assignment belongs to another session");
    }
    auto& assigned =
        kind == GroupKind::kRoomset
            ? session->data->room_blockset_ids[group][slot]
            : (kind == GroupKind::kSpriteset
                   ? session->data->spriteset_ids[group][slot]
                   : session->data->main_blockset_ids[group][slot]);
    if (assigned != expected) {
      return absl::FailedPreconditionError(
          "Graphics assignment changed elsewhere; Undo was not applied");
    }
    assigned = value;
    session->rom->set_dirty(true);
    if (session->changed && kind != GroupKind::kSpriteset) {
      session->changed(kind == GroupKind::kRoomset, group);
    }
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(apply(before, after));
  const char* kind_label =
      roomset ? "Roomset" : (spriteset ? "Spriteset" : "Main");
  undo_->Push(std::make_unique<GraphicsSheetAssignmentAction>(
      kind_label, group, roomset ? slot + 3 : slot, before, after,
      std::move(apply)));
  return absl::OkStatus();
}

void GfxGroupEditor::DrawMainUsage() {
  if (!main_usage_) {
    ImGui::TextDisabled("Main graphics usage unavailable.");
    return;
  }
  const auto usage = main_usage_(Ws().selected_blockset, selected_main_slot_);
  if (!usage.ok()) {
    ImGui::TextWrapped("Usage unavailable: %s",
                       std::string(usage.status().message()).c_str());
    return;
  }
  const auto room_count = usage->explicit_preview_rooms.size() +
                          usage->direct_default_rooms.size() +
                          usage->inferred_default_rooms.size() +
                          usage->fallback_rooms.size();
  ImGui::TextWrapped("Affects %zu room previews and %zu map screens",
                     room_count, usage->ow_areas.size());
  ImGui::TextWrapped(
      "Rooms use current/default entrance previews. This is not a census of "
      "all in-game entrance routes.");
  if (usage->slot7_bottom_half_only) {
    ImGui::TextWrapped(
        "Map slot 7: bottom half only. The animated top half has a separate "
        "source.");
  }
  if (usage->unscanned_rooms || usage->unscanned_ow_areas) {
    ImGui::TextWrapped("Incomplete scan: %d rooms / %d maps unavailable.",
                       usage->unscanned_rooms, usage->unscanned_ow_areas);
  }
  if (ImGui::TreeNode("Main assignment details")) {
    ImGui::TextWrapped(
        "%s", usage->uses_live_overworld
                  ? "Includes unsaved room and map selections."
                  : "Includes unsaved rooms; maps read from ROM until loaded.");
    if (ImGui::BeginChild("##MainUsage", ImVec2(0, 150),
                          ImGuiChildFlags_Borders)) {
      DrawIds("Explicit room previews", usage->explicit_preview_rooms, 3);
      DrawIds("Direct entrance defaults", usage->direct_default_rooms, 3);
      DrawIds("Inferred entrance defaults", usage->inferred_default_rooms, 3);
      DrawIds("Fallback previews", usage->fallback_rooms, 3);
      DrawIds("Room previews overridden in this slot", usage->overridden_rooms,
              3);
      DrawIds("Affected map screens", usage->ow_areas, 2);
      DrawIds("Overridden map slots", usage->overridden_ow_areas, 2);
      DrawIds("Maps using an independent table", usage->independent_ow_areas,
              2);
    }
    ImGui::EndChild();
    ImGui::TreePop();
  }
}

void GfxGroupEditor::DrawRoomsetUsage() {
  if (!roomset_usage_) {
    ImGui::TextDisabled("Roomset usage unavailable.");
    return;
  }
  const auto usage = roomset_usage_(Ws().selected_roomset);
  if (!usage.ok()) {
    ImGui::TextWrapped("Usage unavailable: %s",
                       std::string(usage.status().message()).c_str());
    return;
  }
  ImGui::TextWrapped("Shared by %zu rooms and %zu map screens",
                     usage->rooms.size(), usage->ow_areas.size());
  if (usage->unscanned_rooms || usage->unscanned_ow_areas) {
    ImGui::TextWrapped("Incomplete scan: %d rooms / %d maps unavailable.",
                       usage->unscanned_rooms, usage->unscanned_ow_areas);
  }
  if (ImGui::TreeNode("Roomset assignment details")) {
    ImGui::TextWrapped(
        "%s", usage->uses_live_overworld
                  ? "Includes unsaved room and map selections."
                  : "Includes unsaved rooms; maps read from ROM until loaded.");
    if (ImGui::BeginChild("##RoomsetUsage", ImVec2(0, 150),
                          ImGuiChildFlags_Borders)) {
      DrawIds("Rooms", usage->rooms, 3);
      DrawIds("Affected map screens", usage->ow_areas, 2);
      DrawIds("Maps using custom sheets", usage->overridden_ow_areas, 2);
      DrawIds("Maps using an independent table", usage->independent_ow_areas,
              2);
    }
    ImGui::EndChild();
    ImGui::TreePop();
  }
}

void GfxGroupEditor::DrawAssignmentControls(GroupKind kind) {
  const bool roomset = kind == GroupKind::kRoomset;
  const int group = roomset ? Ws().selected_roomset : Ws().selected_blockset;
  int& selected = roomset ? selected_roomset_entry_ : selected_main_slot_;
  if (picker_kind_ != kind || (picker_group_ != -1 && picker_group_ != group))
    ResetSheetPicker();
  picker_kind_ = kind;
  const auto* entries = roomset ? game_data_->room_blockset_ids[group].data()
                                : game_data_->main_blockset_ids[group].data();
  ImGui::TextWrapped("Drop a sheet on a slot or choose a replacement below.");
  for (int slot = 0; slot < (roomset ? 4 : 8); ++slot) {
    const int display_slot = roomset ? slot + 3 : slot;
    const bool slot_mod = IsSlotModified(kind, group, slot);
    const auto label =
        roomset && entries[slot] == 0
            ? absl::StrFormat("Slot %d / Inherit%s", display_slot,
                              slot_mod ? "  [Modified]" : "")
            : absl::StrFormat("Slot %d / Sheet $%02X%s", display_slot,
                              entries[slot], slot_mod ? "  [Modified]" : "");
    bool clicked = false;
    {
      gui::ScopedTabularFont tabular_font;
      clicked = ImGui::Selectable(label.c_str(), selected == slot);
    }
    if (clicked) {
      if (selected != slot)
        ResetSheetPicker();
      selected = slot;
    }
    gui::GfxSheetDragPayload drop{};
    if (gui::AcceptGfxSheetDrop(&drop) && game_data_ &&
        drop.owner == game_data_ && undo_ && game_data_->gfx_groups_loaded &&
        game_data_->sheet_store.HasSheet(drop.sheet_id) &&
        zelda3::GetGfxSheetStorageKind(drop.sheet_id) !=
            zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      selected = slot;
      show_sheet_picker_ = true;
      picker_group_ = group;
      picker_expected_sheet_ = entries[selected];
      pending_sheet_ = drop.sheet_id;
    }
    gui::AutoRegisterLastItem(
        "selectable",
        absl::StrFormat("%s slot %d", roomset ? "Roomset" : "Main",
                        display_slot));
  }
  if (roomset)
    DrawRoomsetUsage();
  else
    DrawMainUsage();
  const bool can_replace = undo_ != nullptr &&
                           (roomset ? static_cast<bool>(roomset_usage_)
                                    : static_cast<bool>(main_usage_)) &&
                           game_data_->gfx_groups_loaded;
  {
    gui::DisabledScope disabled(!can_replace);
    if (ImGui::Button("Choose replacement sheet")) {
      const bool open = !show_sheet_picker_;
      ResetSheetPicker();
      show_sheet_picker_ = open;
      picker_group_ = group;
      picker_expected_sheet_ = entries[selected];
    }
    gui::AutoRegisterLastItem("button", "Choose replacement sheet");
  }
  if (!can_replace &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    const char* reason =
        !game_data_->gfx_groups_loaded
            ? "Disabled: graphics group tables are not loaded."
            : (undo_ == nullptr
                   ? "Disabled: undo manager unavailable for group edits."
                   : "Disabled: group usage checker is unavailable in this "
                     "view.");
    ImGui::SetTooltip("%s", reason);
  }
  if (show_sheet_picker_)
    DrawSheetPicker();
  if (!assignment_error_.empty())
    ImGui::TextWrapped("%s", assignment_error_.c_str());
}

std::string GfxGroupEditor::SheetName(int id) const {
  if (const auto* project =
          Ws().project_provider ? Ws().project_provider() : nullptr) {
    auto name = core::GetGraphicsSheetLabel(*project, id);
    if (!name.empty())
      return name;
  }
  if (rom_ && rom_->resource_label()) {
    return core::GetGraphicsSheetLabel(*rom_->resource_label(), id);
  }
  return {};
}

bool GfxGroupEditor::MatchesSheet(int id, const std::string& filter) const {
  return filter.empty() ||
         absl::StrFormat("%02x", id).find(filter) != std::string::npos ||
         absl::AsciiStrToLower(SheetName(id)).find(filter) != std::string::npos;
}

void GfxGroupEditor::DrawSheetPicker() {
  const bool roomset = picker_kind_ == GroupKind::kRoomset;
  const int selected = roomset ? selected_roomset_entry_ : selected_main_slot_;
  ImGui::TextWrapped("Preview uses the selected palette or slot default.");
  if (roomset) {
    ImGui::TextWrapped(
        "Inherit uses each room or map's main group. Its appearance can differ "
        "between areas.");
    if (ImGui::Selectable("Inherit from main group (00)", pending_sheet_ == 0))
      pending_sheet_ = 0;
    gui::AutoRegisterLastItem("selectable", "Inherit from main group");
  } else {
    ImGui::TextWrapped("Sheet 00 is a physical sheet, not inheritance.");
  }
  if (pending_sheet_ >= 0) {
    const char* apply_label =
        roomset ? "Apply to shared roomset" : "Apply to shared main group";
    if (ImGui::Button(apply_label)) {
      const auto current =
          roomset ? game_data_->room_blockset_ids[picker_group_][selected]
                  : game_data_->main_blockset_ids[picker_group_][selected];
      if (current != picker_expected_sheet_) {
        assignment_error_ =
            "Assignment changed while choosing. Reopen the picker.";
      } else {
        const auto status = EditGraphicsSheet(picker_kind_, picker_group_,
                                              selected, pending_sheet_);
        assignment_error_ = status.ok() ? "" : std::string(status.message());
        if (status.ok())
          show_sheet_picker_ = false;
      }
    }
    gui::AutoRegisterLastItem("button", apply_label);
    if (roomset && pending_sheet_ == 0) {
      ImGui::TextUnformatted("Selected: Inherit");
    } else {
      gui::ScopedTabularFont tabular_font;
      ImGui::TextWrapped("Selected $%02X  %s", pending_sheet_,
                         SheetName(pending_sheet_).c_str());
    }
  }
  gui::SearchBox("##ReplacementFilter", replacement_search_,
                 sizeof(replacement_search_), "Sheet number or name",
                 ImGui::GetContentRegionAvail().x);
  auto filter = absl::AsciiStrToLower(replacement_search_);
  if (filter.starts_with("0x"))
    filter.erase(0, 2);
  else if (filter.starts_with("$"))
    filter.erase(0, 1);
  if (ImGui::BeginChild("##SheetPicker", ImVec2(0, 220),
                        ImGuiChildFlags_Borders)) {
    std::vector<int> candidates;
    for (int id = roomset ? 1 : 0; id < zelda3::GraphicsSheetStore::kSheetCount;
         ++id) {
      if (game_data_->sheet_store.HasSheet(id) &&
          zelda3::GetGfxSheetStorageKind(id) !=
              zelda3::GfxSheetStorageKind::kCompressed2bpp &&
          MatchesSheet(id, filter))
        candidates.push_back(id);
    }
    if (candidates.empty())
      ImGui::TextDisabled("No matching sheets");
    ImGuiListClipper clipper;
    const float image_y = ImGui::GetTextLineHeight() + 2.f;
    const float row_height = image_y + 30.f;
    clipper.Begin(static_cast<int>(candidates.size()),
                  row_height + ImGui::GetStyle().ItemSpacing.y);
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const int id = candidates[row];
        const int preview_slot = roomset ? selected + 3 : selected;
        auto* preview =
            PrepareSheetPreview(id,
                                roomset ? gfx::RoleForRoomsetSlot(selected)
                                        : gfx::RoleForBlocksetSlot(selected),
                                picker_previews_[id], preview_slot);
        const auto position = ImGui::GetCursorScreenPos();
        const auto name = SheetName(id);
        const auto label = absl::StrFormat("$%02X  %s###replacement", id, name);
        gui::IdScope sheet_scope(id);
        bool clicked = false;
        {
          gui::ScopedTabularFont tabular_font;
          clicked = ImGui::Selectable(label.c_str(), pending_sheet_ == id, 0,
                                      ImVec2(0, row_height));
        }
        if (!name.empty() && ImGui::IsItemHovered())
          ImGui::SetTooltip("%s", name.c_str());
        if (clicked)
          pending_sheet_ = id;
        gui::AutoRegisterLastItem(
            "selectable",
            absl::StrFormat("%s sheet %02X", roomset ? "Roomset" : "Main", id));
        if (preview && preview->texture()) {
          ImGui::GetWindowDrawList()->AddImage(
              (ImTextureID)preview->texture(),
              ImVec2(position.x, position.y + image_y),
              ImVec2(position.x + 112, position.y + image_y + 28), ImVec2(0, 0),
              ImVec2(1, 1), IM_COL32_WHITE);
        }
      }
    }
  }
  ImGui::EndChild();
}

void GfxGroupEditor::AcceptSlotSheetDrop(GroupKind kind, int group, int slot) {
  gui::GfxSheetDragPayload drop{};
  if (!gui::AcceptGfxSheetDrop(&drop) || !game_data_) {
    return;
  }
  if (drop.owner != nullptr && drop.owner != game_data_) {
    return;
  }
  const absl::Status st =
      EditGraphicsSheet(kind, group, slot, static_cast<int>(drop.sheet_id));
  assignment_error_ = st.ok() ? "" : std::string(st.message());
}

void GfxGroupEditor::DrawSlotSheetSwapper(GroupKind kind, int group, int slot,
                                          int current_sheet,
                                          gfx::SheetRole role,
                                          int preview_slot) {
  if (!game_data_ || !rom_ || !rom_->is_loaded()) {
    return;
  }
  const bool roomset = kind == GroupKind::kRoomset;
  const bool spriteset = kind == GroupKind::kSpriteset;
  const int min_sheet = spriteset ? 115 : (roomset ? 1 : 0);

  const std::string preview_str = (roomset && current_sheet == 0)
                                      ? "Inherit"
                                      : absl::StrFormat("$%02X", current_sheet);
  const float combo_w = std::max(
      68.0f, ImGui::CalcTextSize("Inherit  ").x + ImGui::GetFrameHeight());
  ImGui::SetNextItemWidth(combo_w);
  const std::string combo_id =
      absl::StrFormat("##SwapSlot_%d_%d", static_cast<int>(kind), slot);
  bool combo_open = false;
  {
    gui::ScopedTabularFont tabular_font;
    combo_open = ImGui::BeginCombo(combo_id.c_str(), preview_str.c_str(),
                                   ImGuiComboFlags_HeightLarge);
  }
  if (combo_open) {
    if (ImGui::IsWindowAppearing()) {
      swap_search_buf_[0] = '\0';
      ImGui::SetKeyboardFocusHere();
    }
    gui::SearchBox("##SwapFilter", swap_search_buf_, sizeof(swap_search_buf_),
                   "Sheet number or name", gui::ScaledPx(240.0f));
    if (swap_search_buf_[0] != '\0' &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      swap_search_buf_[0] = '\0';
    }

    std::string filter = swap_search_buf_;
    std::transform(
        filter.begin(), filter.end(), filter.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (filter.rfind("0x", 0) == 0) {
      filter.erase(0, 2);
    } else if (!filter.empty() && filter[0] == '$') {
      filter.erase(0, 1);
    }

    const bool show_inherit =
        roomset && (filter.empty() ||
                    std::string("inherit").find(filter) != std::string::npos ||
                    filter == "0" || filter == "00");
    if (show_inherit) {
      gui::ScopedTabularFont tabular_font;
      if (ImGui::Selectable("$00  Inherit (from main group)",
                            current_sheet == 0)) {
        const auto st = EditGraphicsSheet(kind, group, slot, 0);
        assignment_error_ = st.ok() ? "" : std::string(st.message());
        ImGui::CloseCurrentPopup();
      }
      ImGui::Separator();
    }

    std::vector<int> candidates;
    size_t total_sheets = 0;
    for (int id = min_sheet; id < zelda3::GraphicsSheetStore::kSheetCount;
         ++id) {
      if (!game_data_->sheet_store.HasSheet(id) ||
          zelda3::GetGfxSheetStorageKind(id) ==
              zelda3::GfxSheetStorageKind::kCompressed2bpp) {
        continue;
      }
      ++total_sheets;
      if (MatchesSheet(id, filter))
        candidates.push_back(id);
    }

    {
      gui::ScopedTabularFont tabular_font;
      ImGui::TextDisabled("Showing %zu / %zu sheets", candidates.size(),
                          total_sheets);
    }

    if (ImGui::BeginChild("##SwapSheetList", ImVec2(280.0f, 220.0f),
                          ImGuiChildFlags_Borders)) {
      if (candidates.empty() && !show_inherit) {
        gui::EmptyStateOptions empty;
        empty.icon = ICON_MD_FILTER_LIST_OFF;
        empty.title = tr("No matching sheets");
        empty.detail = tr("No loaded 3bpp sheet matches this filter.");
        empty.action_label = tr("Clear filter");
        empty.on_action = [this]() {
          swap_search_buf_[0] = '\0';
        };
        empty.compact = true;
        gui::DrawEmptyState(empty);
      } else {
        ImGuiListClipper clipper;
        const float picture_top = ImGui::GetTextLineHeight() + 2.f;
        const float height = picture_top + 26.f;
        clipper.Begin(static_cast<int>(candidates.size()),
                      height + ImGui::GetStyle().ItemSpacing.y);
        while (clipper.Step()) {
          for (int row = clipper.DisplayStart; row < clipper.DisplayEnd;
               ++row) {
            const int id = candidates[row];
            gui::IdScope row_scope(id);
            auto* preview = PrepareSheetPreview(id, role, picker_previews_[id],
                                                preview_slot);
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const auto name = SheetName(id);
            const auto item_text =
                absl::StrFormat("$%02X  %s###SwapCand", id, name);
            bool clicked = false;
            {
              gui::ScopedTabularFont tabular_font;
              clicked = ImGui::Selectable(
                  item_text.c_str(), id == current_sheet, 0, ImVec2(0, height));
            }
            if (!name.empty() && ImGui::IsItemHovered())
              ImGui::SetTooltip("%s", name.c_str());
            if (clicked) {
              const auto st = EditGraphicsSheet(kind, group, slot, id);
              assignment_error_ = st.ok() ? "" : std::string(st.message());
              ImGui::CloseCurrentPopup();
            }
            if (preview && preview->texture()) {
              ImGui::GetWindowDrawList()->AddImage(
                  (ImTextureID)(intptr_t)preview->texture(),
                  ImVec2(pos.x, pos.y + picture_top),
                  ImVec2(pos.x + 96.f, pos.y + picture_top + 24.f),
                  ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);
            }
          }
        }
      }
    }
    ImGui::EndChild();
    ImGui::EndCombo();
  }
}

}  // namespace yaze::editor
