#include "dungeon_room_selector.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <string_view>

#include "absl/strings/str_format.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/dungeon/dungeon_entrance_edit_policy.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_composite.h"
#include "app/editor/events/core_events.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/resource/bitmap_texture_queue.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/canvas/item_context_menu.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "util/hex.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {

using ImGui::BeginChild;
using ImGui::EndChild;
using ImGui::SameLine;

namespace {

constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

uint64_t MixHashBytes(uint64_t hash, const void* data, size_t len) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < len; ++i) {
    hash ^= bytes[i];
    hash *= kFnvPrime;
  }
  return hash;
}

template <typename T>
uint64_t MixHashValue(uint64_t hash, const T& value) {
  return MixHashBytes(hash, &value, sizeof(T));
}

uint64_t MixHashString(uint64_t hash, std::string_view text) {
  const size_t len = text.size();
  hash = MixHashValue(hash, len);
  if (len > 0) {
    hash = MixHashBytes(hash, text.data(), len);
  }
  return hash;
}

uint64_t SplitMix64(uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

uint64_t MixLabelBucket(
    uint64_t hash, const zelda3::ResourceLabelProvider::ProjectLabels& labels,
    const char* type_key) {
  const auto it = labels.find(type_key);
  if (it == labels.end()) {
    return MixHashValue(hash, size_t{0});
  }
  const auto& bucket = it->second;
  uint64_t order_independent_sum = 0;
  uint64_t order_independent_xor = 0;
  for (const auto& [k, v] : bucket) {
    uint64_t entry = MixHashString(kFnvOffsetBasis, k);
    entry = MixHashString(entry, v);
    const uint64_t mixed = SplitMix64(entry);
    order_independent_sum += mixed;
    order_independent_xor ^= SplitMix64(entry + 0x517cc1b727220a95ULL);
  }
  hash = MixHashValue(hash, bucket.size());
  hash = MixHashValue(hash, order_independent_sum);
  return MixHashValue(hash, order_independent_xor);
}

ImVec4 WithAlpha(ImVec4 color, float alpha) {
  color.w = std::clamp(alpha, 0.0f, 1.0f);
  return color;
}

std::string TrimAsciiWhitespace(std::string_view text) {
  size_t start = 0;
  while (start < text.size() &&
         std::isspace(static_cast<unsigned char>(text[start])) != 0) {
    ++start;
  }
  size_t end = text.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
    --end;
  }
  return std::string(text.substr(start, end - start));
}

std::string FoldAsciiLower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char ch : text) {
    out.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

}  // namespace

void DungeonRoomSelector::Draw() {
  // Legacy combined view - prefer using DrawRoomSelector() and
  // DrawEntranceSelector() separately via their own EditorPanels
  DrawRoomSelector();
}

void DungeonRoomSelector::DrawRoomSelector(
    RoomSelectionIntent single_click_intent) {
  DrawRoomSelectorInternal(single_click_intent, true);
}

void DungeonRoomSelector::DrawRoomBrowser(
    RoomSelectionIntent single_click_intent) {
  DrawRoomSelectorInternal(single_click_intent, false);
}

DungeonRoomSelector::RoomLabelCacheKey
DungeonRoomSelector::ComputeRoomLabelCacheKey() const {
  RoomLabelCacheKey key;
  key.rom = rom_;
  if (rom_ != nullptr) {
    key.rom_revision = rom_->object_tile_revision();
    key.rom_size = rom_->size();
  }
  key.project = project_;
  key.room_count =
      rooms_ ? static_cast<int>(rooms_->size()) : zelda3::kNumberOfRooms;
  if (project_ != nullptr) {
    key.project_opened = project_->project_opened();
    uint64_t h = kFnvOffsetBasis;
    h = MixLabelBucket(h, project_->resource_labels,
                       zelda3::kRoomOverrideLabelType);
    h = MixLabelBucket(h, project_->resource_labels, "room");
    h = MixLabelBucket(h, project_->resource_labels, kRoomGroupLabelType);
    h = MixLabelBucket(h, project_->resource_labels,
                       dungeon_project_labels::kDungeonGroupLabelType);
    h = MixLabelBucket(h, project_->resource_labels,
                       dungeon_project_labels::kDungeonGroupColorLabelType);
    const bool has_registry = project_->hack_manifest.HasProjectRegistry();
    h = MixHashValue(h, has_registry);
    if (has_registry) {
      const auto& dungeons =
          project_->hack_manifest.project_registry().dungeons;
      h = MixHashValue(h, dungeons.size());
      for (const auto& dungeon : dungeons) {
        h = MixHashString(h, dungeon.id);
        h = MixHashString(h, dungeon.name);
        h = MixHashValue(h, dungeon.rooms.size());
        for (const auto& room : dungeon.rooms) {
          h = MixHashValue(h, room.id);
          h = MixHashString(h, room.name);
        }
      }
    }
    key.project_labels_hash = h;
  }
  return key;
}

bool DungeonRoomSelector::EnsureRoomLabelCache() {
  const RoomLabelCacheKey key = ComputeRoomLabelCacheKey();
  if (room_label_cache_valid_ && key == room_label_cache_key_) {
    return false;
  }
  cached_room_labels_.clear();
  cached_room_labels_.reserve(std::max(0, key.room_count));
  for (int i = 0; i < key.room_count; ++i) {
    cached_room_labels_.push_back(
        dungeon_project_labels::GetRoomLabel(project_, i));
  }
  room_label_cache_key_ = key;
  room_label_cache_valid_ = true;
  room_filter_cache_dirty_ = true;
  ++room_label_cache_rebuilds_;
  return true;
}

const std::string& DungeonRoomSelector::GetCachedRoomLabel(int room_id) const {
  static const std::string kEmptyLabel;
  if (room_id >= 0 && room_id < static_cast<int>(cached_room_labels_.size())) {
    return cached_room_labels_[room_id];
  }
  return kEmptyLabel;
}

bool DungeonRoomSelector::RoomGroupSortKey::operator<(
    const RoomGroupSortKey& other) const {
  if (tier != other.tier) {
    return static_cast<uint8_t>(tier) < static_cast<uint8_t>(other.tier);
  }
  if (numeric_order != other.numeric_order) {
    return numeric_order < other.numeric_order;
  }
  if (folded_name != other.folded_name) {
    return folded_name < other.folded_name;
  }
  return raw_name < other.raw_name;
}

uint64_t DungeonRoomSelector::ComputeLoadedRoomBlocksetHash() const {
  uint64_t hash = kFnvOffsetBasis;
  if (rooms_ == nullptr) {
    return MixHashValue(hash, size_t{0});
  }
  const size_t count = rooms_->size();
  hash = MixHashValue(hash, count);
  for (size_t i = 0; i < count; ++i) {
    if (const auto* loaded = rooms_->GetIfLoaded(static_cast<int>(i))) {
      hash = MixHashValue(hash, i);
      hash = MixHashValue(hash, loaded->blockset());
    }
  }
  return hash;
}

std::optional<std::string> DungeonRoomSelector::FindProjectRoomGroup(
    int room_id) const {
  if (project_ == nullptr || room_id < 0) {
    return std::nullopt;
  }
  const auto type_it = project_->resource_labels.find(kRoomGroupLabelType);
  if (type_it == project_->resource_labels.end()) {
    return std::nullopt;
  }
  const auto room_it = type_it->second.find(std::to_string(room_id));
  if (room_it == type_it->second.end()) {
    return std::nullopt;
  }
  std::string trimmed = TrimAsciiWhitespace(room_it->second);
  if (trimmed.empty()) {
    return std::nullopt;
  }
  return trimmed;
}

DungeonRoomSelector::ResolvedRoomGroup DungeonRoomSelector::ResolveRoomGroup(
    int room_id, ImU32 fallback_accent_color) const {
  ResolvedRoomGroup resolved;
  resolved.accent_color = fallback_accent_color;

  size_t dungeon_index = 0;
  if (const auto* dungeon = dungeon_project_labels::FindDungeonForRoom(
          project_, room_id, &dungeon_index)) {
    resolved.sort_key.tier = RoomGroupTier::kRegisteredDungeon;
    resolved.sort_key.numeric_order = static_cast<int>(dungeon_index);
    resolved.state_key = absl::StrFormat("dungeon_%zu", dungeon_index);
    resolved.storage_key =
        dungeon_project_labels::FormatDungeonGroupStorageKey(*dungeon);
    resolved.name =
        dungeon_project_labels::GetDungeonGroupLabel(project_, *dungeon);
    resolved.is_dungeon_group = true;
    resolved.accent_color = dungeon_project_labels::GetDungeonGroupColor(
        project_, *dungeon, dungeon_index);
    resolved.has_custom_color = dungeon_project_labels::FindGroupColorOverride(
                                    project_, resolved.storage_key)
                                    .has_value();
    return resolved;
  }

  if (const auto raw_group = FindProjectRoomGroup(room_id);
      raw_group.has_value()) {
    resolved.storage_key = "room_group:" + *raw_group;
    resolved.state_key = resolved.storage_key;
    resolved.name = dungeon_project_labels::FindDungeonGroupOverride(
        project_, resolved.storage_key);
    if (resolved.name.empty()) {
      resolved.name = *raw_group;
    }
    resolved.sort_key.tier = RoomGroupTier::kProjectRoomGroup;
    resolved.sort_key.numeric_order = 0;
    resolved.sort_key.folded_name = FoldAsciiLower(resolved.name);
    resolved.sort_key.raw_name = *raw_group;
    resolved.is_room_group = true;
    if (const auto custom = dungeon_project_labels::FindGroupColorOverride(
            project_, resolved.storage_key);
        custom.has_value()) {
      resolved.accent_color = *custom;
      resolved.has_custom_color = true;
    }
    return resolved;
  }

  if (rooms_ != nullptr && room_id >= 0 &&
      room_id < static_cast<int>(rooms_->size())) {
    if (const auto* loaded_room = rooms_->GetIfLoaded(room_id)) {
      const uint8_t blockset = loaded_room->blockset();
      resolved.sort_key.tier = RoomGroupTier::kBlockset;
      resolved.sort_key.numeric_order = static_cast<int>(blockset);
      resolved.storage_key =
          dungeon_project_labels::FormatBlocksetGroupStorageKey(blockset);
      resolved.state_key = resolved.storage_key;
      resolved.name = GetBlocksetGroupName(blockset);
      if (const auto custom = dungeon_project_labels::FindGroupColorOverride(
              project_, resolved.storage_key);
          custom.has_value()) {
        resolved.accent_color = *custom;
        resolved.has_custom_color = true;
      }
      return resolved;
    }
  }

  resolved.sort_key.tier = RoomGroupTier::kUnloaded;
  resolved.sort_key.numeric_order = 255;
  resolved.storage_key = "blockset_FF";
  resolved.state_key = resolved.storage_key;
  resolved.name = "Unloaded";
  if (const auto custom = dungeon_project_labels::FindGroupColorOverride(
          project_, resolved.storage_key);
      custom.has_value()) {
    resolved.accent_color = *custom;
    resolved.has_custom_color = true;
  }
  return resolved;
}

void DungeonRoomSelector::RebuildRoomFilterCache() {
  EnsureRoomLabelCache();
  filtered_room_indices_.clear();
  const int room_count = static_cast<int>(cached_room_labels_.size());
  filtered_room_indices_.reserve(room_count);

  if (!room_filter_.IsActive()) {
    for (int i = 0; i < room_count; ++i) {
      filtered_room_indices_.push_back(i);
    }
    ++room_filter_cache_rebuilds_;
    return;
  }

  for (int i = 0; i < room_count; ++i) {
    const ResolvedRoomGroup group = ResolveRoomGroup(i);
    const std::string filter_haystack = absl::StrFormat(
        "%03X 0x%03X %s %s", i, i, cached_room_labels_[i], group.name);
    if (room_filter_.PassFilter(filter_haystack.c_str())) {
      filtered_room_indices_.push_back(i);
    }
  }
  ++room_filter_cache_rebuilds_;
}

void DungeonRoomSelector::DrawRoomSelectorInternal(
    RoomSelectionIntent single_click_intent, bool show_room_id_input) {
  if (!rom_ || !rom_->is_loaded()) {
    ImGui::Text(tr("ROM not loaded"));
    return;
  }

  if (show_room_id_input) {
    const int room_count =
        rooms_ ? static_cast<int>(rooms_->size()) : zelda3::kNumberOfRooms;
    if (gui::InputHexWord("Room ID", &current_room_id_, gui::ScaledPx(50.f),
                          true)) {
      if (current_room_id_ >= room_count) {
        current_room_id_ = static_cast<uint16_t>(room_count - 1);
      }

      // Publish selection changed event
      if (auto* bus = ContentRegistry::Context::event_bus()) {
        bus->Publish(SelectionChangedEvent::CreateSingle("dungeon_room",
                                                         current_room_id_));
      }

      // Callback support
      if (room_selected_callback_) {
        room_selected_callback_(current_room_id_);
      }
    }
    ImGui::Separator();
  }

  const float hover_btn_size = ImGui::GetFrameHeight();
  const float filter_spacing = ImGui::GetStyle().ItemSpacing.x;
  const bool has_room_filter = room_filter_.IsActive();
  const float clear_room_w =
      has_room_filter ? (hover_btn_size + ImGui::GetStyle().ItemInnerSpacing.x)
                      : 0.0f;
  ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x -
                                             hover_btn_size - filter_spacing -
                                             clear_room_w));
  if (focus_room_filter_) {
    ImGui::SetKeyboardFocusHere();
    focus_room_filter_ = false;
  }
  room_filter_.DrawWithHint("##RoomFilter", tr("Filter room, group, or ID..."));
  if (has_room_filter && ImGui::IsItemActive() &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    room_filter_.Clear();
    room_filter_cache_dirty_ = true;
  }
  if (has_room_filter) {
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (gui::SmallIconButton(ICON_MD_CLEAR "##ClearRoomFilter")) {
      room_filter_.Clear();
      room_filter_cache_dirty_ = true;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Clear room filter"));
    }
  }
  ImGui::SameLine();
  if (gui::SmallIconButton(show_hover_details_
                               ? ICON_MD_VISIBILITY "##RoomHoverDetails"
                               : ICON_MD_VISIBILITY_OFF "##RoomHoverDetails")) {
    show_hover_details_ = !show_hover_details_;
  }
  gui::AutoRegisterLastItem("button", "room_hover_details_toggle",
                            "Toggle room hover preview (hold Alt to peek)");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "%s",
        show_hover_details_
            ? tr("Room hover preview: ON (click to hide; hold Alt to peek)")
            : tr("Room hover preview: OFF (click to enable, or hold Alt to "
                 "peek)"));
  }

  // View mode toggle
  if (ImGui::SmallButton(view_mode_ == kViewList ? ICON_MD_LIST " List"
                                                 : ICON_MD_FOLDER " Grouped")) {
    view_mode_ = (view_mode_ == kViewList) ? kViewGrouped : kViewList;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(tr("Toggle between flat list and dungeon-grouped view"));
  }

  const bool labels_rebuilt = EnsureRoomLabelCache();
  const std::string_view current_filter(room_filter_.InputBuf);
  const uint64_t group_state_hash =
      room_filter_.IsActive() ? ComputeLoadedRoomBlocksetHash() : 0;
  if (labels_rebuilt || room_filter_cache_dirty_ ||
      current_filter != last_room_filter_ ||
      (room_filter_.IsActive() &&
       group_state_hash != last_filter_group_state_hash_)) {
    last_room_filter_.assign(current_filter);
    last_filter_group_state_hash_ = group_state_hash;
    room_filter_cache_dirty_ = false;
    RebuildRoomFilterCache();
  }

  // Increase row height on touch devices for easier tapping
  const bool is_touch = gui::LayoutHelpers::IsTouchDevice();
  std::optional<gui::StyleVarGuard> touch_pad_guard;
  if (is_touch) {
    float touch_pad = std::max(
        6.0f, (gui::LayoutHelpers::GetMinTouchTarget() - ImGui::GetFontSize()) *
                  0.5f);
    touch_pad_guard.emplace(ImGuiStyleVar_CellPadding,
                            ImVec2(ImGui::GetStyle().CellPadding.x, touch_pad));
  }

  // Dispatch to appropriate view mode
  if (filtered_room_indices_.empty() && room_filter_.IsActive()) {
    ImGui::Spacing();
    ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No rooms match \"%s\"",
                        room_filter_.InputBuf);
    if (ImGui::SmallButton(ICON_MD_CLEAR
                           " Clear filter##ClearRoomFilterEmpty")) {
      room_filter_.Clear();
      room_filter_cache_dirty_ = true;
    }
    gui::AutoRegisterLastItem("button", "clear_room_filter",
                              "Clear active dungeon room filter");
    DrawRenamePopups();
    return;
  }

  if (view_mode_ == kViewGrouped) {
    DrawGroupedRoomList(single_click_intent);
    return;
  }

  // === Flat list view (original) ===
  if (ImGui::BeginTable("RoomList", 2,
                        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Borders |
                            ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable)) {
    float id_col_w = 0.0f;
    {
      gui::ScopedTabularFont tabular_font;
      id_col_w = std::max(ImGui::GetFrameHeight() * 1.8f,
                          ImGui::CalcTextSize("0000").x +
                              ImGui::GetStyle().CellPadding.x * 2.0f);
    }
    ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, id_col_w);
    ImGui::TableSetupColumn("Name");
    ImGui::TableHeadersRow();

    int pending_row = -1;
    if (pending_scroll_room_id_ >= 0) {
      for (int idx = 0; idx < static_cast<int>(filtered_room_indices_.size());
           ++idx) {
        if (filtered_room_indices_[idx] == pending_scroll_room_id_) {
          pending_row = idx;
          break;
        }
      }
    }

    // Use ImGuiListClipper for virtualized rendering
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(filtered_room_indices_.size()));
    if (pending_row >= 0) {
      clipper.IncludeItemByIndex(pending_row);
    }

    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        int room_id = filtered_room_indices_[row];
        const std::string& display_name = GetCachedRoomLabel(room_id);

        ImGui::TableNextRow();
        ImGui::TableNextColumn();

        char label[32];
        snprintf(label, sizeof(label), "%03X", room_id);
        bool row_activated = false;
        {
          gui::ScopedTabularFont tabular_font;
          row_activated =
              ImGui::Selectable(label, current_room_id_ == room_id,
                                ImGuiSelectableFlags_SpanAllColumns |
                                    ImGuiSelectableFlags_AllowDoubleClick);
        }
        if (row_activated) {
          current_room_id_ = room_id;

          // Publish selection changed event
          if (auto* bus = ContentRegistry::Context::event_bus()) {
            bus->Publish(
                SelectionChangedEvent::CreateSingle("dungeon_room", room_id));
          }

          if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            if (room_intent_callback_) {
              room_intent_callback_(room_id,
                                    RoomSelectionIntent::kOpenStandalone);
            } else if (room_selected_callback_) {
              room_selected_callback_(room_id);
            }
          } else {
            if (room_intent_callback_) {
              room_intent_callback_(room_id, single_click_intent);
            } else if (room_selected_callback_) {
              room_selected_callback_(room_id);
            }
          }
        }
        if (pending_scroll_room_id_ == room_id) {
          ImGui::SetScrollHereY(0.5f);
          pending_scroll_room_id_ = -1;
        }

        // Context menu
        DrawRoomRowContextMenu(room_id, display_name);

        // Tooltip with room name and thumbnail
        if (ImGui::IsItemHovered()) {
          DrawRoomHoverTooltip(room_id, display_name);
        }

        ImGui::TableNextColumn();
        ImGui::TextUnformatted(display_name.c_str());
      }
    }

    ImGui::EndTable();
  }
  DrawRenamePopups();
}

void DungeonRoomSelector::RebuildEntranceFilterCache() {
  constexpr int kNumSpawnPoints = zelda3::kNumDungeonSpawnPoints;
  int active_entrances = zelda3::kNumRegularDungeonEntrances;
  if (rom_ && rom_->is_loaded()) {
    if (auto layout = zelda3::ResolveEntranceLayout(
            rom_->vector(), zelda3::EntranceLayoutAccess::kInspect);
        layout.ok()) {
      active_entrances = zelda3::ActiveRegularEntranceCount(*layout);
    }
  }
  const int kTotalEntries = kNumSpawnPoints + active_entrances;

  filtered_entrance_indices_.clear();
  filtered_entrance_indices_.reserve(kTotalEntries);

  for (int i = 0; i < kTotalEntries; i++) {
    std::string display_name;

    if (i < kNumSpawnPoints) {
      display_name = absl::StrFormat("Spawn Point %d", i);
    } else {
      int entrance_id = i - kNumSpawnPoints;
      if (entrance_id < active_entrances) {
        display_name = dungeon_project_labels::GetEntranceLabel(
            project_, entrance_id, entrances_ ? (*entrances_)[i].room_ : -1);
      } else {
        display_name = absl::StrFormat("Unknown Entrance %d", i);
      }
    }

    int room_id = 0;
    if (i < kNumSpawnPoints && spawn_points_) {
      room_id = (*spawn_points_)[i].room_id;
    } else if (entrances_ && i < static_cast<int>(entrances_->size())) {
      room_id = (*entrances_)[i].room_;
    }

    char filter_text[256];
    snprintf(filter_text, sizeof(filter_text), "%s %03X", display_name.c_str(),
             room_id);

    if (entrance_filter_.PassFilter(filter_text)) {
      filtered_entrance_indices_.push_back(i);
    }
  }
}

void DungeonRoomSelector::DrawEntranceSelector() {
  DrawEntranceSelectorInternal(true);
}

void DungeonRoomSelector::DrawEntranceBrowser() {
  DrawEntranceSelectorInternal(false);
}

void DungeonRoomSelector::DrawEntranceSelectorInternal(bool show_properties) {
  if (!rom_ || !rom_->is_loaded()) {
    ImGui::Text(tr("ROM not loaded"));
    return;
  }

  if (!entrances_) {
    ImGui::Text(tr("Entrances not loaded"));
    return;
  }

  if (show_properties) {
    if (current_entrance_id_ < 0 ||
        current_entrance_id_ >= static_cast<int>(entrances_->size())) {
      current_entrance_id_ = 0;
    }
    auto& current_entrance = (*entrances_)[current_entrance_id_];
    const bool properties_editable =
        CanEditDungeonEntrance(current_entrance_id_, current_entrance);
    bool changed = false;

    // Keep the full property editor in the standalone entrance panel.
    if (!properties_editable) {
      ImGui::TextWrapped(tr(kDungeonSpawnReadOnlyReason));
    }
    {
      gui::DisabledScope disable_props(!properties_editable);
      if (ImGui::BeginTable("EntranceProps", 4, ImGuiTableFlags_Borders)) {
        ImGui::TableSetupColumn("Core", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Position", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Camera", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Scroll", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        {
          gui::ScopedTabularFont tabular_font;
          ImGui::Text(tr("Entr ID: %04X"), current_entrance.entrance_id_);
        }
        changed |= gui::InputHexWord("Room ID", &current_entrance.room_);
        changed |= gui::InputHexByte("Dungeon", &current_entrance.dungeon_id_);
        changed |= gui::InputHexByte("Music", &current_entrance.music_);

        ImGui::TableNextColumn();
        changed |= gui::InputHexWord("Player X", &current_entrance.x_position_);
        changed |= gui::InputHexWord("Player Y", &current_entrance.y_position_);
        changed |= gui::InputHexByte("Blockset", &current_entrance.blockset_);
        changed |= gui::InputHexByte("Floor", &current_entrance.floor_);

        ImGui::TableNextColumn();
        changed |=
            gui::InputHexWord("Cam Trg X", &current_entrance.camera_trigger_x_);
        changed |=
            gui::InputHexWord("Cam Trg Y", &current_entrance.camera_trigger_y_);
        changed |= gui::InputHexWord("Exit", &current_entrance.exit_);

        ImGui::TableNextColumn();
        changed |= gui::InputHexWord("Scroll X", &current_entrance.camera_x_);
        changed |= gui::InputHexWord("Scroll Y", &current_entrance.camera_y_);

        ImGui::EndTable();
      }
    }

    ImGui::Separator();
    if (ImGui::CollapsingHeader(tr("Camera Boundaries"))) {
      const float byte_w =
          std::max(ImGui::GetFrameHeight() * 1.6f,
                   ImGui::CalcTextSize("00").x +
                       ImGui::GetStyle().FramePadding.x * 2.5f);
      ImGui::Text(tr("                North   East    South   West"));
      gui::DisabledScope disable_bounds(!properties_editable);
      ImGui::Text(tr("Quadrant      "));
      SameLine();
      changed |= gui::InputHexByte(
          "##QN", &current_entrance.camera_boundary_qn_, byte_w);
      SameLine();
      changed |= gui::InputHexByte(
          "##QE", &current_entrance.camera_boundary_qe_, byte_w);
      SameLine();
      changed |= gui::InputHexByte(
          "##QS", &current_entrance.camera_boundary_qs_, byte_w);
      SameLine();
      changed |= gui::InputHexByte(
          "##QW", &current_entrance.camera_boundary_qw_, byte_w);

      ImGui::Text(tr("Full Room     "));
      SameLine();
      changed |= gui::InputHexByte(
          "##FN", &current_entrance.camera_boundary_fn_, byte_w);
      SameLine();
      changed |= gui::InputHexByte(
          "##FE", &current_entrance.camera_boundary_fe_, byte_w);
      SameLine();
      changed |= gui::InputHexByte(
          "##FS", &current_entrance.camera_boundary_fs_, byte_w);
      SameLine();
      changed |= gui::InputHexByte(
          "##FW", &current_entrance.camera_boundary_fw_, byte_w);
    }
    MarkDungeonEntranceDirtyIfEditable(current_entrance_id_, current_entrance,
                                       changed);
    ImGui::Separator();
  }

  const bool has_entrance_filter = entrance_filter_.IsActive();
  const float clear_ent_w =
      has_entrance_filter
          ? (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x)
          : 0.0f;
  ImGui::SetNextItemWidth(
      std::max(1.0f, ImGui::GetContentRegionAvail().x - clear_ent_w));
  entrance_filter_.DrawWithHint("##EntranceFilter",
                                tr("Filter entrance name or room ID..."));
  if (has_entrance_filter) {
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (gui::SmallIconButton(ICON_MD_CLEAR "##ClearEntranceFilter")) {
      entrance_filter_.Clear();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Clear entrance filter"));
    }
  }

  // Target-room ownership can change while the filter text stays the same.
  std::string current_filter(entrance_filter_.InputBuf);
  last_entrance_filter_ = current_filter;
  RebuildEntranceFilterCache();

  if (filtered_entrance_indices_.empty() && entrance_filter_.IsActive()) {
    ImGui::Spacing();
    ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No entrances match \"%s\"",
                        entrance_filter_.InputBuf);
    if (ImGui::SmallButton(ICON_MD_CLEAR
                           " Clear filter##ClearEntranceFilterEmpty")) {
      entrance_filter_.Clear();
    }
    gui::AutoRegisterLastItem("button", "clear_entrance_filter",
                              "Clear active dungeon entrance filter");
    DrawRenamePopups();
    return;
  }

  constexpr int kNumSpawnPoints = zelda3::kNumDungeonSpawnPoints;

  if (ImGui::BeginTable("EntranceList", 3,
                        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Borders |
                            ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable)) {
    float ent_id_col_w = 0.0f;
    float ent_room_col_w = 0.0f;
    {
      gui::ScopedTabularFont tabular_font;
      const float cell_pad = ImGui::GetStyle().CellPadding.x * 2.0f;
      ent_id_col_w = std::max(ImGui::GetFrameHeight() * 1.5f,
                              ImGui::CalcTextSize("E00").x + cell_pad);
      ent_room_col_w = std::max(ImGui::GetFrameHeight() * 1.8f,
                                ImGui::CalcTextSize("Room").x + cell_pad);
    }
    ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed,
                            ent_id_col_w);
    ImGui::TableSetupColumn("Room", ImGuiTableColumnFlags_WidthFixed,
                            ent_room_col_w);
    ImGui::TableSetupColumn("Name");
    ImGui::TableHeadersRow();

    // Use ImGuiListClipper for virtualized rendering
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(filtered_entrance_indices_.size()));

    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        int i = filtered_entrance_indices_[row];
        std::string display_name;

        if (i < kNumSpawnPoints) {
          display_name = absl::StrFormat("Spawn Point %d", i);
        } else {
          int entrance_id = i - kNumSpawnPoints;
          display_name = dungeon_project_labels::GetEntranceLabel(
              project_, entrance_id, (*entrances_)[i].room_);
        }

        int room_id = 0;
        if (i < kNumSpawnPoints && spawn_points_) {
          room_id = (*spawn_points_)[i].room_id;
        } else if (i < static_cast<int>(entrances_->size())) {
          room_id = (*entrances_)[i].room_;
        }

        ImGui::TableNextRow();
        ImGui::TableNextColumn();

        char label[32];
        snprintf(label, sizeof(label), "%c%02X",
                 i < kNumSpawnPoints ? 'S' : 'E',
                 i < kNumSpawnPoints ? i : i - kNumSpawnPoints);
        bool row_selected = false;
        {
          gui::ScopedTabularFont tabular_font;
          row_selected = ImGui::Selectable(label, current_entrance_id_ == i,
                                           ImGuiSelectableFlags_SpanAllColumns);
        }
        if (row_selected) {
          current_entrance_id_ = i;
          if (i < static_cast<int>(entrances_->size())) {
            // Publish selection changed event
            if (auto* bus = ContentRegistry::Context::event_bus()) {
              bus->Publish(
                  SelectionChangedEvent::CreateSingle("dungeon_entrance", i));
            }

            // Legacy callback support
            if (entrance_selected_callback_) {
              entrance_selected_callback_(i);
            } else if (room_selected_callback_) {
              room_selected_callback_(room_id);
            }
          }
        }

        ImGui::TableNextColumn();
        {
          gui::ScopedTabularFont tabular_font;
          ImGui::Text("%03X", room_id);
        }

        ImGui::TableNextColumn();
        ImGui::TextUnformatted(display_name.c_str());
      }
    }

    ImGui::EndTable();
  }
  DrawRenamePopups();
}

}  // namespace yaze::editor

// ============================================================================
// Grouped view + Blockset group name helper (appended)
// ============================================================================

namespace yaze::editor {

const char* DungeonRoomSelector::GetBlocksetGroupName(uint8_t blockset) {
  // ALttP blockset -> dungeon name mapping (vanilla ROM)
  switch (blockset) {
    case 0:
      return "Hyrule Castle";
    case 1:
      return "Eastern Palace";
    case 2:
      return "Desert Palace";
    case 3:
      return "Tower of Hera";
    case 4:
      return "Agahnim's Tower";
    case 5:
      return "Palace of Darkness";
    case 6:
      return "Swamp Palace";
    case 7:
      return "Skull Woods";
    case 8:
      return "Thieves' Town";
    case 9:
      return "Ice Palace";
    case 10:
      return "Misery Mire";
    case 11:
      return "Turtle Rock";
    case 12:
      return "Ganon's Tower";
    case 13:
      return "Cave";
    case 14:
      return "Sanctuary / Church";
    case 15:
      return "Houses / Interior";
    case 16:
      return "Shops";
    case 17:
      return "Fairy Fountain";
    case 18:
      return "Underground";
    case 19:
      return "Master Sword";
    case 20:
      return "Fortune Teller";
    case 21:
      return "Tower (Ganon)";
    case 22:
      return "Chris Houlihan";
    case 23:
      return "Links House";
    case 24:
      return "Tomb";
    default:
      return "Unknown";
  }
}

void DungeonRoomSelector::DrawRoomRowContextMenu(
    int room_id, const std::string& display_name) {
  const std::string popup_id = absl::StrFormat("##RoomCtx_%d", room_id);
  if (!ImGui::BeginPopupContextItem(popup_id.c_str())) {
    return;
  }

  if (ImGui::MenuItem(ICON_MD_ARROW_FORWARD " Open in Workbench")) {
    current_room_id_ = room_id;
    if (room_intent_callback_) {
      room_intent_callback_(room_id, RoomSelectionIntent::kFocusInWorkbench);
    } else if (room_selected_callback_) {
      room_selected_callback_(room_id);
    }
  }
  if (ImGui::MenuItem(ICON_MD_OPEN_IN_NEW " Open as Panel")) {
    current_room_id_ = room_id;
    if (room_intent_callback_) {
      room_intent_callback_(room_id, RoomSelectionIntent::kOpenStandalone);
    } else if (room_selected_callback_) {
      room_selected_callback_(room_id);
    }
  }
  if (history_callback_ && ImGui::MenuItem(ICON_MD_HISTORY " History..."))
    history_callback_(room_id);
  ImGui::Separator();
  if (ImGui::MenuItem(ICON_MD_CONTENT_COPY " Copy Room ID")) {
    ImGui::SetClipboardText(absl::StrFormat("0x%03X", room_id).c_str());
  }
  if (ImGui::MenuItem(ICON_MD_CONTENT_COPY " Copy Room Name")) {
    ImGui::SetClipboardText(display_name.c_str());
  }
  if (room_label_edit_callback_ && project_ != nullptr) {
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_MD_EDIT " Rename Room...")) {
      pending_room_rename_id_ = room_id;
      snprintf(room_rename_buffer_, sizeof(room_rename_buffer_), "%s",
               display_name.c_str());
      room_rename_error_.clear();
      open_room_rename_popup_ = true;
    }
    if (dungeon_project_labels::HasCustomRoomLabel(project_, room_id)) {
      if (ImGui::MenuItem(ICON_MD_RESTORE " Reset Room Name")) {
        const auto st = room_label_edit_callback_(room_id, std::nullopt);
        if (st.ok()) {
          InvalidateRoomLabelCache();
        }
      }
    }
  }
  std::vector<gui::MenuItemSpec> ownership;
  ownership_menu_.Append(project_, room_id, ownership);
  gui::RenderMenuItems(ownership);
  ImGui::EndPopup();
}

void DungeonRoomSelector::DrawRenamePopups() {
  ownership_menu_.DrawNewDungeonPopup();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (open_group_rename_popup_) {
    ImGui::OpenPopup("##SelectorRenameGroupModal");
    open_group_rename_popup_ = false;
  }
  if (ImGui::BeginPopup("##SelectorRenameGroupModal")) {
    const auto apply = [&](std::optional<std::string> label) {
      const absl::Status status =
          group_label_edit_callback_
              ? group_label_edit_callback_(pending_group_rename_key_,
                                           std::move(label))
              : absl::FailedPreconditionError("Group names are read-only");
      if (status.ok()) {
        InvalidateRoomLabelCache();
        ImGui::CloseCurrentPopup();
      } else {
        group_rename_error_ = std::string(status.message());
      }
    };
    ImGui::TextUnformatted(ICON_MD_EDIT " Rename Dungeon Group");
    ImGui::Separator();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
    const bool enter = ImGui::InputText(
        "##GroupNameInput", group_rename_buffer_, sizeof(group_rename_buffer_),
        ImGuiInputTextFlags_EnterReturnsTrue);
    const bool valid = group_rename_buffer_[0] != '\0';
    {
      gui::DisabledScope disable_save(!valid);
      if (ImGui::Button(ICON_MD_SAVE " Save") || (valid && enter)) {
        apply(std::string(group_rename_buffer_));
      }
    }
    if (dungeon_project_labels::HasCustomDungeonGroupLabel(
            project_, pending_group_rename_key_)) {
      ImGui::SameLine();
      if (ImGui::Button(ICON_MD_RESTORE " Reset")) {
        apply(std::nullopt);
      }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_CANCEL " Cancel")) {
      ImGui::CloseCurrentPopup();
    }
    if (!group_rename_error_.empty()) {
      ImGui::TextColored(theme.agent.status_error, "%s",
                         group_rename_error_.c_str());
    }
    ImGui::EndPopup();
  }

  if (open_room_rename_popup_) {
    ImGui::OpenPopup("##SelectorRenameRoomModal");
    open_room_rename_popup_ = false;
  }
  if (ImGui::BeginPopup("##SelectorRenameRoomModal")) {
    const auto apply = [&](std::optional<std::string> label) {
      const absl::Status status =
          room_label_edit_callback_
              ? room_label_edit_callback_(pending_room_rename_id_,
                                          std::move(label))
              : absl::FailedPreconditionError("Room names are read-only");
      if (status.ok()) {
        InvalidateRoomLabelCache();
        ImGui::CloseCurrentPopup();
      } else {
        room_rename_error_ = std::string(status.message());
      }
    };
    ImGui::Text(ICON_MD_EDIT " Rename Room 0x%03X", pending_room_rename_id_);
    ImGui::Separator();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
    const bool enter = ImGui::InputText(
        "##RoomSelectorNameInput", room_rename_buffer_,
        sizeof(room_rename_buffer_), ImGuiInputTextFlags_EnterReturnsTrue);
    const bool valid = room_rename_buffer_[0] != '\0';
    {
      gui::DisabledScope disable_save(!valid);
      if (ImGui::Button(ICON_MD_SAVE " Save") || (valid && enter)) {
        apply(std::string(room_rename_buffer_));
      }
    }
    if (dungeon_project_labels::HasCustomRoomLabel(project_,
                                                   pending_room_rename_id_)) {
      ImGui::SameLine();
      if (ImGui::Button(ICON_MD_RESTORE " Reset")) {
        apply(std::nullopt);
      }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_CANCEL " Cancel")) {
      ImGui::CloseCurrentPopup();
    }
    if (!room_rename_error_.empty()) {
      ImGui::TextColored(theme.agent.status_error, "%s",
                         room_rename_error_.c_str());
    }
    ImGui::EndPopup();
  }
}

void DungeonRoomSelector::DrawGroupedRoomList(
    RoomSelectionIntent single_click_intent) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 muted_category_color =
      ImGui::ColorConvertFloat4ToU32(theme.text_secondary);

  struct GroupInfo {
    RoomGroupTier tier = RoomGroupTier::kUnloaded;
    std::string state_key;
    std::string name;
    std::string storage_key;
    bool is_dungeon_group = false;
    bool is_room_group = false;
    ImU32 accent_color = 0;
    bool has_custom_color = false;
    std::vector<int> room_ids;
  };
  std::map<RoomGroupSortKey, GroupInfo> groups;

  for (int room_id : filtered_room_indices_) {
    const ResolvedRoomGroup resolved =
        ResolveRoomGroup(room_id, muted_category_color);
    auto& g = groups[resolved.sort_key];
    if (g.room_ids.empty()) {
      g.tier = resolved.sort_key.tier;
      g.state_key = resolved.state_key;
      g.name = resolved.name;
      g.storage_key = resolved.storage_key;
      g.is_dungeon_group = resolved.is_dungeon_group;
      g.is_room_group = resolved.is_room_group;
      g.accent_color = resolved.accent_color;
      g.has_custom_color = resolved.has_custom_color;
    }
    g.room_ids.push_back(room_id);
  }

  // Draw as scrollable child with collapsible tree nodes
  if (ImGui::BeginChild("##GroupedRoomList", ImVec2(0, 0), ImGuiChildFlags_None,
                        ImGuiWindowFlags_None)) {
    const float font = ImGui::GetFontSize();
    const float accent_w = std::max(3.0f, font * 0.25f);
    const float badge_size = std::max(8.0f, font * 0.65f);
    const int expand_request = group_expand_all_request_;
    group_expand_all_request_ = 0;

    for (auto& [sort_key, group] : groups) {
      const char* group_icon =
          group.is_dungeon_group
              ? ICON_MD_CASTLE
              : (group.is_room_group ? ICON_MD_FOLDER
                                     : (group.tier == RoomGroupTier::kUnloaded
                                            ? ICON_MD_CLOUD_OFF
                                            : ICON_MD_FOLDER_OPEN));
      const std::string header =
          absl::StrFormat("  %s %s (%zu)##grp_%s", group_icon, group.name,
                          group.room_ids.size(), group.state_key);

      if (expand_request != 0) {
        ImGui::SetNextItemOpen(expand_request > 0, ImGuiCond_Always);
      } else if (const auto it = group_open_override_.find(group.state_key);
                 it != group_open_override_.end()) {
        ImGui::SetNextItemOpen(it->second, ImGuiCond_Always);
        group_open_override_.erase(it);
      } else {
        const bool has_current =
            std::find(group.room_ids.begin(), group.room_ids.end(),
                      static_cast<int>(current_room_id_)) !=
            group.room_ids.end();
        if (has_current) {
          ImGui::SetNextItemOpen(
              true,
              pending_scroll_room_id_ == static_cast<int>(current_room_id_)
                  ? ImGuiCond_Always
                  : ImGuiCond_Once);
        }
      }

      const ImVec4 accent_vec =
          ImGui::ColorConvertU32ToFloat4(group.accent_color);
      const bool light_surface = gui::RelativeLuminance(theme.surface) > 0.45f;
      const bool tint_header = group.is_dungeon_group || group.has_custom_color;
      std::optional<gui::StyleColorGuard> header_guard;
      if (tint_header) {
        header_guard.emplace(std::initializer_list<gui::StyleColorGuard::Entry>{
            {ImGuiCol_Header,
             WithAlpha(accent_vec, light_surface ? 0.18f : 0.22f)},
            {ImGuiCol_HeaderHovered,
             WithAlpha(accent_vec, light_surface ? 0.28f : 0.34f)},
            {ImGuiCol_HeaderActive,
             WithAlpha(accent_vec, light_surface ? 0.38f : 0.46f)},
        });
      }

      const bool open = ImGui::CollapsingHeader(header.c_str());
      const ImVec2 hdr_min = ImGui::GetItemRectMin();
      const ImVec2 hdr_max = ImGui::GetItemRectMax();
      {
        gui::AutoWidgetScope scope("Dungeon/RoomSelector");
        gui::AutoRegisterLastItem("collapsing_header",
                                  absl::StrFormat("group_%s", group.state_key),
                                  group.name);
      }

      // Draw crisp matrix color accent bar & swatch badge for dungeon groups
      // (and custom-colored categories), vs muted hairline for plain blocksets.
      ImDrawList* draw_list = ImGui::GetWindowDrawList();
      if (draw_list != nullptr) {
        const ImU32 bar_col =
            tint_header ? group.accent_color
                        : ImGui::GetColorU32(WithAlpha(accent_vec, 0.35f));
        draw_list->AddRectFilled(
            hdr_min, ImVec2(hdr_min.x + accent_w, hdr_max.y), bar_col, 1.0f);
        if (tint_header && (hdr_max.x - hdr_min.x) > font * 6.0f) {
          const float pad_x = std::max(6.0f, font * 0.45f);
          const float badge_y =
              hdr_min.y + ((hdr_max.y - hdr_min.y) - badge_size) * 0.5f;
          const ImVec2 b_min(hdr_max.x - pad_x - badge_size, badge_y);
          const ImVec2 b_max(hdr_max.x - pad_x, badge_y + badge_size);
          draw_list->AddRectFilled(b_min, b_max, group.accent_color, 2.0f);
          draw_list->AddRect(
              b_min, b_max,
              ImGui::GetColorU32(theme.text_primary.WithAlpha(0.35f)), 2.0f);
        }
      }

      // Right-click context menu on dungeon group / room group / blockset
      // category header.
      const std::string hdr_ctx_id =
          absl::StrFormat("##GroupHdrCtx_%s", group.state_key);
      if (ImGui::BeginPopupContextItem(hdr_ctx_id.c_str())) {
        if (!group.room_ids.empty() &&
            ImGui::MenuItem(ICON_MD_LOGIN " Open First Room")) {
          const int first_room = group.room_ids.front();
          current_room_id_ = first_room;
          if (room_intent_callback_) {
            room_intent_callback_(first_room, single_click_intent);
          } else if (room_selected_callback_) {
            room_selected_callback_(first_room);
          }
        }
        if ((group.is_dungeon_group || group.is_room_group) &&
            group_label_edit_callback_ && project_ != nullptr) {
          if (ImGui::MenuItem(ICON_MD_EDIT " Rename Group...")) {
            pending_group_rename_key_ = group.storage_key;
            snprintf(group_rename_buffer_, sizeof(group_rename_buffer_), "%s",
                     group.name.c_str());
            group_rename_error_.clear();
            open_group_rename_popup_ = true;
          }
          if (dungeon_project_labels::HasCustomDungeonGroupLabel(
                  project_, group.storage_key)) {
            if (ImGui::MenuItem(ICON_MD_RESTORE " Reset Group Name")) {
              const auto st =
                  group_label_edit_callback_(group.storage_key, std::nullopt);
              if (st.ok()) {
                InvalidateRoomLabelCache();
              }
            }
          }
        }
        if (ImGui::BeginMenu(ICON_MD_PALETTE " Group Color")) {
          const bool can_edit_color =
              group_color_edit_callback_ && project_ != nullptr;
          if (!can_edit_color) {
            ImGui::TextDisabled(tr("Open a project to save custom colors"));
          } else {
            const auto& palette =
                dungeon_project_labels::DungeonMatrixGroupPalette();
            const float swatch_btn =
                std::max(16.0f, ImGui::GetFrameHeight() * 0.9f);
            for (size_t i = 0; i < palette.size(); ++i) {
              if (i % 8 != 0) {
                ImGui::SameLine();
              }
              const ImVec4 c = ImGui::ColorConvertU32ToFloat4(palette[i]);
              gui::IdScope swatch_scope(static_cast<int>(i));
              if (ImGui::ColorButton("##MatrixColor", c,
                                     ImGuiColorEditFlags_NoTooltip,
                                     ImVec2(swatch_btn, swatch_btn))) {
                const auto st =
                    group_color_edit_callback_(group.storage_key, palette[i]);
                if (st.ok()) {
                  InvalidateRoomLabelCache();
                }
              }
            }
            ImGui::Separator();
            static float picker_rgb[3] = {0.25f, 0.66f, 0.63f};
            static std::string picker_key;
            if (picker_key != group.storage_key) {
              picker_key = group.storage_key;
              picker_rgb[0] = accent_vec.x;
              picker_rgb[1] = accent_vec.y;
              picker_rgb[2] = accent_vec.z;
            }
            ImGui::SetNextItemWidth(font * 8.0f);
            ImGui::ColorEdit3("##CustomGroupColor", picker_rgb,
                              ImGuiColorEditFlags_NoInputs);
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("Apply"))) {
              const gui::Color picked_color{picker_rgb[0], picker_rgb[1],
                                            picker_rgb[2], 1.0f};
              const ImU32 custom_col =
                  dungeon_project_labels::ColorToPackedU32(picked_color);
              const auto st =
                  group_color_edit_callback_(group.storage_key, custom_col);
              if (st.ok()) {
                InvalidateRoomLabelCache();
              }
            }
            if (group.has_custom_color) {
              if (ImGui::MenuItem(ICON_MD_RESTORE " Reset Default Color")) {
                const auto st =
                    group_color_edit_callback_(group.storage_key, std::nullopt);
                if (st.ok()) {
                  InvalidateRoomLabelCache();
                }
              }
            }
          }
          ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(open ? ICON_MD_UNFOLD_LESS " Collapse Group"
                                 : ICON_MD_UNFOLD_MORE " Expand Group")) {
          group_open_override_[group.state_key] = !open;
        }
        if (ImGui::MenuItem(ICON_MD_UNFOLD_MORE " Expand All Groups")) {
          group_expand_all_request_ = 1;
        }
        if (ImGui::MenuItem(ICON_MD_UNFOLD_LESS " Collapse All Groups")) {
          group_expand_all_request_ = -1;
        }
        ImGui::EndPopup();
      }

      if (open) {
        for (int room_id : group.room_ids) {
          const std::string& display_name = GetCachedRoomLabel(room_id);
          const std::string label =
              absl::StrFormat("%03X  %s##r%d", room_id, display_name, room_id);

          const bool is_current = current_room_id_ == room_id;
          if (ImGui::Selectable(label.c_str(), is_current,
                                ImGuiSelectableFlags_AllowDoubleClick)) {
            current_room_id_ = room_id;

            if (auto* bus = ContentRegistry::Context::event_bus()) {
              bus->Publish(
                  SelectionChangedEvent::CreateSingle("dungeon_room", room_id));
            }

            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
              if (room_intent_callback_) {
                room_intent_callback_(room_id,
                                      RoomSelectionIntent::kOpenStandalone);
              } else if (room_selected_callback_) {
                room_selected_callback_(room_id);
              }
            } else {
              if (room_intent_callback_) {
                room_intent_callback_(room_id, single_click_intent);
              } else if (room_selected_callback_) {
                room_selected_callback_(room_id);
              }
            }
          }
          {
            gui::AutoWidgetScope scope("Dungeon/RoomSelector");
            gui::AutoRegisterLastItem("selectable",
                                      absl::StrFormat("room_%03X", room_id),
                                      display_name);
          }
          DrawRoomRowContextMenu(room_id, display_name);
          if (is_current && pending_scroll_room_id_ == room_id) {
            ImGui::SetScrollHereY(0.5f);
            pending_scroll_room_id_ = -1;
          }

          // Tooltip with thumbnail
          if (ImGui::IsItemHovered()) {
            DrawRoomHoverTooltip(room_id, display_name);
          }
        }
      }
    }
    DrawRenamePopups();
  }
  ImGui::EndChild();
}

void DungeonRoomSelector::DrawRoomHoverTooltip(
    int room_id, const std::string& display_name) {
  if (!gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                       ImGui::GetIO().KeyAlt)) {
    return;
  }
  ImGui::BeginTooltip();
  ImGui::Text("%s", display_name.c_str());
  if (rooms_) {
    auto* loaded_room = rooms_->GetIfLoaded(room_id);
    if (loaded_room != nullptr) {
      ImGui::TextDisabled(tr("Blockset: %d | Palette: %d"),
                          loaded_room->blockset(), loaded_room->palette());
      auto& bmp =
          PrepareCanonicalRoomComposite(*loaded_room, room_tooltip_composite_);
      gfx::EnsureCompositeBitmapTextureQueued(bmp);
      gfx::Arena::Get().ProcessTextureQueue(nullptr);
      if (bmp.is_active() && bmp.texture() != 0) {
        ImGui::Image((ImTextureID)(intptr_t)bmp.texture(),
                     gui::ScaledSize(64.0f, 64.0f));
      }
    }
  }
  ImGui::EndTooltip();
}

}  // namespace yaze::editor
