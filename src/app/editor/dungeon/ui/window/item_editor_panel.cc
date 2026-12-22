#include "app/editor/dungeon/ui/window/item_editor_panel.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_rendering_helpers.h"
#include "app/editor/dungeon/inspectors/dungeon_entity_inspector.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "core/project.h"
#include "util/i18n/tr.h"

namespace yaze {
namespace editor {

void ItemEditorPanel::Draw(bool* /*p_open*/) {
  DrawContent(true);
}

void ItemEditorPanel::DrawInWorkbench() {
  gui::AutoWidgetScope scope("Dungeon/ItemEditor");
  if (!current_room_id_ || !rooms_ || *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size()))
    return;
  if (HasMatchingViewer() &&
      canvas_viewer_->object_interaction().IsItemPlacementActive())
    DrawPlacementControls();
  DrawDungeonPotItemSaveNotice();
  constexpr const char* categories[] = {"All items", "Used here"};
  workbench::DrawDungeonBrowserControls(browser_state_, categories);
  auto& room = (*rooms_)[*current_room_id_];
  std::vector<std::pair<int, std::string>> entries;
  for (int id = 0; id < static_cast<int>(kDungeonPotItemCount); ++id) {
    if (browser_state_.category == 1 &&
        std::none_of(room.GetPotItems().begin(), room.GetPotItems().end(),
                     [id](const auto& item) { return item.item == id; }))
      continue;
    const std::string name = GetDungeonPotItemName(static_cast<uint8_t>(id));
    if (workbench::DungeonBrowserMatches(browser_state_.search, id, name))
      entries.emplace_back(id, name);
  }
  if (browser_state_.sort == 1)
    std::stable_sort(entries.begin(), entries.end(),
                     [](const auto& a, const auto& b) {
                       return workbench::DungeonBrowserFold(a.second) <
                              workbench::DungeonBrowserFold(b.second);
                     });
  const auto colors = zelda3::BuildDungeonSpriteRenderPalette(
      room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);
  const bool can_place = CanEditRoom();
  if (ImGui::BeginChild("##ItemLibrary", ImVec2(0, 0), ImGuiChildFlags_None)) {
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float min_icon_w =
        std::max(ImGui::GetFrameHeight() * 2.4f, ImGui::GetFontSize() * 4.2f);
    const int cols = std::max(
        1, static_cast<int>((avail_w + spacing) / (min_icon_w + spacing)));
    const float icon_w = std::max(
        1.0f, (avail_w - (cols - 1) * spacing) / static_cast<float>(cols));
    int col = 0;
    {
      gui::DisabledScope disabled_place(!can_place);
      for (const auto& [id, name] : entries) {
        gui::IdScope item_scope(id);
        auto draw_preview = [&, id = id](ImVec2 pos, ImVec2 size) {
          const auto& preview =
              GetOrCreateItemPreview(static_cast<uint8_t>(id), room);
          return DungeonRenderingHelpers::DrawSpritePreview(
              ImGui::GetWindowDrawList(), preview.pixels, preview.bounds, pos,
              ImVec2(pos.x + size.x, pos.y + size.y), colors);
        };
        bool picked = false;
        if (browser_state_.view == workbench::DungeonBrowserView::kIcons) {
          picked = workbench::DrawDungeonBrowserIcon(
              id, name, selected_item_id_ == id, icon_w, draw_preview,
              absl::StrFormat("%02X", id));
          ++col;
          if (col < cols) {
            ImGui::SameLine(0.0f, spacing);
          } else {
            col = 0;
          }
        } else {
          picked = workbench::DrawDungeonBrowserRow(
              id, name, selected_item_id_ == id, draw_preview,
              absl::StrFormat("%02X", id));
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("place_item_%02X", id));
        if (ImGui::BeginPopupContextItem("##ItemLibCtx")) {
          if (ImGui::MenuItem("Place Item", nullptr, false, can_place)) {
            selected_item_id_ = id;
            canvas_viewer_->object_interaction().SetItemPlacementMode(
                true, static_cast<uint8_t>(id));
          }
          if (ImGui::MenuItem("Copy Item ID")) {
            const std::string hex = absl::StrFormat("0x%02X", id);
            ImGui::SetClipboardText(hex.c_str());
          }
          ImGui::EndPopup();
        }
        if (picked && can_place) {
          selected_item_id_ = id;
          canvas_viewer_->object_interaction().SetItemPlacementMode(
              true, static_cast<uint8_t>(id));
        }
      }
    }
    if (entries.empty()) {
      const bool has_filter =
          browser_state_.search[0] != '\0' || browser_state_.category != 0;
      ImGui::Spacing();
      if (browser_state_.search[0] != '\0') {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No items match \"%s\"",
                            browser_state_.search);
      } else if (browser_state_.category == 1) {
        ImGui::TextDisabled(ICON_MD_INFO " No pot items used in this room");
      } else {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No matching items");
      }
      if (has_filter) {
        if (ImGui::SmallButton(ICON_MD_CLEAR
                               " Clear filter##ClearWbItemFilter")) {
          browser_state_.search[0] = '\0';
          browser_state_.category = 0;
        }
        gui::AutoRegisterLastItem("button", "clear_item_filter",
                                  "Clear active item filter");
      }
    }
  }
  ImGui::EndChild();
}

void ItemEditorPanel::DrawContent(bool show_room_items) {
  gui::AutoWidgetScope automation_scope("Dungeon/ItemEditor");
  if (!current_room_id_ || !rooms_) {
    ImGui::TextDisabled(tr("No room data available"));
    return;
  }

  if (*current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size())) {
    ImGui::TextDisabled(tr("No room selected"));
    return;
  }

  DrawDungeonPotItemSaveNotice();
  DrawPlacementControls();
  ImGui::Separator();
  DrawItemSelector(show_room_items);
  if (show_room_items) {
    ImGui::Separator();
    DrawRoomItems();
  }
}

bool ItemEditorPanel::HasMatchingViewer() const {
  if (!current_room_id_ || !rooms_ || !canvas_viewer_ ||
      canvas_viewer_->rooms() != rooms_ || *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size()) ||
      canvas_viewer_->current_room_id() != *current_room_id_) {
    return false;
  }
  const auto* context = canvas_viewer_->object_interaction()
                            .entity_coordinator()
                            .tile_handler()
                            .context();
  return context && context->current_room_id == *current_room_id_;
}

bool ItemEditorPanel::CanEditRoom() const {
  return HasMatchingViewer() && canvas_viewer_->IsObjectInteractionEnabled() &&
         !canvas_viewer_->header_read_only();
}

void ItemEditorPanel::DrawPlacementControls() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  // Follow canvas cancellation and selection instead of a stale panel mode.
  placement_mode_ =
      HasMatchingViewer() &&
      canvas_viewer_->object_interaction().IsItemPlacementActive();
  if (placement_mode_) {
    selected_item_id_ = canvas_viewer_->object_interaction()
                            .entity_coordinator()
                            .item_handler()
                            .GetItemId();
    const char* item_name =
        GetDungeonPotItemName(static_cast<uint8_t>(selected_item_id_));
    ImGui::TextColored(theme.agent.status_warning,
                       ICON_MD_PLACE " Placing: %s (0x%02X)", item_name,
                       selected_item_id_);
    if (ImGui::SmallButton(ICON_MD_CANCEL " Cancel")) {
      placement_mode_ = false;
      if (canvas_viewer_) {
        canvas_viewer_->object_interaction().SetItemPlacementMode(false, 0);
      }
    }
  } else {
    ImGui::TextColored(theme.text_secondary,
                       ICON_MD_INFO " Select an item to place");
  }
}

const ItemEditorPanel::CachedItemPreview&
ItemEditorPanel::GetOrCreateItemPreview(uint8_t item_id,
                                        const zelda3::Room& room) {
  const project::YazeProject* project =
      canvas_viewer_ ? canvas_viewer_->project() : nullptr;
  const std::string_view hack_name =
      project != nullptr && project->hack_manifest.loaded()
          ? std::string_view(project->hack_manifest.hack_name())
          : std::string_view{};
  const bool resources_changed = item_preview_resources_.SetContext(
      project ? project->filepath : std::string{},
      project ? project->GetAbsolutePath(project->assets_folder)
              : std::string{},
      hack_name,
      project ? project->GetAbsolutePath(project->code_folder) : std::string{});
  if (resources_changed ||
      cached_item_graphics_revision_ != room.graphics_revision()) {
    item_preview_cache_.clear();
    cached_item_graphics_revision_ = room.graphics_revision();
  }
  const auto* game_data =
      canvas_viewer_ ? canvas_viewer_->game_data() : room.game_data();
  const auto* layout = DungeonRenderingHelpers::GetPotItemSpriteLayout(
      item_id, nullptr, hack_name);
  const auto sheet_revision = layout ? layout->SheetRevision(game_data) : 0;
  auto it = item_preview_cache_.find(item_id);
  if (it != item_preview_cache_.end() &&
      it->second.sheet_revision == sheet_revision) {
    return it->second;
  }

  CachedItemPreview cached;
  cached.sheet_revision = sheet_revision;
  DungeonRenderingHelpers::BuildPotItemPreview(
      item_id, room, cached.pixels, cached.bounds, hack_name,
      &item_preview_resources_, game_data);
  auto [inserted_it, _] =
      item_preview_cache_.insert_or_assign(item_id, std::move(cached));
  return inserted_it->second;
}

void ItemEditorPanel::DrawItemSelector(bool show_room_items) {
  const bool can_edit = CanEditRoom();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto& room = (*rooms_)[*current_room_id_];
  const auto sprite_colors = zelda3::BuildDungeonSpriteRenderPalette(
      room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);

  ImGui::Text(ICON_MD_INVENTORY " Select Item:");
  constexpr const char* categories[] = {"All items", "Used here"};
  workbench::DrawDungeonBrowserControls(browser_state_, categories);

  std::vector<std::pair<int, std::string>> entries;
  for (int id = 0; id < static_cast<int>(kDungeonPotItemCount); ++id) {
    if (browser_state_.category == 1 &&
        std::none_of(room.GetPotItems().begin(), room.GetPotItems().end(),
                     [id](const auto& item) { return item.item == id; }))
      continue;
    const std::string name = GetDungeonPotItemName(static_cast<uint8_t>(id));
    if (workbench::DungeonBrowserMatches(browser_state_.search, id, name))
      entries.emplace_back(id, name);
  }
  if (browser_state_.sort == 1)
    std::stable_sort(entries.begin(), entries.end(),
                     [](const auto& a, const auto& b) {
                       return workbench::DungeonBrowserFold(a.second) <
                              workbench::DungeonBrowserFold(b.second);
                     });

  // Item grid/list with font-relative responsive sizing
  const float available_height = ImGui::GetContentRegionAvail().y;
  const float frame_h = ImGui::GetFrameHeight();
  const float reserved_height = ImGui::GetFrameHeightWithSpacing() * 5.0f;
  const float min_grid_h = frame_h * 6.0f;
  const float max_grid_h = frame_h * 16.0f;
  const float grid_height =
      show_room_items
          ? std::max(min_grid_h,
                     std::min(max_grid_h, available_height - reserved_height))
          : std::max(1.0f, available_height);

  float panel_width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  float spacing = ImGui::GetStyle().ItemSpacing.x;
  float min_item_w = std::max(frame_h * 2.0f, ImGui::GetFontSize() * 3.6f);
  int items_per_row = std::max(
      1, static_cast<int>((panel_width + spacing) / (min_item_w + spacing)));
  float item_size =
      std::max(1.0f, (panel_width - (items_per_row - 1) * spacing) /
                         static_cast<float>(items_per_row));

  ImGui::BeginChild("##ItemGrid", ImVec2(0, grid_height),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  {
    gui::DisabledScope disabled_edit(!can_edit);

    int col = 0;
    for (const auto& [id, name] : entries) {
      bool is_selected = (selected_item_id_ == id);
      gui::IdScope item_scope(id);
      auto draw_preview = [&, id = id](ImVec2 pos, ImVec2 size) {
        const auto& preview =
            GetOrCreateItemPreview(static_cast<uint8_t>(id), room);
        if (preview.bounds.w > 0 && preview.bounds.h > 0 &&
            !preview.pixels.empty()) {
          return DungeonRenderingHelpers::DrawSpritePreview(
              draw_list, preview.pixels, preview.bounds, pos,
              ImVec2(pos.x + size.x, pos.y + size.y), sprite_colors);
        }
        const char* icon = GetItemTypeIcon(id);
        const ImVec2 icon_size = ImGui::CalcTextSize(icon);
        draw_list->AddText(ImVec2(pos.x + (size.x - icon_size.x) * 0.5f,
                                  pos.y + (size.y - icon_size.y) * 0.5f),
                           ImGui::GetColorU32(theme.text_secondary), icon);
        return true;
      };

      bool picked = false;
      if (browser_state_.view == workbench::DungeonBrowserView::kIcons) {
        picked = workbench::DrawDungeonBrowserIcon(
            id, name, is_selected, item_size, draw_preview,
            absl::StrFormat("%02X", id), false);
        col++;
        if (col < items_per_row) {
          ImGui::SameLine(0, spacing);
        } else {
          col = 0;
        }
      } else {
        picked = workbench::DrawDungeonBrowserRow(
            id, name, is_selected, draw_preview, absl::StrFormat("%02X", id),
            false);
      }
      gui::AutoRegisterLastItem("button",
                                absl::StrFormat("place_item_%02X", id));
      if (ImGui::BeginPopupContextItem("##ItemLibCtx")) {
        if (ImGui::MenuItem("Place Item", nullptr, false, can_edit)) {
          selected_item_id_ = id;
          placement_mode_ = true;
          if (canvas_viewer_) {
            canvas_viewer_->object_interaction().SetItemPlacementMode(
                true, static_cast<uint8_t>(id));
          }
        }
        if (ImGui::MenuItem("Copy Item ID")) {
          const std::string hex = absl::StrFormat("0x%02X", id);
          ImGui::SetClipboardText(hex.c_str());
        }
        ImGui::EndPopup();
      }
      if (picked && can_edit) {
        selected_item_id_ = id;
        placement_mode_ = true;
        if (canvas_viewer_) {
          canvas_viewer_->object_interaction().SetItemPlacementMode(
              true, static_cast<uint8_t>(id));
        }
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(tr("%s (0x%02X)\nClick to select for placement"),
                          name.c_str(), id);
      }
    }
    if (entries.empty()) {
      const bool has_filter =
          browser_state_.search[0] != '\0' || browser_state_.category != 0;
      ImGui::Spacing();
      if (browser_state_.search[0] != '\0') {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No items match \"%s\"",
                            browser_state_.search);
      } else if (browser_state_.category == 1) {
        ImGui::TextDisabled(ICON_MD_INFO " No pot items used in this room");
      } else {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No matching items");
      }
      if (has_filter) {
        if (ImGui::SmallButton(ICON_MD_CLEAR
                               " Clear filter##ClearStandaloneItemFilter")) {
          browser_state_.search[0] = '\0';
          browser_state_.category = 0;
        }
        gui::AutoRegisterLastItem("button", "clear_item_filter",
                                  "Clear active item filter");
      }
    }
  }
  ImGui::EndChild();
}

void ItemEditorPanel::DrawRoomItems() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto& room = (*rooms_)[*current_room_id_];
  const auto& items = room.GetPotItems();
  int selected_item_index = -1;
  if (HasMatchingViewer() &&
      canvas_viewer_->object_interaction().HasEntitySelection()) {
    const auto selected_entity =
        canvas_viewer_->object_interaction().GetSelectedEntity();
    if (selected_entity.type == EntityType::Item) {
      selected_item_index = static_cast<int>(selected_entity.index);
    }
  }

  {
    gui::ScopedTabularFont tabular_font;
    ImGui::Text(ICON_MD_LIST " Room Items (%zu):", items.size());
  }
  if (selected_item_index >= 0 && open_selection_inspector_callback_) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW " Inspect Selected")) {
      open_selection_inspector_callback_();
    }
  }

  if (items.empty()) {
    ImGui::TextColored(theme.text_secondary,
                       ICON_MD_INFO " No items in this room");
    return;
  }

  if (selected_item_index >= 0 &&
      selected_item_index < static_cast<int>(items.size()) && canvas_viewer_) {
    const bool can_edit = CanEditRoom();
    bool type_changed = false;
    uint8_t raw_item_type = items[selected_item_index].item;
    {
      gui::DisabledScope disabled_edit(!can_edit);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(tr("Selected raw type"));
      ImGui::SameLine();
      {
        gui::ScopedTabularFont tabular_font;
        const float raw_type_w =
            std::max(ImGui::GetFrameHeight() * 2.5f,
                     ImGui::CalcTextSize("0xFF").x +
                         ImGui::GetStyle().FramePadding.x * 4.0f);
        ImGui::SetNextItemWidth(raw_type_w);
        type_changed = gui::InputScalarDeferred(
            "##SelectedItemRawType", ImGuiDataType_U8, &raw_item_type, "%02X",
            ImGuiInputTextFlags_CharsHexadecimal,
            {reinterpret_cast<uintptr_t>(rooms_),
             static_cast<uint64_t>(*current_room_id_),
             static_cast<uint64_t>(selected_item_index)});
      }
      gui::AutoRegisterLastItem("input_scalar", "selected_item_raw_type",
                                "Selected pot item raw type byte");
    }
    if (type_changed && can_edit) {
      canvas_viewer_->object_interaction()
          .entity_coordinator()
          .item_handler()
          .MutateItemType(selected_item_index, raw_item_type);
    }
  }

  float list_height = std::max(ImGui::GetFrameHeight() * 4.0f,
                               ImGui::GetContentRegionAvail().y);
  const auto sprite_colors = zelda3::BuildDungeonSpriteRenderPalette(
      room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);
  ImGui::BeginChild("##ItemList", ImVec2(0, list_height),
                    ImGuiChildFlags_Borders);
  const ImGuiStyle& style = ImGui::GetStyle();
  const float line_h = ImGui::GetTextLineHeight();
  const float pad = std::max(2.0f, style.FramePadding.y * 0.5f);
  const float row_height =
      std::max(ImGui::GetFrameHeight() + 2.0f, line_h + pad * 2.0f + 4.0f);
  const float preview_dim = std::max(16.0f, row_height - pad * 2.0f);
  const bool can_edit_room = CanEditRoom();
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& item = items[i];

    gui::IdScope item_scope(static_cast<int>(i));

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool is_selected = (selected_item_index == static_cast<int>(i));
    const bool row_selected =
        ImGui::Selectable("##row", is_selected, 0, ImVec2(0, row_height));
    const ImVec2 row_max = ImGui::GetItemRectMax();
    gui::AutoRegisterLastItem("selectable", absl::StrFormat("item_row_%zu", i),
                              "Select a pot item in the current dungeon room");
    if (row_selected && HasMatchingViewer()) {
      canvas_viewer_->object_interaction().SelectEntity(EntityType::Item, i);
    }
    if (ImGui::BeginPopupContextItem("##RoomItemCtx")) {
      if (ImGui::MenuItem("Inspect", nullptr, false, HasMatchingViewer())) {
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Item, i);
        if (open_selection_inspector_callback_) {
          open_selection_inspector_callback_();
        }
      }
      if (ImGui::MenuItem("Copy Item ID")) {
        const std::string hex = absl::StrFormat("0x%02X", item.item);
        ImGui::SetClipboardText(hex.c_str());
      }
      if (ImGui::MenuItem(ICON_MD_DELETE " Delete", nullptr, false,
                          can_edit_room)) {
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Item, i);
        (void)canvas_viewer_->object_interaction().HandleDeleteSelected();
      }
      ImGui::EndPopup();
    }

    const auto& preview = GetOrCreateItemPreview(item.item, room);
    const ImVec2 preview_min(p0.x + pad, p0.y + pad);
    const ImVec2 preview_max(preview_min.x + preview_dim,
                             preview_min.y + preview_dim);
    bool drew_preview = false;
    if (preview.bounds.w > 0 && preview.bounds.h > 0 &&
        !preview.pixels.empty()) {
      drew_preview = DungeonRenderingHelpers::DrawSpritePreview(
          draw_list, preview.pixels, preview.bounds, preview_min, preview_max,
          sprite_colors);
    }
    if (!drew_preview) {
      const char* icon = GetItemTypeIcon(item.item);
      const ImVec2 icon_size = ImGui::CalcTextSize(icon);
      draw_list->AddText(
          ImVec2(preview_min.x + (preview_dim - icon_size.x) * 0.5f,
                 preview_min.y + (preview_dim - icon_size.y) * 0.5f),
          ImGui::GetColorU32(theme.text_secondary), icon);
    }

    const char* item_name = GetDungeonPotItemName(item.item);
    const std::string row_label =
        absl::StrFormat("[%zu] %s (0x%02X)", i, item_name, item.item);
    const std::string coords_label =
        absl::StrFormat("@ (%d,%d)", item.GetTileX(), item.GetTileY());
    ImVec2 coords_size(0.0f, 0.0f);
    {
      gui::ScopedTabularFont tabular_font;
      coords_size = ImGui::CalcTextSize(coords_label.c_str());
    }
    const float gap = std::max(4.0f, style.ItemInnerSpacing.x);
    const float right_margin = pad * 2.0f;
    const float label_x = preview_max.x + gap;
    const float coords_x = row_max.x - coords_size.x - right_margin;
    const float avail_label_w = std::max(0.0f, coords_x - gap - label_x);
    const std::string display_label =
        workbench::DungeonBrowserEllipsize(row_label, avail_label_w);
    const float text_y = p0.y + (row_height - line_h) * 0.5f;

    draw_list->AddText(ImVec2(label_x, text_y),
                       ImGui::GetColorU32(is_selected ? theme.text_primary
                                                      : theme.text_secondary),
                       display_label.c_str());

    if (coords_x > label_x + gap) {
      gui::ScopedTabularFont tabular_font;
      draw_list->AddText(ImVec2(coords_x, text_y),
                         ImGui::GetColorU32(theme.text_secondary),
                         coords_label.c_str());
    }
  }
  ImGui::EndChild();
}

ImVec4 ItemEditorPanel::GetItemTypeColor(int item_id,
                                         const gui::Theme& theme) const {
  if (item_id == 0 || item_id == 22) {
    return theme.dungeon.object_default;  // Gray for "Nothing"
  } else if (item_id >= 1 && item_id <= 7) {
    return theme.dungeon.sprite_layer0;  // Green for rupees/items
  } else if (item_id == 8) {
    return theme.dungeon.object_chest;  // Gold for key
  } else if (item_id >= 15 && item_id <= 17) {
    return theme.agent.status_error;  // Red for enemies
  } else if (item_id >= 23 && item_id <= 27) {
    return theme.dungeon.object_stairs;  // Yellow for special
  }
  return theme.dungeon.object_pot;  // Pot color for default
}

const char* ItemEditorPanel::GetItemTypeIcon(int item_id) const {
  if (item_id == 0 || item_id == 22) {
    return ICON_MD_BLOCK;  // Nothing
  } else if (item_id == 1 || item_id == 7) {
    return ICON_MD_MONETIZATION_ON;  // Rupees (green/blue)
  } else if (item_id == 4 || item_id == 6 || item_id == 11 || item_id == 19 ||
             item_id == 21) {
    return ICON_MD_FAVORITE;  // Hearts
  } else if (item_id == 8) {
    return ICON_MD_KEY;  // Key
  } else if (item_id == 5 || item_id == 10) {
    return ICON_MD_CIRCLE;  // Bombs
  } else if (item_id == 9) {
    return ICON_MD_ARROW_UPWARD;  // Arrows
  } else if (item_id == 12 || item_id == 13) {
    return ICON_MD_AUTO_AWESOME;  // Magic
  } else if (item_id == 14) {
    return ICON_MD_EGG;  // Cucco
  } else if (item_id >= 15 && item_id <= 17) {
    return ICON_MD_PERSON;  // Soldiers
  } else if (item_id == 18) {
    return ICON_MD_WARNING;  // Landmine
  } else if (item_id == 20) {
    return ICON_MD_FLUTTER_DASH;  // Fairy
  } else if (item_id == 23) {
    return ICON_MD_TERRAIN;  // Hole
  } else if (item_id == 24) {
    return ICON_MD_SWAP_HORIZ;  // Warp
  } else if (item_id == 25) {
    return ICON_MD_STAIRS;  // Staircase
  } else if (item_id == 26) {
    return ICON_MD_BROKEN_IMAGE;  // Bombable
  } else if (item_id == 27) {
    return ICON_MD_TOGGLE_ON;  // Switch
  } else if (item_id == 2) {
    return ICON_MD_LANDSCAPE;  // Rock
  } else if (item_id == 3) {
    return ICON_MD_BUG_REPORT;  // Bee
  }
  return ICON_MD_HELP;  // Unknown
}

}  // namespace editor
}  // namespace yaze
