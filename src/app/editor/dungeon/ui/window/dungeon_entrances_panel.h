#ifndef YAZE_APP_EDITOR_DUNGEON_PANELS_DUNGEON_ENTRANCES_PANEL_H_
#define YAZE_APP_EDITOR_DUNGEON_PANELS_DUNGEON_ENTRANCES_PANEL_H_

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_entrance_camera.h"
#include "app/editor/dungeon/dungeon_entrance_edit_policy.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_render_context.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/common.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/resource_labels.h"

namespace yaze {
namespace editor {

inline std::string FormatDungeonFloorName(uint8_t floor) {
  const int8_t signed_floor = static_cast<int8_t>(floor);
  if (signed_floor < 0) {
    return absl::StrFormat("B%d", -static_cast<int>(signed_floor));
  }
  return absl::StrFormat("F%d", static_cast<int>(signed_floor) + 1);
}

/**
 * @class DungeonEntrancesPanel
 * @brief WindowContent for displaying and editing dungeon entrances
 *
 * This panel provides a list of all dungeon entrances with their properties.
 * Users can select entrances to navigate to their associated rooms.
 *
 * @see WindowContent - Base interface
 */
class DungeonEntrancesPanel : public WindowContent {
 public:
  DungeonEntrancesPanel(
      std::array<zelda3::RoomEntrance, zelda3::kNumDungeonEntranceSlots>*
          entrances,
      std::array<zelda3::DungeonSpawnPoint, zelda3::kNumDungeonSpawnPoints>*
          spawn_points,
      int* current_entrance_id, std::function<void(int)> on_entrance_selected)
      : entrances_(entrances),
        spawn_points_(spawn_points),
        current_entrance_id_(current_entrance_id),
        on_entrance_selected_(std::move(on_entrance_selected)) {}

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "dungeon.entrance_properties"; }
  std::string GetDisplayName() const override { return "Entrances"; }
  std::string GetIcon() const override { return ICON_MD_DOOR_FRONT; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  int GetPriority() const override { return 26; }
  std::string GetWorkflowGroup() const override { return "Core"; }

  using CameraStateProvider =
      std::function<std::optional<DungeonEntranceCameraState>(int)>;
  using CameraRepairCallback = std::function<absl::Status(int)>;
  using EntrancePropertyEditCallback = std::function<void(
      int, const zelda3::RoomEntrance&, const zelda3::RoomEntrance&)>;
  using SpawnPropertyEditCallback = std::function<void(
      int, const zelda3::DungeonSpawnPoint&, const zelda3::DungeonSpawnPoint&)>;

  void SetOnEntranceOpenRoom(std::function<void(int)> callback) {
    on_entrance_open_room_ = std::move(callback);
  }

  void SetPropertyEditCallbacks(EntrancePropertyEditCallback entrance_callback,
                                SpawnPropertyEditCallback spawn_callback) {
    entrance_property_edit_callback_ = std::move(entrance_callback);
    spawn_property_edit_callback_ = std::move(spawn_callback);
  }

  std::shared_ptr<const int> property_edit_gesture() const {
    return property_edit_gesture_;
  }

  void SetCameraTools(CameraStateProvider state_provider,
                      CameraRepairCallback repair_callback,
                      std::function<void()> data_changed_callback = {}) {
    camera_state_provider_ = std::move(state_provider);
    camera_repair_callback_ = std::move(repair_callback);
    camera_data_changed_callback_ = std::move(data_changed_callback);
  }
  bool OwnsNavigationShortcutFocus() const {
    if (!navigation_shortcut_focus_ || ImGui::GetCurrentContext() == nullptr) {
      return false;
    }
    return navigation_shortcut_last_draw_frame_ >= ImGui::GetFrameCount() - 1;
  }

  void SetGraphicsPreview(std::function<DungeonRenderContext()> context,
                          std::function<bool()> automatic,
                          std::function<void(int)> select) {
    preview_context_ = std::move(context);
    preview_automatic_ = std::move(automatic);
    select_preview_ = std::move(select);
  }

  void SetProject(const project::YazeProject* project) { project_ = project; }

  // Shared preview selector: regular IDs are not the combined list slots,
  // whose first entries are dedicated spawn points.
  void DrawGraphicsContext(float width = -1.0f) {
    if (!entrances_ || !spawn_points_ || !current_entrance_id_)
      return;
    if (*current_entrance_id_ < 0 ||
        *current_entrance_id_ >= static_cast<int>(entrances_->size()))
      *current_entrance_id_ = zelda3::kNumDungeonSpawnPoints;
    const int selected = *current_entrance_id_;
    const uint8_t main_gfx = selected < zelda3::kNumDungeonSpawnPoints
                                 ? (*spawn_points_)[selected].main_gfx
                                 : (*entrances_)[selected].blockset_;
    const bool automatic = preview_automatic_ && preview_automatic_();
    std::string preview = DungeonEntrancePreviewLabel(selected);
    std::string details = absl::StrFormat("%s / GFX %02X", preview, main_gfx);
    if (preview_context_) {
      const auto context = preview_context_();
      if (context.uses_entrance()) {
        const auto entry = DungeonEntrancePreviewLabel(context.entrance_slot);
        preview = (automatic ? "Auto " : "Pinned ") + entry;
        const auto name = automatic && !context.owner_name.empty()
                              ? context.owner_name
                              : EntranceLabel(context.entrance_slot);
        details = absl::StrFormat("%s / GFX %02X", entry,
                                  context.effective_blockset());
        if (!name.empty() && name != entry)
          details += " — " + name;
      } else {
        preview = context.source == DungeonRenderContextSource::kAmbiguous
                      ? "Choose entrance"
                      : "Room graphics";
        details = absl::StrFormat("Auto / Room GFX %02X",
                                  context.effective_blockset());
      }
    }
    // Let the list show project names without widening the closed toolbar.
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(ImGui::GetFontSize() * 21.0f, 0),
        ImVec2(FLT_MAX, ImGui::GetTextLineHeightWithSpacing() * 13));
    ImGui::SetNextItemWidth(width);
    const bool open = ImGui::BeginCombo(
        "##GraphicsEntrance", preview.c_str(),
        select_preview_ ? ImGuiComboFlags_HeightLarge : ImGuiComboFlags_None);
    gui::AutoRegisterLastItem("combo", "Graphics entrance");
    if (!open && ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "%s\nAuto follows the room. Select an entrance to pin its preview "
          "graphics.",
          details.c_str());
    if (open) {
      if (select_preview_) {
        if (ImGui::Selectable("Auto (follow room)", automatic))
          select_preview_(-1);
        gui::AutoRegisterLastItem("selectable", "Auto (follow room)");
        ImGui::Separator();
        // Keep Auto visible while the entrance list scrolls to a manual choice.
        ImGui::BeginChild("##EntranceChoices",
                          ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 8));
      }
      for (int slot = 0; slot < static_cast<int>(entrances_->size()); ++slot) {
        const std::string entry = DungeonEntrancePreviewLabel(slot);
        const auto name = EntranceLabel(slot);
        const std::string label =
            name.empty() || name == entry ? entry : entry + " - " + name;
        if (ImGui::Selectable(label.c_str(), !automatic && slot == selected)) {
          if (select_preview_) {
            select_preview_(slot);
            ImGui::CloseCurrentPopup();
          } else {
            *current_entrance_id_ = slot;
            if (on_entrance_selected_)
              on_entrance_selected_(slot);
          }
        }
        gui::AutoRegisterLastItem("selectable", entry);
        if (ImGui::IsItemHovered() && slot >= zelda3::kNumDungeonSpawnPoints)
          ImGui::SetTooltip("%s", EntranceLabel(slot).c_str());
        if (slot == selected) {
          ImGui::SetItemDefaultFocus();
          if (select_preview_ && ImGui::IsWindowAppearing())
            ImGui::SetScrollHereY(0.5f);
        }
      }
      if (select_preview_)
        ImGui::EndChild();
      ImGui::EndCombo();
    }
  }

  void DrawPropertiesInWorkbench() {
    if (preview_context_ && preview_automatic_ && preview_automatic_() &&
        !preview_context_().uses_entrance()) {
      ImGui::TextWrapped("Choose an entrance to edit its properties.");
      return;
    }
    if (entrances_ && spawn_points_ && current_entrance_id_ &&
        *current_entrance_id_ >= 0 &&
        *current_entrance_id_ < static_cast<int>(entrances_->size()))
      DrawSelectedProperties();
  }

  // Workbench embedding: the list and its selection callback. The Workbench
  // draws DrawPropertiesInWorkbench() under it, so list_height leaves room
  // (0 fills the remaining height).
  void DrawInWorkbench(float list_height = 0.0f) {
    if (PrepareNavigation())
      DrawEntranceList(list_height);
  }

  // ==========================================================================
  // WindowContent Drawing
  // ==========================================================================

  void Draw(bool* p_open) override {
    (void)p_open;
    if (!PrepareNavigation())
      return;

    const bool split_layout = ImGui::GetContentRegionAvail().x >= 620.0f;
    if (split_layout &&
        ImGui::BeginTable("##EntranceNavigator", 2,
                          ImGuiTableFlags_Resizable |
                              ImGuiTableFlags_BordersInnerV |
                              ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Entrances", ImGuiTableColumnFlags_WidthFixed,
                              300.0f);
      ImGui::TableSetupColumn("Properties", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      DrawEntranceList();
      ImGui::TableNextColumn();
      DrawSelectedProperties();
      ImGui::EndTable();
      return;
    }

    if (ImGui::BeginTabBar("##EntranceNavigatorTabs")) {
      if (ImGui::BeginTabItem(ICON_MD_DOOR_FRONT " Entrances")) {
        DrawEntranceList();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(ICON_MD_TUNE " Properties")) {
        DrawSelectedProperties();
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
  }

 private:
  bool PrepareNavigation() {
    if (!entrances_ || !spawn_points_ || !current_entrance_id_)
      return false;
    if (*current_entrance_id_ < 0 ||
        *current_entrance_id_ >= static_cast<int>(entrances_->size()))
      *current_entrance_id_ = 0;
    navigation_shortcut_last_draw_frame_ = ImGui::GetFrameCount();
    navigation_shortcut_focus_ =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    return true;
  }

  float HexPropertyWidth(int digits) const {
    constexpr char hexadecimal[] = "0123456789ABCDEF";
    float glyph_width = 0.0f;
    for (int index = 0; index < 16; ++index) {
      const char glyph[] = {hexadecimal[index], '\0'};
      glyph_width = std::max(glyph_width, ImGui::CalcTextSize(glyph).x);
    }
    return glyph_width * digits + ImGui::GetStyle().FramePadding.x * 2.0f +
           2.0f;
  }

  void ContinuePropertyRow(const char* label, int digits) const {
    const float right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float next_width =
        ImGui::CalcTextSize(label).x + spacing + HexPropertyWidth(digits);
    if (ImGui::GetItemRectMax().x + spacing + next_width <= right)
      ImGui::SameLine();
  }

  template <typename T>
  bool DrawHexProperty(const char* label, T* value, const char* widget_label,
                       bool continue_row = false) {
    constexpr int digits = sizeof(T) == 1 ? 2 : 4;
    if (continue_row)
      ContinuePropertyRow(label, digits);
    const float width = HexPropertyWidth(digits);
    // InputScalarLeft draws its label with Text(), so wrapping the label keeps
    // the existing input ID and wheel/typing behavior even for a long label.
    const float label_width =
        std::max(1.0f, ImGui::GetContentRegionAvail().x - width -
                           ImGui::GetStyle().ItemSpacing.x);
    bool changed = false;
    {
      gui::TextWrapScope wrap(ImGui::GetCursorPosX() + label_width);
      if constexpr (sizeof(T) == 1)
        changed = gui::InputHexByte(label, value, width, true);
      else
        changed = gui::InputHexWord(label, value, width, true);
    }
    RegisterPropertyInput(label, widget_label);
    return changed;
  }

  std::string EntranceLabel(int slot) const {
    const int entrance_id = slot - zelda3::kNumDungeonSpawnPoints;
    if (!entrances_ || entrance_id < 0 ||
        slot >= static_cast<int>(entrances_->size()))
      return DungeonEntrancePreviewLabel(slot);
    return dungeon_project_labels::GetEntranceLabel(project_, entrance_id,
                                                    (*entrances_)[slot].room_);
  }

  void DrawCameraRepairPreview(int current_slot) {
    if (!camera_repair_preview_.has_value()) {
      return;
    }
    const auto validation =
        ValidateDungeonEntranceCamera(*camera_repair_preview_);
    if (!ImGui::BeginPopupModal("Camera Repair Preview##DungeonEntrance",
                                nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      return;
    }

    ImGui::TextWrapped(
        "Review the derived camera values before changing this entrance. "
        "The repair is one undoable action.");
    ImGui::Separator();
    if (ImGui::BeginTable(
            "##CameraRepairValues", 3,
            ImGuiTableFlags_BordersInner | ImGuiTableFlags_SizingFixedFit)) {
      ImGui::TableSetupColumn("Field");
      ImGui::TableSetupColumn("Current");
      ImGui::TableSetupColumn("Derived");
      ImGui::TableHeadersRow();
      const auto draw_word_row = [](const char* label, uint16_t current,
                                    uint16_t derived) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(label);
        ImGui::TableNextColumn();
        ImGui::Text("0x%04X", current);
        ImGui::TableNextColumn();
        ImGui::Text("0x%04X", derived);
      };
      draw_word_row("Scroll X", camera_repair_preview_->camera_x,
                    validation.expected.camera_x);
      draw_word_row("Scroll Y", camera_repair_preview_->camera_y,
                    validation.expected.camera_y);
      draw_word_row("Trigger X", camera_repair_preview_->trigger_x,
                    validation.expected.trigger_x);
      draw_word_row("Trigger Y", camera_repair_preview_->trigger_y,
                    validation.expected.trigger_y);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextUnformatted("Quadrant");
      ImGui::TableNextColumn();
      ImGui::Text("0x%02X", camera_repair_preview_->quadrant);
      ImGui::TableNextColumn();
      if (validation.quadrant_repair_safe) {
        ImGui::Text("0x%02X", validation.expected.quadrant);
      } else {
        ImGui::TextUnformatted("Preserved");
      }
      ImGui::EndTable();
    }
    ImGui::TextWrapped(
        "Boundary pages: [%02X %02X %02X %02X | %02X %02X %02X %02X] "
        "-> [%02X %02X %02X %02X | %02X %02X %02X %02X]",
        camera_repair_preview_->boundaries[0],
        camera_repair_preview_->boundaries[1],
        camera_repair_preview_->boundaries[2],
        camera_repair_preview_->boundaries[3],
        camera_repair_preview_->boundaries[4],
        camera_repair_preview_->boundaries[5],
        camera_repair_preview_->boundaries[6],
        camera_repair_preview_->boundaries[7],
        validation.expected.boundaries[0], validation.expected.boundaries[1],
        validation.expected.boundaries[2], validation.expected.boundaries[3],
        validation.expected.boundaries[4], validation.expected.boundaries[5],
        validation.expected.boundaries[6], validation.expected.boundaries[7]);
    if (!camera_repair_error_.empty()) {
      ImGui::TextWrapped("Repair failed: %s", camera_repair_error_.c_str());
    }

    const bool stale =
        current_slot != camera_repair_slot_ || !camera_state_provider_ ||
        camera_state_provider_(current_slot) != camera_repair_preview_;
    if (stale)
      ImGui::TextWrapped(
          "%s", tr("The entrance changed. Close and preview it again."));
    {
      gui::DisabledScope disable_repair(stale || !validation.can_repair() ||
                                        !camera_repair_callback_);
      if (ImGui::Button("Apply Safe Repair")) {
        const absl::Status status =
            camera_repair_callback_
                ? camera_repair_callback_(camera_repair_slot_)
                : absl::FailedPreconditionError(
                      "Camera repair callback is unavailable");
        if (status.ok()) {
          camera_repair_preview_.reset();
          camera_repair_slot_ = -1;
          camera_repair_error_.clear();
          ImGui::CloseCurrentPopup();
        } else {
          camera_repair_error_ = std::string(status.message());
        }
      }
      gui::AutoRegisterLastItem("button", "ApplyCameraRepair");
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      camera_repair_preview_.reset();
      camera_repair_slot_ = -1;
      camera_repair_error_.clear();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  void DrawCameraSafety(int slot_index) {
    if (!camera_state_provider_) {
      return;
    }
    const auto state = camera_state_provider_(slot_index);
    if (!state.has_value()) {
      ImGui::TextDisabled("Camera validation unavailable.");
      return;
    }
    const auto validation = ValidateDungeonEntranceCamera(*state);
    ImGui::SeparatorText(tr("Interior camera"));
    if (validation.can_repair() && camera_repair_callback_) {
      if (ImGui::Button(tr("Fit camera to player"), ImVec2(-1, 0))) {
        const auto status = camera_repair_callback_(slot_index);
        camera_quick_error_ = status.ok() ? "" : std::string(status.message());
        camera_quick_slot_ = slot_index;
      }
      gui::AutoRegisterLastItem("button", "FitInteriorCamera");
      ImGui::SetItemTooltip(
          "%s", tr("Recalculate camera, trigger and bounds. Keep player "
                   "position. Undo restores the old camera."));
      if (camera_quick_slot_ == slot_index && !camera_quick_error_.empty())
        ImGui::TextWrapped("%s", camera_quick_error_.c_str());
    }
    {
      gui::TextWrapScope wrap(0.0f);
      if (!validation.geometry_valid()) {
        ImGui::TextColored(gui::GetErrorVec4(), "Unsafe camera geometry");
        for (const auto& error : validation.errors) {
          ImGui::Bullet();
          ImGui::SameLine();
          ImGui::TextWrapped("%s", error.c_str());
        }
        if (validation.can_repair()) {
          ImGui::TextWrapped(
              "The room and player position are valid, so a previewed repair "
              "can replace these derived fields.");
        }
      } else if (validation.matches_derived()) {
        ImGui::TextColored(gui::GetSuccessVec4(),
                           "Camera values match the player position.");
      } else {
        ImGui::TextWrapped(
            "Camera geometry is safe, but %zu derived value group(s) differ.",
            validation.differences.size());
        for (const auto& difference : validation.differences) {
          ImGui::Bullet();
          ImGui::SameLine();
          ImGui::TextWrapped("%s", difference.c_str());
        }
      }
    }
    {
      gui::DisabledScope disable_preview(!validation.can_repair() ||
                                         !camera_repair_callback_);
      if (ImGui::Button("Preview Camera Repair", ImVec2(-1, 0))) {
        camera_repair_preview_ = *state;
        camera_repair_slot_ = slot_index;
        camera_repair_error_.clear();
        ImGui::OpenPopup("Camera Repair Preview##DungeonEntrance");
      }
      gui::AutoRegisterLastItem("button", "PreviewCameraRepair");
    }
    DrawCameraRepairPreview(slot_index);
  }

  void DrawSelectedProperties() {
    ObservePropertyEditGesture();
    gui::AutoWidgetScope scope("Dungeon/Entrances");
    gui::IdScope entrance_scope(*current_entrance_id_);
    if (*current_entrance_id_ < zelda3::kNumDungeonSpawnPoints) {
      DrawSpawnPointProperties(*current_entrance_id_);
    } else {
      DrawRegularEntranceProperties(*current_entrance_id_);
    }
  }

  bool DrawCameraBoundaries(const char* table_id,
                            const std::array<uint8_t*, 8>& boundaries) {
    bool changed = false;
    const float value_width = HexPropertyWidth(2);
    const float mode_width = ImGui::CalcTextSize("Full room").x;
    const float column_width =
        std::max(value_width, ImGui::CalcTextSize("North").x);
    const bool narrow = ImGui::GetContentRegionAvail().x <
                        mode_width + column_width * 4.0f +
                            ImGui::GetStyle().CellPadding.x * 10.0f;
    if (!ImGui::BeginTable(table_id, narrow ? 2 : 5,
                           ImGuiTableFlags_BordersInnerV |
                               ImGuiTableFlags_SizingStretchProp)) {
      return false;
    }
    if (narrow) {
      ImGui::TableSetupColumn("Boundary", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed,
                              value_width);
    } else {
      ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed,
                              mode_width);
      for (const auto* direction : {"North", "South", "West", "East"})
        ImGui::TableSetupColumn(direction);
      ImGui::TableHeadersRow();
    }
    constexpr std::array<int, 4> kQuadrantOrder = {0, 2, 4, 6};
    constexpr std::array<int, 4> kFullRoomOrder = {1, 3, 5, 7};
    const auto draw_row = [&changed, &boundaries, narrow, value_width, this](
                              const char* label,
                              const std::array<int, 4>& order) {
      if (!narrow) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(label);
      }
      constexpr const char* directions[] = {"North", "South", "West", "East"};
      for (size_t direction = 0; direction < order.size(); ++direction) {
        const int index = order[direction];
        if (narrow) {
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::TextWrapped("%s %s", label, directions[direction]);
        }
        ImGui::TableNextColumn();
        gui::IdScope boundary_scope(index);
        changed |= gui::InputHexByte("##Boundary", boundaries[index],
                                     value_width, true);
        RegisterPropertyInput(
            "##Boundary", absl::StrFormat("CameraBoundary%d", index).c_str());
      }
    };
    draw_row("Quadrant", kQuadrantOrder);
    draw_row("Full room", kFullRoomOrder);
    ImGui::EndTable();
    return changed;
  }

  void DrawEntranceList(float list_height = 0.0f) {
    ImGui::SetNextItemWidth(-1.0f);
    entrance_filter_.DrawWithHint(
        "##EntranceFilter", ICON_MD_SEARCH " Filter entrances or room ID...");
    gui::AutoRegisterLastItem("input_text", "entrance_filter");
    constexpr int kNumSpawnPoints = zelda3::kNumDungeonSpawnPoints;
    // Infer active capacity from a loaded regular entrance's layout kind.
    int active_entrances = zelda3::kNumRegularDungeonEntrances;
    if (entrances_ != nullptr) {
      const auto& sample = (*entrances_)[kNumSpawnPoints];
      if (sample.load_status().ok() &&
          sample.loaded_layout_kind().has_value()) {
        active_entrances = sample.loaded_regular_entrance_count();
      }
    }
    const int kTotalEntries = kNumSpawnPoints + active_entrances;

    if (ImGui::BeginChild("##EntrancesList", ImVec2(0, list_height),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
      for (int i = 0; i < kTotalEntries; i++) {
        std::string entrance_name;
        if (i < kNumSpawnPoints) {
          entrance_name = absl::StrFormat("Spawn Point %d", i);
        } else {
          const int entrance_id = i - kNumSpawnPoints;
          entrance_name = entrance_id < active_entrances
                              ? EntranceLabel(i)
                              : absl::StrFormat("Unknown %d", i);
        }

        const int room_id = i < kNumSpawnPoints ? (*spawn_points_)[i].room_id
                                                : (*entrances_)[i].room_;
        const std::string room_name =
            dungeon_project_labels::GetRoomLabel(project_, room_id);
        const std::string label = absl::StrFormat(
            "%s - %s -> %s (%03X)", DungeonEntrancePreviewLabel(i),
            entrance_name, room_name, room_id);
        if (!entrance_filter_.PassFilter(label.c_str())) {
          continue;
        }

        const bool is_selected = (*current_entrance_id_ == i);
        if (ImGui::Selectable(label.c_str(), is_selected,
                              ImGuiSelectableFlags_AllowDoubleClick)) {
          *current_entrance_id_ = i;
          if (on_entrance_open_room_) {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
              on_entrance_open_room_(i);
            }
          } else if (on_entrance_selected_) {
            on_entrance_selected_(i);
          }
        } else if (on_entrance_open_room_ && ImGui::IsItemHovered() &&
                   ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
          *current_entrance_id_ = i;
          on_entrance_open_room_(i);
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("entrance_%03X", i));
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("%s", label.c_str());
      }
    }
    ImGui::EndChild();
  }

  void DrawSpawnPointProperties(int slot_index) {
    auto& spawn = (*spawn_points_)[slot_index];
    const auto before = spawn;
    const bool properties_editable =
        CanEditDungeonSpawnPoint(slot_index, spawn);
    bool changed = false;

    ImGui::Text(tr("Spawn Point %d"), slot_index);
    if (!properties_editable) {
      ImGui::TextWrapped(tr(
          "Spawn point data is unavailable; reload the ROM before editing."));
    }
    {
      gui::DisabledScope disable_spawn(!properties_editable);

      changed |=
          DrawHexProperty("Entrance ID", &spawn.entrance_id, "SpawnEntranceId");
      changed |= DrawHexProperty("Room ID", &spawn.room_id, "SpawnRoomId");
      changed |= DrawHexProperty("Dungeon ID", &spawn.dungeon_id,
                                 "SpawnDungeonId", true);
      changed |= DrawHexProperty("Main GFX", &spawn.main_gfx, "SpawnMainGfx");
      changed |= DrawHexProperty("Song", &spawn.song, "SpawnSong", true);
      changed |= DrawHexProperty("Floor", &spawn.floor, "SpawnFloor", true);

      ImGui::Separator();
      changed |=
          DrawHexProperty("Player X", &spawn.x_coordinate, "SpawnPlayerX");
      changed |= DrawHexProperty("Player Y", &spawn.y_coordinate,
                                 "SpawnPlayerY", true);
      changed |=
          DrawHexProperty("Overworld Door Tilemap",
                          &spawn.overworld_door_tilemap, "SpawnDoorTilemap");
    }

    CommitSpawnPropertyEdit(slot_index, before, changed);
    DrawCameraSafety(slot_index);
    DrawVisualCameraControls(slot_index);

    const auto camera_before = spawn;
    changed = false;
    const float full_camera_header_w =
        ImGui::CalcTextSize("Advanced camera data").x +
        ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x * 2.0f;
    const char* camera_header_label =
        ImGui::GetContentRegionAvail().x < full_camera_header_w
            ? "Camera data##AdvancedCameraData"
            : "Advanced camera data##AdvancedCameraData";
    const bool camera_open = ImGui::CollapsingHeader(camera_header_label);
    gui::AutoRegisterLastItem("header", "AdvancedCameraData");
    if (camera_open) {
      gui::DisabledScope disable_camera(!properties_editable);
      changed |= DrawHexProperty("Camera Trigger X", &spawn.camera_trigger_x,
                                 "SpawnCameraTriggerX");
      changed |= DrawHexProperty("Camera Trigger Y", &spawn.camera_trigger_y,
                                 "SpawnCameraTriggerY", true);
      changed |= DrawHexProperty("Horizontal Scroll", &spawn.horizontal_scroll,
                                 "SpawnHorizontalScroll");
      changed |= DrawHexProperty("Vertical Scroll", &spawn.vertical_scroll,
                                 "SpawnVerticalScroll", true);
      changed |= DrawHexProperty("Layer", &spawn.layer, "SpawnLayer");
      changed |= DrawHexProperty("Spawn Quadrant", &spawn.quadrant,
                                 "SpawnQuadrant", true);
      changed |=
          DrawHexProperty("Scroll Controller", &spawn.camera_scroll_controller,
                          "SpawnScrollController", true);

      ImGui::SeparatorText(tr("Camera Boundaries"));
      changed |= DrawCameraBoundaries("##SpawnCameraBoundaries",
                                      {&spawn.camera_scroll_boundaries[0],
                                       &spawn.camera_scroll_boundaries[1],
                                       &spawn.camera_scroll_boundaries[2],
                                       &spawn.camera_scroll_boundaries[3],
                                       &spawn.camera_scroll_boundaries[4],
                                       &spawn.camera_scroll_boundaries[5],
                                       &spawn.camera_scroll_boundaries[6],
                                       &spawn.camera_scroll_boundaries[7]});
    }

    CommitSpawnPropertyEdit(slot_index, camera_before, changed);
  }

  void DrawRegularEntranceProperties(int slot_index) {
    auto& entrance = (*entrances_)[slot_index];
    const auto before = entrance;
    const bool properties_editable =
        CanEditDungeonEntrance(slot_index, entrance);
    bool changed = false;

    ImGui::Text(tr("Entrance ID: %04X"), entrance.entrance_id_);
    {
      gui::DisabledScope disable_entrance(!properties_editable);
      changed |= DrawHexProperty("Room ID", &entrance.room_, "RegularRoomId");
      changed |= DrawHexProperty("Dungeon ID", &entrance.dungeon_id_,
                                 "RegularDungeonId", true);
      changed |= DrawHexProperty("Music", &entrance.music_, "RegularMusic");
      changed |= DrawHexProperty("Blockset", &entrance.blockset_,
                                 "RegularBlockset", true);
      changed |= DrawHexProperty("Floor", &entrance.floor_, "RegularFloor");
      {
        const std::string floor_label = FormatDungeonFloorName(entrance.floor_);
        const float avail_w = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(std::min(std::max(52.0f, avail_w * 0.45f),
                                         ImGui::GetFontSize() * 5.0f));
        if (ImGui::BeginCombo("Level##RegularFloorPreset",
                              floor_label.c_str())) {
          for (int level = -8; level <= 7; ++level) {
            const uint8_t value =
                static_cast<uint8_t>(static_cast<int8_t>(level));
            const std::string option = FormatDungeonFloorName(value);
            const bool selected = (entrance.floor_ == value);
            if (ImGui::Selectable(option.c_str(), selected)) {
              entrance.floor_ = value;
              changed = true;
            }
            if (selected) {
              ImGui::SetItemDefaultFocus();
            }
          }
          ImGui::EndCombo();
        }
      }

      ImGui::Separator();
      changed |= DrawHexProperty("Player X   ", &entrance.x_position_,
                                 "RegularPlayerX");
      changed |= DrawHexProperty("Player Y   ", &entrance.y_position_,
                                 "RegularPlayerY", true);
      changed |= DrawHexProperty("Exit", &entrance.exit_, "RegularExit");

      ImGui::Separator();
      {
        bool layer2 = (entrance.ladder_bg_ & 0x10) != 0;
        if (ImGui::Checkbox(tr("Layer 2##RegularLayer2"), &layer2)) {
          entrance.ladder_bg_ = static_cast<uint8_t>(
              (entrance.ladder_bg_ & ~0x10u) | (layer2 ? 0x10u : 0x00u));
          changed = true;
        }

        bool use_door = (entrance.door_ & 0x01) != 0;
        if (ImGui::Checkbox(tr("Use door##RegularUseDoor"), &use_door)) {
          entrance.door_ = static_cast<uint8_t>((entrance.door_ & ~0x01u) |
                                                (use_door ? 0x01u : 0x00u));
          changed = true;
        }

        const auto layout_kind = entrance.loaded_layout_kind();
        const bool face_down_vanilla_locked =
            layout_kind.has_value() &&
            *layout_kind == zelda3::EntranceLayoutKind::kLegacy;
        bool face_down = entrance.faces_down();
        {
          {
            gui::DisabledScope disable_face_down(face_down_vanilla_locked);
            if (ImGui::Checkbox(tr("Face down##RegularFaceDown"), &face_down)) {
              entrance.set_faces_down(face_down);
              changed = true;
            }
          }
          if (face_down_vanilla_locked &&
              ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", tr("Requires expanded entrance table"));
          }
        }

        bool scroll_x = (entrance.scrolling_ & 0x20) != 0;
        if (ImGui::Checkbox(tr("Scroll X-axis##RegularScrollX"), &scroll_x)) {
          entrance.scrolling_ = static_cast<uint8_t>(
              (entrance.scrolling_ & ~0x20u) | (scroll_x ? 0x20u : 0x00u));
          changed = true;
        }

        bool scroll_y = (entrance.scrolling_ & 0x02) != 0;
        if (ImGui::Checkbox(tr("Scroll Y-axis##RegularScrollY"), &scroll_y)) {
          entrance.scrolling_ = static_cast<uint8_t>(
              (entrance.scrolling_ & ~0x02u) | (scroll_y ? 0x02u : 0x00u));
          changed = true;
        }

        changed |=
            DrawHexProperty("Layer", &entrance.ladder_bg_, "RegularLayerByte");
        changed |=
            DrawHexProperty("Door", &entrance.door_, "RegularDoorByte", true);
        changed |= DrawHexProperty("Scroll", &entrance.scrolling_,
                                   "RegularScrollByte", true);
      }
    }

    CommitEntrancePropertyEdit(slot_index, before, changed);
    DrawCameraSafety(slot_index);
    DrawVisualCameraControls(slot_index);

    const auto camera_before = entrance;
    changed = false;
    const float full_camera_header_w =
        ImGui::CalcTextSize("Advanced camera data").x +
        ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x * 2.0f;
    const char* camera_header_label =
        ImGui::GetContentRegionAvail().x < full_camera_header_w
            ? "Camera data##AdvancedCameraData"
            : "Advanced camera data##AdvancedCameraData";
    const bool camera_open = ImGui::CollapsingHeader(camera_header_label);
    gui::AutoRegisterLastItem("header", "AdvancedCameraData");
    if (camera_open) {
      gui::DisabledScope disable_camera(!properties_editable);
      changed |=
          DrawHexProperty("Camera Trigger X", &entrance.camera_trigger_x_,
                          "RegularCameraTriggerX");
      changed |=
          DrawHexProperty("Camera Trigger Y", &entrance.camera_trigger_y_,
                          "RegularCameraTriggerY", true);
      changed |=
          DrawHexProperty("Scroll X", &entrance.camera_x_, "RegularScrollX");
      changed |= DrawHexProperty("Scroll Y", &entrance.camera_y_,
                                 "RegularScrollY", true);
      changed |= DrawHexProperty("Scroll Quadrant", &entrance.scroll_quadrant_,
                                 "RegularScrollQuadrant");

      ImGui::SeparatorText(tr("Camera Boundaries"));
      changed |= DrawCameraBoundaries(
          "##RegularCameraBoundaries",
          {&entrance.camera_boundary_qn_, &entrance.camera_boundary_fn_,
           &entrance.camera_boundary_qs_, &entrance.camera_boundary_fs_,
           &entrance.camera_boundary_qw_, &entrance.camera_boundary_fw_,
           &entrance.camera_boundary_qe_, &entrance.camera_boundary_fe_});
    }

    CommitEntrancePropertyEdit(slot_index, camera_before, changed);
  }

  void DrawVisualCameraControls(int slot_index) {
    if (!entrances_ || !spawn_points_) {
      return;
    }
    const bool is_spawn = slot_index < zelda3::kNumDungeonSpawnPoints;
    const auto capture = [&]() -> DungeonEntranceCameraState {
      return is_spawn ? CaptureDungeonSpawnCamera((*spawn_points_)[slot_index])
                      : CaptureDungeonEntranceCamera((*entrances_)[slot_index]);
    };
    const auto apply_state = [&](const DungeonEntranceCameraState& next) {
      if (is_spawn) {
        const auto before = (*spawn_points_)[slot_index];
        ApplyDungeonSpawnCameraState(next, &(*spawn_points_)[slot_index]);
        CommitSpawnPropertyEdit(slot_index, before, true);
      } else {
        const auto before = (*entrances_)[slot_index];
        ApplyDungeonEntranceCameraState(next, &(*entrances_)[slot_index]);
        CommitEntrancePropertyEdit(slot_index, before, true);
      }
    };

    const bool properties_editable =
        is_spawn
            ? CanEditDungeonSpawnPoint(slot_index, (*spawn_points_)[slot_index])
            : CanEditDungeonEntrance(slot_index, (*entrances_)[slot_index]);

    DungeonEntranceCameraState cam = capture();
    if (cam.room_id < 0 || cam.room_id >= zelda3::kRoomCensusRoomCount) {
      return;
    }
    const int room_base_x = (cam.room_id & 0x0F) * 0x200;
    const int room_base_y = (cam.room_id >> 4) * 0x200;
    const int base_page_x = room_base_x >> 8;
    const int base_page_y = room_base_y >> 8;
    const auto validation = ValidateDungeonEntranceCamera(cam);

    ImGui::SeparatorText(tr("Visual Camera"));
    gui::DisabledScope disable_visual(!properties_editable);

    const float side =
        std::clamp(ImGui::GetContentRegionAvail().x, 148.0f, 240.0f);
    const float scale = side / 512.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

    ImGui::InvisibleButton("##EntranceCameraMinimap", ImVec2(side, side),
                           ImGuiButtonFlags_MouseButtonLeft);
    gui::AutoRegisterLastItem("canvas", "EntranceCameraMinimap");

    // Backdrop & active quadrant highlight.
    dl->AddRectFilled(origin, ImVec2(origin.x + side, origin.y + side),
                      ImGui::GetColorU32(gui::ConvertColorToImVec4(
                          theme.surface.Darker(0.18f))),
                      3.0f);
    const int active_qx = (cam.quadrant & 0x10) != 0 ? 1 : 0;
    const int active_qy = (cam.quadrant & 0x02) != 0 ? 1 : 0;
    const ImVec2 q_min(origin.x + active_qx * 256.0f * scale,
                       origin.y + active_qy * 256.0f * scale);
    const ImVec2 q_max(q_min.x + 256.0f * scale, q_min.y + 256.0f * scale);
    dl->AddRectFilled(q_min, q_max,
                      ImGui::GetColorU32(gui::ConvertColorToImVec4(
                          theme.primary.WithAlpha(0.28f))));

    // 2x2 quadrant grid lines and quadrant labels.
    const float mid_x = origin.x + side * 0.5f;
    const float mid_y = origin.y + side * 0.5f;
    const ImU32 grid_col = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.border.WithAlpha(0.5f)));
    dl->AddLine(ImVec2(mid_x, origin.y), ImVec2(mid_x, origin.y + side),
                grid_col, 1.0f);
    dl->AddLine(ImVec2(origin.x, mid_y), ImVec2(origin.x + side, mid_y),
                grid_col, 1.0f);
    const char* q_labels[4] = {"TL", "TR", "BL", "BR"};
    const ImU32 q_active_col = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.90f)));
    const ImU32 q_idle_col = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.text_disabled.WithAlpha(0.65f)));
    for (int qi = 0; qi < 4; ++qi) {
      const float qx = origin.x + (qi & 1 ? 256.0f : 0.0f) * scale + 4.0f;
      const float qy = origin.y + (qi & 2 ? 256.0f : 0.0f) * scale + 2.0f;
      dl->AddText(ImVec2(qx, qy),
                  ((qi & 1) == active_qx && ((qi >> 1) & 1) == active_qy)
                      ? q_active_col
                      : q_idle_col,
                  q_labels[qi]);
    }

    // N/E/S/W camera boundary clamp status (green when valid & matches player,
    // red when mismatched or out-of-range).
    const auto& exp_b = validation.expected.boundaries;
    const bool n_ok = cam.boundaries[0] == exp_b[0] &&
                      cam.boundaries[1] == exp_b[1] &&
                      cam.boundaries[0] <= 0x25 && cam.boundaries[1] <= 0x25;
    const bool s_ok = cam.boundaries[2] == exp_b[2] &&
                      cam.boundaries[3] == exp_b[3] &&
                      cam.boundaries[2] <= 0x25 && cam.boundaries[3] <= 0x25;
    const bool w_ok = cam.boundaries[4] == exp_b[4] &&
                      cam.boundaries[5] == exp_b[5] &&
                      cam.boundaries[4] <= 0x1F && cam.boundaries[5] <= 0x1F;
    const bool e_ok = cam.boundaries[6] == exp_b[6] &&
                      cam.boundaries[7] == exp_b[7] &&
                      cam.boundaries[6] <= 0x1F && cam.boundaries[7] <= 0x1F;
    const ImU32 green_col = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.success.WithAlpha(0.92f)));
    const ImU32 red_col = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.error.WithAlpha(0.92f)));
    dl->AddLine(ImVec2(origin.x, origin.y + 1),
                ImVec2(origin.x + side, origin.y + 1),
                n_ok ? green_col : red_col, 2.5f);
    dl->AddLine(ImVec2(origin.x + side - 1, origin.y),
                ImVec2(origin.x + side - 1, origin.y + side),
                e_ok ? green_col : red_col, 2.5f);
    dl->AddLine(ImVec2(origin.x, origin.y + side - 1),
                ImVec2(origin.x + side, origin.y + side - 1),
                s_ok ? green_col : red_col, 2.5f);
    dl->AddLine(ImVec2(origin.x + 1, origin.y),
                ImVec2(origin.x + 1, origin.y + side),
                w_ok ? green_col : red_col, 2.5f);

    // 256x224 SNES camera viewport rectangle.
    const float cam_lx = std::clamp(
        static_cast<float>(static_cast<int>(cam.camera_x) - room_base_x), 0.0f,
        256.0f);
    const float cam_ly = std::clamp(
        static_cast<float>(static_cast<int>(cam.camera_y) - room_base_y), 0.0f,
        288.0f);
    const ImVec2 vp_min(origin.x + cam_lx * scale, origin.y + cam_ly * scale);
    const ImVec2 vp_max(vp_min.x + 256.0f * scale, vp_min.y + 224.0f * scale);
    dl->AddRectFilled(vp_min, vp_max,
                      ImGui::GetColorU32(gui::ConvertColorToImVec4(
                          theme.accent.WithAlpha(0.14f))));
    dl->AddRect(vp_min, vp_max,
                ImGui::GetColorU32(
                    gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.88f))),
                0.0f, 1.5f, ImDrawFlags_None);

    // Camera trigger crosshair.
    const float trig_lx =
        std::clamp(static_cast<float>(cam.trigger_x), 0.0f, 511.0f);
    const float trig_ly =
        std::clamp(static_cast<float>(cam.trigger_y), 0.0f, 511.0f);
    const ImVec2 trig_pos(origin.x + trig_lx * scale,
                          origin.y + trig_ly * scale);
    const float ch = 6.0f;
    const ImU32 trig_col = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.warning.WithAlpha(0.90f)));
    dl->AddLine(ImVec2(trig_pos.x - ch, trig_pos.y),
                ImVec2(trig_pos.x + ch, trig_pos.y), trig_col, 1.5f);
    dl->AddLine(ImVec2(trig_pos.x, trig_pos.y - ch),
                ImVec2(trig_pos.x, trig_pos.y + ch), trig_col, 1.5f);

    // Clickable / draggable Player spawn pin.
    const float player_lx = std::clamp(
        static_cast<float>(static_cast<int>(cam.player_x) - room_base_x), 0.0f,
        511.0f);
    const float player_ly = std::clamp(
        static_cast<float>(static_cast<int>(cam.player_y) - room_base_y), 0.0f,
        511.0f);
    const ImVec2 pin_pos(origin.x + player_lx * scale,
                         origin.y + player_ly * scale);
    dl->AddCircleFilled(pin_pos, 5.0f, green_col);
    dl->AddCircle(pin_pos, 5.5f,
                  ImGui::GetColorU32(
                      gui::ConvertColorToImVec4(theme.surface.Darker(0.3f))),
                  0, 1.5f);

    if (properties_editable && ImGui::IsItemActive() &&
        ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      const ImVec2 mouse = ImGui::GetMousePos();
      const int nx =
          std::clamp(static_cast<int>((mouse.x - origin.x) / scale), 0, 0x1FF);
      const int ny =
          std::clamp(static_cast<int>((mouse.y - origin.y) / scale), 0, 0x1FF);
      const uint16_t target_px = static_cast<uint16_t>(room_base_x + nx);
      const uint16_t target_py = static_cast<uint16_t>(room_base_y + ny);
      if (target_px != cam.player_x || target_py != cam.player_y) {
        cam.player_x = target_px;
        cam.player_y = target_py;
        apply_state(cam);
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Room $%03X (512x512)\nPlayer (%04X, %04X) | Camera (%04X, %04X) | "
          "Trigger (%04X, %04X)\nClick or drag to move Player spawn pin.",
          cam.room_id, cam.player_x, cam.player_y, cam.camera_x, cam.camera_y,
          cam.trigger_x, cam.trigger_y);
    }

    // N/E/S/W clamp indicator pills.
    const float vc_right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const float vc_spacing = ImGui::GetStyle().ItemSpacing.x;
    const ImVec4 ok_vec = gui::ConvertColorToImVec4(theme.success);
    const ImVec4 err_vec = gui::ConvertColorToImVec4(theme.error);
    auto draw_clamp_pill = [&](const char* dir, bool ok, bool same_line) {
      std::string text = absl::StrFormat("%s:%s", dir, ok ? "OK" : "!");
      if (same_line) {
        const float next_w = ImGui::CalcTextSize(text.c_str()).x;
        if (ImGui::GetItemRectMax().x + vc_spacing + next_w <= vc_right) {
          ImGui::SameLine();
        }
      }
      ImGui::TextColored(ok ? ok_vec : err_vec, "%s", text.c_str());
    };
    draw_clamp_pill("N", n_ok, false);
    draw_clamp_pill("E", e_ok, true);
    draw_clamp_pill("S", s_ok, true);
    draw_clamp_pill("W", w_ok, true);

    // Quadrant quick-buttons (TL / TR / BL / BR).
    struct QuadBtn {
      const char* label;
      uint8_t quad_val;
      int cam_dx;
      int cam_dy;
    };
    constexpr std::array<QuadBtn, 4> kQuadBtns = {{
        {"TL", 0x00, 0x000, 0x010},
        {"TR", 0x10, 0x100, 0x010},
        {"BL", 0x02, 0x000, 0x110},
        {"BR", 0x12, 0x100, 0x110},
    }};
    const auto wrap_small_button = [&](const char* btn_label) {
      const float next_w = ImGui::CalcTextSize(btn_label, nullptr, true).x +
                           ImGui::GetStyle().FramePadding.x * 2.0f;
      if (ImGui::GetItemRectMax().x + vc_spacing + next_w <= vc_right) {
        ImGui::SameLine();
      }
    };
    for (size_t qi = 0; qi < kQuadBtns.size(); ++qi) {
      const auto& qb = kQuadBtns[qi];
      if (qi > 0) {
        wrap_small_button(qb.label);
      }
      const bool cur_q = (cam.quadrant & 0x12) == qb.quad_val;
      std::optional<gui::StyleColorGuard> btn_guard;
      if (cur_q) {
        btn_guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
      }
      if (ImGui::SmallButton(qb.label)) {
        cam.quadrant = qb.quad_val;
        cam.camera_x = static_cast<uint16_t>(room_base_x + qb.cam_dx);
        cam.camera_y = static_cast<uint16_t>(room_base_y + qb.cam_dy);
        cam.trigger_x =
            static_cast<uint16_t>((cam.camera_x - room_base_x) + 0x7F);
        cam.trigger_y =
            static_cast<uint16_t>((cam.camera_y - room_base_y) + 0x77);
        apply_state(cam);
      }
    }

    // Boundary presets & Snap Camera to Player.
    if (ImGui::SmallButton("Lock Quadrant")) {
      const uint8_t px = static_cast<uint8_t>(cam.camera_x >> 8);
      const uint8_t py = static_cast<uint8_t>(cam.camera_y >> 8);
      cam.boundaries = {py, py, py, py, px, px, px, px};
      apply_state(cam);
    }
    wrap_small_button("Full Room");
    if (ImGui::SmallButton("Full Room")) {
      const uint8_t qx = static_cast<uint8_t>(cam.camera_x >> 8);
      const uint8_t qy = static_cast<uint8_t>(cam.camera_y >> 8);
      cam.boundaries = {
          qy, static_cast<uint8_t>(base_page_y),
          qy, static_cast<uint8_t>(base_page_y + 1),
          qx, static_cast<uint8_t>(base_page_x),
          qx, static_cast<uint8_t>(base_page_x + 1),
      };
      apply_state(cam);
    }
    gui::DisabledScope disable_snap(!validation.can_repair());
    const char* snap_btn_label =
        ImGui::GetContentRegionAvail().x < 280.0f
            ? ICON_MD_MY_LOCATION " Snap to Player##SnapCameraToPlayer"
            : ICON_MD_MY_LOCATION " Snap Camera to Player";
    wrap_small_button(snap_btn_label);
    if (ImGui::SmallButton(snap_btn_label) && validation.can_repair()) {
      const auto repaired = BuildRepairedDungeonEntranceCamera(cam);
      apply_state(repaired);
    }
    gui::AutoRegisterLastItem("button", "SnapCameraToPlayer");
  }

  void CommitEntrancePropertyEdit(int slot_index,
                                  const zelda3::RoomEntrance& before,
                                  bool changed) {
    auto& entrance = (*entrances_)[slot_index];
    if (!MarkDungeonEntranceDirtyIfEditable(slot_index, entrance, changed)) {
      return;
    }
    if (entrance_property_edit_callback_) {
      ObservePropertyEditGesture();
      entrance_property_edit_callback_(slot_index, before, entrance);
    }
    if (camera_data_changed_callback_) {
      camera_data_changed_callback_();
    }
  }

  void CommitSpawnPropertyEdit(int slot_index,
                               const zelda3::DungeonSpawnPoint& before,
                               bool changed) {
    auto& spawn = (*spawn_points_)[slot_index];
    if (!MarkDungeonSpawnPointDirtyIfEditable(slot_index, spawn, changed)) {
      return;
    }
    if (spawn_property_edit_callback_) {
      ObservePropertyEditGesture();
      spawn_property_edit_callback_(slot_index, before, spawn);
    }
    if (camera_data_changed_callback_) {
      camera_data_changed_callback_();
    }
  }

  void ObservePropertyEditGesture();
  void RegisterPropertyInput(const char* field_label, const char* widget_label);

  std::array<zelda3::RoomEntrance, zelda3::kNumDungeonEntranceSlots>*
      entrances_ = nullptr;
  std::array<zelda3::DungeonSpawnPoint, zelda3::kNumDungeonSpawnPoints>*
      spawn_points_ = nullptr;
  int* current_entrance_id_ = nullptr;
  const project::YazeProject* project_ = nullptr;
  std::function<void(int)> on_entrance_selected_;
  std::function<void(int)> on_entrance_open_room_;
  std::function<DungeonRenderContext()> preview_context_;
  std::function<bool()> preview_automatic_;
  std::function<void(int)> select_preview_;
  CameraStateProvider camera_state_provider_;
  CameraRepairCallback camera_repair_callback_;
  EntrancePropertyEditCallback entrance_property_edit_callback_;
  SpawnPropertyEditCallback spawn_property_edit_callback_;
  ImGuiID property_edit_active_id_ = 0;
  std::shared_ptr<const int> property_edit_gesture_;
  std::function<void()> camera_data_changed_callback_;
  std::optional<DungeonEntranceCameraState> camera_repair_preview_;
  int camera_repair_slot_ = -1;
  int camera_quick_slot_ = -1;
  std::string camera_quick_error_;
  std::string camera_repair_error_;
  bool navigation_shortcut_focus_ = false;
  int navigation_shortcut_last_draw_frame_ = -1;
  ImGuiTextFilter entrance_filter_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_PANELS_DUNGEON_ENTRANCES_PANEL_H_
