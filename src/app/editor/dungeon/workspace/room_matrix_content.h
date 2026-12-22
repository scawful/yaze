#ifndef YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_MATRIX_CONTENT_H_
#define YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_MATRIX_CONTENT_H_

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "util/i18n/tr.h"

#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_exchange_routes.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_composite.h"
#include "app/editor/dungeon/dungeon_room_selector.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"
#include "app/editor/dungeon/workspace/room_matrix_census.h"
#include "app/editor/dungeon/workspace/room_matrix_playtest.h"
#include "app/editor/dungeon/workspace/room_ownership_menu.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/resource/bitmap_texture_queue.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/canvas/item_context_menu.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/dungeon/split_room_edit.h"
#include "zelda3/resource_labels.h"

namespace yaze {

namespace project {
struct YazeProject;
}  // namespace project

namespace editor {

/**
 * @class RoomMatrixContent
 * @brief Room selection and expanded-room inspection for the loaded ROM.
 *
 * Original and expanded rooms share a 16-column grid. Split-table rooms
 * can be inspected independently of the legacy editor's save paths.
 *
 * Features:
 * - Responsive cell sizing based on panel width
 * - Palette-based coloring when room data is available
 * - Theme-aware selection highlighting
 * - "Census" overlay (RoomMatrixCensusOverlay): owner colors, free /
 *   reclaimable outlines, legend and filter chips, largest free block
 *
 * @see WindowContent - Base interface
 */
class RoomMatrixContent : public WindowContent {
 public:
  /**
   * @brief Construct a room matrix panel
   * @param current_room_id Pointer to the current room ID (for highlighting)
   * @param active_rooms Pointer to list of currently open rooms
   * @param on_room_selected Callback when a room is clicked
   * @param rooms Optional pointer to room array for palette-based coloring
   */
  RoomMatrixContent(int* current_room_id, ImVector<int>* active_rooms,
                    std::function<void(int)> on_room_selected,
                    std::function<void(int, int)> on_room_swap = nullptr,
                    DungeonRoomStore* rooms = nullptr)
      : current_room_id_(current_room_id),
        active_rooms_(active_rooms),
        rooms_(rooms),
        on_room_selected_(std::move(on_room_selected)),
        on_room_swap_(std::move(on_room_swap)) {}

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "dungeon.room_matrix"; }
  std::string GetDisplayName() const override { return "Room Matrix"; }
  std::string GetIcon() const override { return ICON_MD_GRID_VIEW; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  int GetPriority() const override { return 30; }
  std::string GetWorkflowGroup() const override { return "Core"; }
  float GetPreferredWidth() const override { return 440.0f; }

  using ExchangeCommand = std::function<absl::Status()>;
  using ExchangeCallback =
      std::function<absl::StatusOr<ExchangeCommand>(int, int, std::string*)>;
  using ArrivalMenu = std::function<std::vector<gui::MenuItemSpec>(int)>;
  void SetArrivalMenu(ArrivalMenu menu) { arrivals_ = std::move(menu); }
  void SetExchangeCallback(ExchangeCallback callback) {
    on_exchange_ = std::move(callback);
  }
  void SetRoomAssignCallback(RoomOwnershipMenu::AssignCallback callback) {
    ownership_menu_.SetCallback(std::move(callback));
  }
  void SetRoomIntentCallback(
      std::function<void(int, RoomSelectionIntent)> callback) {
    on_room_intent_ = std::move(callback);
  }

  void SetExpandedCreationCallback(std::function<absl::Status(int)> callback) {
    on_expanded_creation_ = std::move(callback);
  }
  void SetExpandedObjectCallback(
      std::function<absl::Status(int, zelda3::SplitRoomObjectPlacement)>
          callback) {
    on_expanded_object_ = std::move(callback);
  }
  // Resolve the graphics owner without changing a shared room or selection.
  void SetPreviewEntranceBlocksetResolver(
      std::function<uint8_t(int)> resolver) {
    preview_entrance_blockset_resolver_ = std::move(resolver);
  }
  // Give the private preview room the project settings the canvas applies
  // before it draws. Runs for every preview, so it must only set state.
  void SetPreviewRoomPreparer(std::function<void(zelda3::Room&)> prepare) {
    prepare_preview_room_ = std::move(prepare);
  }
  void SetProject(const project::YazeProject* project) {
    if (project_ != project) {
      exchange_ = {};
      request_exchange_ = false;
      exchange_review_.clear();
      ownership_menu_.Reset();
    }
    project_ = project;
  }

  // The parent owns this region's size. Short regions scroll the matrix while
  // the retained hover preview stays in a separate, bounded child below it.
  void DrawInWorkbench(float preview_height = 144.0f) {
    fixed_preview_mode_ = true;
    requested_preview_height_ = std::max(0.0f, preview_height);
    Draw(nullptr);
    fixed_preview_mode_ = false;
  }

  int preview_room_id() const { return preview_room_id_; }

  // A successful ROM refresh can replace bytes and decoded resources in place
  // without changing the room ID, pointers or authored document.
  void InvalidatePreviewCache() {
    tooltip_composite_output_.Retire();
    hover_preview_room_.reset();
    hover_preview_document_.reset();
    preview_room_id_ = -1;
  }

  // Project dungeon ownership and warp tags for the census overlay.
  void SetCensusManifestProvider(
      RoomMatrixCensusOverlay::ManifestProvider provider) {
    census_.SetManifestProvider(std::move(provider));
  }
  RoomMatrixCensusOverlay& census_overlay() { return census_; }
  RoomMatrixPlaytestOverlay& playtest_overlay() { return playtest_; }
  // The window manager can retain this panel after its editor is destroyed.
  void DetachRuntimeContext() {
    census_.SetEnabled(false);
    census_.SetManifestProvider({});
    SetRooms(nullptr);
    current_room_id_ = nullptr;
    active_rooms_ = nullptr;
    on_room_selected_ = {};
    on_expanded_object_ = {};
    on_expanded_creation_ = {};
    edit_error_.clear();
    on_room_swap_ = {};
    arrivals_ = {};
    on_exchange_ = {};
    ownership_menu_.SetCallback({});
    ownership_menu_.Reset();
    exchange_ = {};
    request_exchange_ = false;
    on_room_intent_ = {};
    preview_entrance_blockset_resolver_ = {};
    prepare_preview_room_ = {};
    preview_room_id_ = -1;
    navigation_shortcut_focus_ = false;
  }
  bool OwnsNavigationShortcutFocus() const {
    if (!navigation_shortcut_focus_ || ImGui::GetCurrentContext() == nullptr) {
      return false;
    }
    return navigation_shortcut_last_draw_frame_ >= ImGui::GetFrameCount() - 1;
  }

  // ==========================================================================
  // WindowContent Drawing
  // ==========================================================================

  void Draw(bool* p_open) override {
    if (!current_room_id_ || !active_rooms_)
      return;
    navigation_shortcut_last_draw_frame_ = ImGui::GetFrameCount();
    navigation_shortcut_focus_ =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);

    Rom* rom = rooms_ ? rooms_->rom() : nullptr;
    const int count = rooms_ ? static_cast<int>(rooms_->size())
                             : static_cast<int>(DungeonRoomStore::kRoomCount);
    const bool v2 =
        rom && zelda3::Oosr2RoomInspection::HasDescriptor(rom->vector());
    if (v2) {
      auto view = zelda3::Oosr2RoomInspection::Open(rom->vector());
      if (view.ok()) {
        DrawGrid(rom, view->kCount, &*view);
        return;
      }
      ImGui::TextWrapped("%s", std::string(view.status().message()).c_str());
      DrawGrid(rom, std::min(count, int(zelda3::kLegacyDungeonRoomCount)));
      return;
    }
    if (rom) {
      const auto layout = zelda3::ResolveDungeonRoomLayout(rom->vector());
      if (!layout.ok()) {
        ImGui::TextWrapped("%s",
                           std::string(layout.status().message()).c_str());
        return;
      }
    }
    DrawGrid(rom, count);
  }

 private:
  void DrawGrid(Rom* census_rom, int end,
                const zelda3::Oosr2RoomInspection* split = nullptr) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    constexpr int kRoomsPerRow = 16;
    const int kRoomsPerCol = (end + kRoomsPerRow - 1) / kRoomsPerRow;
    constexpr float kCellSpacing = 1.0f;
    census_.Update(census_rom);
    playtest_.Update();
    DrawMatrixHeader(census_rom);
    const bool census_on = census_.enabled() && census_.census() != nullptr;

    float preview_height = 0.0f;
    if (fixed_preview_mode_) {
      // Navigation resets the retained hover, even when the grid shows a
      // different bank. Clamping an expanded room to the grid showed $127.
      if (preview_room_id_ < 0 || preview_owner_id_ != *current_room_id_) {
        preview_owner_id_ = *current_room_id_;
        const int count = rooms_ ? static_cast<int>(rooms_->size()) : end;
        preview_room_id_ = preview_owner_id_ >= 0 && preview_owner_id_ < count
                               ? preview_owner_id_
                               : 0;
      }
      const float height = std::max(1.0f, ImGui::GetContentRegionAvail().y);
      preview_height = std::min(
          show_room_preview_ ? requested_preview_height_ : 0.0f,
          std::max(0.0f, height - 64.0f - ImGui::GetStyle().ItemSpacing.y));
      const float grid_height = std::max(
          1.0f,
          height - preview_height -
              (preview_height > 0.0f ? ImGui::GetStyle().ItemSpacing.y : 0.0f));
      if (!ImGui::BeginChild("##RoomMatrixGrid", ImVec2(0, grid_height),
                             ImGuiChildFlags_None)) {
        ImGui::EndChild();
        DrawFixedPreview(preview_height);
        return;
      }
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float panel_width = std::max(1.0f, avail.x);
    const float panel_height =
        std::max(1.0f, avail.y - ImGui::GetStyle().ItemSpacing.y);
    const float cell_size_by_width =
        (panel_width - kCellSpacing * (kRoomsPerRow - 1)) / kRoomsPerRow;
    const float cell_size_by_height =
        (panel_height - kCellSpacing * (kRoomsPerCol - 1)) / kRoomsPerCol;
    const float max_cell = gui::ScaledPx(24.0f);
    const float cell_size =
        fixed_preview_mode_
            ? std::clamp(std::floor(cell_size_by_width),
                         std::max(10.0f, gui::ScaledPx(10.0f)),
                         gui::ScaledPx(28.0f))
            : std::max(1.0f,
                       std::floor(std::min({cell_size_by_width,
                                            cell_size_by_height, max_cell})));

    const float grid_width =
        kRoomsPerRow * cell_size + kCellSpacing * (kRoomsPerRow - 1);
    const float grid_height =
        kRoomsPerCol * cell_size + kCellSpacing * (kRoomsPerCol - 1);
    const float x_offset = std::max(0.0f, (panel_width - grid_width) * 0.5f);
    const float y_offset =
        fixed_preview_mode_
            ? 0.0f
            : std::max(0.0f, (panel_height - grid_height) * 0.5f);

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const ImVec2 grid_origin = ImGui::GetCursorScreenPos();
    ImVec2 canvas_pos = grid_origin;
    canvas_pos.x = std::round(canvas_pos.x + x_offset);
    canvas_pos.y = std::round(canvas_pos.y + y_offset);

    // Preserve the diagnostic color scales when either overlay is enabled.
    const bool soft = !full_palette_ && !census_on && !playtest_.enabled();
    // The medium sans face keeps small labels legible. The grid supplies
    // fixed digit positions, independent of the font's character advances.
    ImFont* font = gui::FindLoadedFont("Roboto-Medium.ttf");
    if (!font)
      font = ImGui::GetFont();
    constexpr char digits[] = "0123456789ABCDEF";
    const float pitch = std::floor((cell_size - 1) / 3);
    const float size = std::min(ImGui::GetFontSize(),
                                std::max(6.0f, std::floor(pitch * 1.75f)));
    // Center each glyph by its visible bounds on a common baseline.
    float offsets[16];
    auto* baked = font->GetFontBaked(size);
    for (int i = 0; i < 16; ++i) {
      const auto* glyph = baked->FindGlyph(digits[i]);
      offsets[i] = std::round((cell_size - glyph->X0 - glyph->X1) * 0.5f);
    }
    const auto* zero = baked->FindGlyph('0');
    const float baseline = std::round((cell_size - zero->Y0 - zero->Y1) * 0.5f);
    auto draw_id = [&](int id, ImVec2 pos, ImU32 ink) {
      if (cell_size < 14)
        return;
      for (int i = 0; i < 3; ++i) {
        const int digit = (id >> (8 - 4 * i)) & 15;
        const float x = pos.x + offsets[digit] + (i - 1) * pitch;
        draw_list->AddText(font, size, ImVec2(x, pos.y + baseline), ink,
                           digits + digit, digits + digit + 1);
      }
    };
    const bool staged_loaders =
        split && zelda3::HasStagedSplitRoomLoaders(*census_rom);
    int room_index = 0;
    for (int row = 0; row < kRoomsPerCol; row++) {
      for (int col = 0; col < kRoomsPerRow; col++) {
        int room_id = room_index;
        bool is_valid_room = (room_id < end);
        const bool matches_filter =
            MatchesSearchFilter(room_id) &&
            (!census_on || census_.MatchesChips(room_id));

        ImVec2 cell_min =
            ImVec2(canvas_pos.x + col * (cell_size + kCellSpacing),
                   canvas_pos.y + row * (cell_size + kCellSpacing));
        ImVec2 cell_max =
            ImVec2(cell_min.x + cell_size, cell_min.y + cell_size);

        if (is_valid_room && split &&
            room_id >= zelda3::kLegacyDungeonRoomCount) {
          const auto row_info = split->Read(room_id);
          const bool staged = row_info.ok() && row_info->staged;
          const bool openable =
              staged && rooms_ && room_id < rooms_->size() && staged_loaders;
          if (!openable) {
            ImU32 color = staged ? GetSplitRoomColor(room_id, *census_rom,
                                                     *row_info, theme)
                                 : ImGui::ColorConvertFloat4ToU32(
                                       theme.agent.panel_bg_darker);
            if (staged && soft)
              color = SoftenPaletteSwatch(color);
            if (!matches_filter)
              color = BlendRoomColor(
                  color,
                  ImGui::ColorConvertFloat4ToU32(theme.agent.panel_bg_darker),
                  0.72f);
            draw_list->AddRectFilled(cell_min, cell_max, color);
            draw_id(room_id, cell_min,
                    staged && soft && matches_filter
                        ? IM_COL32_BLACK
                        : ImGui::GetColorU32(ImGuiCol_Text));
            ImGui::SetCursorScreenPos(cell_min);
            if (ImGui::InvisibleButton(
                    absl::StrFormat("##split_room_%03X", room_id).c_str(),
                    ImVec2(cell_size, cell_size))) {
              inspected_room_ = room_id;
              edit_error_.clear();
              ImGui::OpenPopup("##SplitInspector");
            }
            gui::AutoRegisterLastItem(
                "button", absl::StrFormat("Inspect room 0x%03X", room_id));
            ImGui::SetItemTooltip("$%03X  %s", room_id,
                                  staged ? "Inspect room" : "Unstaged");
            ++room_index;
            continue;
          }
        }
        if (is_valid_room) {
          // Keep the palette hue stable whether a room is loaded or unopened.
          ImU32 bg_color = census_on ? census_.FillColor(room_id)
                                     : GetRoomColor(room_id, theme);
          if (playtest_.enabled()) {
            bg_color = playtest_.Tint(room_id, bg_color);
          }
          if (soft) {
            bg_color = SoftenPaletteSwatch(bg_color);
          }
          if (!matches_filter) {
            bg_color = BlendRoomColor(
                bg_color,
                ImGui::ColorConvertFloat4ToU32(theme.agent.panel_bg_darker),
                0.72f);
          }

          bool is_current = (*current_room_id_ == room_id);
          bool is_open = rooms_ && rooms_->GetIfLoaded(room_id);
          for (int i = 0; i < active_rooms_->Size; i++) {
            if ((*active_rooms_)[i] == room_id) {
              is_open = true;
              break;
            }
          }

          if (soft && is_current) {
            bg_color = ImGui::GetColorU32(ImGuiCol_HeaderActive);
          } else if (!soft && (is_open || is_current) && matches_filter) {
            ImVec4 color = ImGui::ColorConvertU32ToFloat4(bg_color);
            float h, s, v;
            ImGui::ColorConvertRGBtoHSV(color.x, color.y, color.z, h, s, v);
            ImGui::ColorConvertHSVtoRGB(h, s, v + (1.0f - v) * 0.22f, color.x,
                                        color.y, color.z);
            bg_color = ImGui::ColorConvertFloat4ToU32(color);
          }
          draw_list->AddRectFilled(cell_min, cell_max, bg_color);
          if (is_current || (is_open && !soft)) {
            ImVec4 open_outline = gui::ConvertColorToImVec4(theme.text_primary);
            open_outline.w =
                matches_filter ? (130.0f / 255.0f) : (45.0f / 255.0f);
            const ImU32 outline =
                is_current ? ImGui::ColorConvertFloat4ToU32(
                                 theme.dungeon.selection_primary)
                           : ImGui::ColorConvertFloat4ToU32(open_outline);
            // Reserve the outer pixel for focus so the outline never
            // obscures the first or last digit in narrow sidebars.
            draw_list->AddRect(cell_min, cell_max, outline);
          }

          if (soft && is_open && !is_current && matches_filter) {
            draw_list->AddLine(ImVec2(cell_min.x, cell_max.y - 1),
                               ImVec2(cell_max.x, cell_max.y - 1),
                               ImGui::GetColorU32(IM_COL32_BLACK, 0.5f));
          }
          if (census_on) {
            DrawCensusCellMarks(draw_list, room_id, cell_min, cell_max,
                                matches_filter, theme);
          }

          {
            const ImVec4 color = ImGui::ColorConvertU32ToFloat4(bg_color);
            const float luminance =
                color.x * 0.2126f + color.y * 0.7152f + color.z * 0.0722f;
            const ImU32 ink = luminance > 0.55f
                                  ? ImGui::GetColorU32(IM_COL32_BLACK)
                                  : ImGui::GetColorU32(IM_COL32_WHITE);
            draw_id(room_id, cell_min,
                    soft && !is_current
                        ? BlendRoomColor(ink, bg_color,
                                         matches_filter ? 0.06f : 0.75f)
                        : ink);
          }

          // Handle clicks
          ImGui::SetCursorScreenPos(cell_min);
          char btn_id[32];
          snprintf(btn_id, sizeof(btn_id), "##room%d", room_id);
          ImGui::InvisibleButton(btn_id, ImVec2(cell_size, cell_size));
          gui::AutoRegisterLastItem("button",
                                    absl::StrFormat("Room 0x%03X", room_id));

          const bool cell_hovered = ImGui::IsItemHovered();
          if (cell_hovered && !is_current) {
            draw_list->AddRect(cell_min, cell_max,
                               ImGui::GetColorU32(ImGuiCol_Text));
          }
          if (fixed_preview_mode_ && cell_hovered)
            preview_room_id_ = room_id;

          if (ImGui::IsItemClicked()) {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
              // Double-click: open as standalone panel
              if (on_room_intent_) {
                on_room_intent_(room_id, RoomSelectionIntent::kOpenStandalone);
              } else if (on_room_selected_) {
                on_room_selected_(room_id);
              }
            } else if (on_room_selected_) {
              on_room_selected_(room_id);
            }
          }

          if (split && room_id >= zelda3::kLegacyDungeonRoomCount) {
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
              inspected_room_ = room_id;
              edit_error_.clear();
              ImGui::OpenPopup("##SplitInspector");
            }
          } else
            gui::ItemContextMenu(nullptr, [&, room_id]() {
              const bool can_swap =
                  on_room_swap_ && current_room_id_ && *current_room_id_ >= 0 &&
                  *current_room_id_ <
                      static_cast<int>(rooms_ ? rooms_->size()
                                              : DungeonRoomStore::kRoomCount) &&
                  *current_room_id_ != room_id;

              std::vector<gui::MenuItemSpec> items;
              items.emplace_back(
                  is_open ? "Focus Room" : "Open in Workbench",
                  ICON_MD_ARROW_FORWARD, [this, room_id]() {
                    if (on_room_intent_) {
                      on_room_intent_(room_id,
                                      RoomSelectionIntent::kFocusInWorkbench);
                    } else if (on_room_selected_) {
                      on_room_selected_(room_id);
                    }
                  });
              items.emplace_back(
                  tr("Open as Panel"), ICON_MD_OPEN_IN_NEW, [this, room_id]() {
                    if (on_room_intent_) {
                      on_room_intent_(room_id,
                                      RoomSelectionIntent::kOpenStandalone);
                    } else if (on_room_selected_) {
                      on_room_selected_(room_id);
                    }
                  });
              items.back().separator_after = true;

              items.push_back(gui::CopyToClipboardItem(
                  tr("Copy Room ID"), absl::StrFormat("0x%03X", room_id)));
              items.push_back(gui::CopyToClipboardItem(
                  tr("Copy Room Name"),
                  dungeon_project_labels::GetRoomLabel(project_, room_id)));
              items.back().separator_after = true;

              items.push_back(gui::MenuItemSpec::Conditional(
                  tr("Open in Current Panel"),
                  [this, room_id]() {
                    on_room_swap_(*current_room_id_, room_id);
                  },
                  [can_swap]() { return can_swap; }));
              items.back().icon = ICON_MD_ARROW_FORWARD;
              AppendArrivals(room_id, items);
              ownership_menu_.Append(project_, room_id, items);
              if (on_exchange_) {
                items.emplace_back(
                    tr("Swap Room Data..."), ICON_MD_SWAP_HORIZ,
                    [this, room_id]() { RequestExchange(room_id); });
              }
              return items;
            });

          // Tooltip with room info and thumbnail preview
          if (cell_hovered &&
              (!fixed_preview_mode_ || preview_height <= 0.0f)) {
            ImGui::BeginTooltip();
            // Use project-aware room label when available.
            ImGui::Text("%s",
                        dungeon_project_labels::GetRoomLabel(project_, room_id)
                            .c_str());
            ImGui::TextDisabled(tr("Room 0x%03X"), room_id);
            if (census_on) {
              ImGui::Separator();
              census_.DrawTooltip(room_id);
              ImGui::Separator();
            }
            if (playtest_.report() != nullptr) {
              ImGui::Separator();
              playtest_.DrawTooltip(room_id);
              ImGui::Separator();
            }

            if (is_current) {
              ImGui::TextColored(theme.dungeon.selection_primary,
                                 ICON_MD_MY_LOCATION " Current workbench room");
            } else if (is_open) {
              ImGui::TextColored(theme.agent.status_success,
                                 ICON_MD_TAB " Open in editor");
            }

            if (rooms_) {
              zelda3::Room* room = HoverPreviewRoom(room_id);
              if (room != nullptr) {
                ImGui::TextDisabled(
                    "Palette: 0x%02X | Blockset: 0x%02X | Spriteset: 0x%02X",
                    room->palette(), room->blockset(), room->spriteset());
                ImGui::TextDisabled(
                    "Objects: %zu | Sprites: %zu | Doors: %zu | Chests: %zu",
                    room->GetTileObjects().size(), room->GetSprites().size(),
                    room->GetDoors().size(), room->GetChests().size());

                auto& preview_bitmap = PrepareCanonicalRoomComposite(
                    *room, tooltip_composite_output_);
                gfx::EnsureCompositeBitmapTextureQueued(preview_bitmap);
                gfx::Arena::Get().ProcessTextureQueue(nullptr);
                if (preview_bitmap.is_active() &&
                    preview_bitmap.texture() != 0) {
                  ImGui::Separator();
                  const float kThumbnailSize = gui::ScaledPx(144.0f);
                  ImGui::Image((ImTextureID)(intptr_t)preview_bitmap.texture(),
                               ImVec2(kThumbnailSize, kThumbnailSize));
                }
              }
            }

            ImGui::EndTooltip();
          }
        } else {
          // Empty cell
          draw_list->AddRectFilled(
              cell_min, cell_max,
              ImGui::ColorConvertFloat4ToU32(theme.agent.panel_bg_darker));
        }

        room_index++;
      }
    }

    if (split && ImGui::BeginPopup("##SplitInspector")) {
      DrawSplitRoomInspector(*census_rom, *split);
      ImGui::EndPopup();
    }
    // Cell buttons move the cursor. Reserve the grid once from its origin,
    // rather than adding another full grid below the last cell.
    ImGui::SetCursorScreenPos(grid_origin);
    ImGui::Dummy(ImVec2(panel_width, grid_height + y_offset));
    if (fixed_preview_mode_) {
      if (preview_height <= 0.0f &&
          ImGui::GetContentRegionAvail().y >= ImGui::GetTextLineHeight()) {
        ImGui::TextDisabled(
            "%03X  %s", preview_room_id_,
            dungeon_project_labels::GetRoomLabel(project_, preview_room_id_)
                .c_str());
      }
      ImGui::EndChild();
      DrawFixedPreview(preview_height);
    }
    DrawExchange();
    ownership_menu_.DrawNewDungeonPopup();
  }

  void AppendArrivals(int id, std::vector<gui::MenuItemSpec>& items) {
    if (!arrivals_)
      return;
    auto choices = arrivals_(id);
    if (choices.empty())
      return;
    if (choices.size() == 1) {
      items.push_back(std::move(choices.front()));
      return;
    }
    gui::MenuItemSpec group;
    group.label = tr("Entrance cameras");
    group.subitems = std::move(choices);
    items.push_back(std::move(group));
  }

  void RequestExchange(int other) {
    if (!on_exchange_)
      return;
    // The open room swaps with the clicked one. Clicking the open room itself
    // leaves the partner to pick in the dialog.
    const bool pair = current_room_id_ && IsExchangeRoom(*current_room_id_) &&
                      *current_room_id_ != other;
    exchange_from_ = pair ? *current_room_id_ : other;
    exchange_to_ = pair ? other : -1;
    exchange_input_[0] = '\0';
    if (pair)
      absl::SNPrintF(exchange_input_, sizeof(exchange_input_), "%03X", other);
    request_exchange_ = true;
  }

  bool IsExchangeRoom(int id) const {
    return id >= 0 &&
           id < static_cast<int>(rooms_ ? rooms_->size()
                                        : DungeonRoomStore::kRoomCount);
  }

  void PrepareExchange() {
    exchange_ = {};
    exchange_review_.clear();
    if (!IsExchangeRoom(exchange_to_) || exchange_to_ == exchange_from_) {
      exchange_review_ = tr("Choose the room to swap with.");
      return;
    }
    auto prepared =
        on_exchange_(exchange_from_, exchange_to_, &exchange_review_);
    if (prepared.ok())
      exchange_ = std::move(*prepared);
    else
      exchange_review_ = std::string(prepared.status().message());
  }

  void DrawExchangeRoom(int id) {
    ImGui::Text("$%03X  %s", id,
                dungeon_project_labels::GetRoomLabel(project_, id).c_str());
    if (const auto dungeon =
            dungeon_project_labels::GetDungeonNameForRoom(project_, id);
        !dungeon.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s", dungeon.c_str());
    }
  }

  void DrawExchangePartnerPicker() {
    int chosen = exchange_to_;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
    if (ImGui::InputTextWithHint(tr("Swap with"), tr("Room"), exchange_input_,
                                 sizeof(exchange_input_),
                                 ImGuiInputTextFlags_CharsHexadecimal |
                                     ImGuiInputTextFlags_CharsUppercase |
                                     ImGuiInputTextFlags_AutoSelectAll)) {
      if (!absl::SimpleHexAtoi(exchange_input_, &chosen))
        chosen = -1;
    }
    gui::AutoRegisterLastItem("input", "MatrixSwapPartner");
    ImGui::SameLine();
    if (const auto* census = census_.data()) {
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
      if (ImGui::BeginCombo("##FreeRooms", tr("Free rooms"))) {
        for (const auto& entry : census->rooms) {
          if (entry.status == zelda3::RoomCensusStatus::kInUse ||
              entry.room_id == exchange_from_ ||
              !IsExchangeRoom(entry.room_id) ||
              !exchange_routes::CheckRoom(*rooms_->rom(), entry.room_id).ok())
            continue;
          const auto label =
              absl::StrFormat("$%03X  %s", entry.room_id,
                              entry.status == zelda3::RoomCensusStatus::kFree
                                  ? tr("free")
                                  : tr("reclaimable"));
          if (ImGui::Selectable(label.c_str(), entry.room_id == exchange_to_)) {
            chosen = entry.room_id;
            absl::SNPrintF(exchange_input_, sizeof(exchange_input_), "%03X",
                           chosen);
          }
        }
        ImGui::EndCombo();
      }
      gui::AutoRegisterLastItem("combo", "MatrixSwapFreeRooms");
    } else {
      ImGui::TextDisabled("%s", census_.error().empty()
                                    ? tr("Finding free rooms...")
                                    : tr("Free rooms unavailable"));
    }
    if (chosen != exchange_to_) {
      exchange_to_ = chosen;
      PrepareExchange();
    }
  }

  void DrawExchange() {
    const char* title = tr("Swap room data##MatrixExchange");
    if (request_exchange_ && on_exchange_) {
      request_exchange_ = false;
      PrepareExchange();
      ImGui::OpenPopup(title);
    }
    const bool open = ImGui::BeginPopupModal(title, nullptr,
                                             ImGuiWindowFlags_AlwaysAutoResize);
    census_.SetNeeded(open);
    if (!open)
      return;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 28);
    DrawExchangeRoom(exchange_from_);
    if (IsExchangeRoom(exchange_to_))
      DrawExchangeRoom(exchange_to_);
    DrawExchangePartnerPicker();
    ImGui::Separator();
    ImGui::TextUnformatted(exchange_review_.c_str());
    if (exchange_) {
      ImGui::Separator();
      ImGui::TextUnformatted(tr(
          "Moves the room contents, graphics settings, tags, stairs, pit "
          "destinations, collision and water. Names and dungeons follow when "
          "you save. One undo restores both rooms."));
      ImGui::TextUnformatted(
          tr("Room numbers, incoming links, neighbors and game code stay put. "
             "Check arrivals and room-specific events. Use File > Save for "
             "both rooms."));
      if (ImGui::Button(tr("Swap both rooms"))) {
        const auto status = exchange_();
        exchange_ = {};
        if (status.ok()) {
          InvalidatePreviewCache();
          ImGui::CloseCurrentPopup();
        } else {
          exchange_review_ = std::string(status.message());
        }
      }
      gui::AutoRegisterLastItem("button", "MatrixSwapBoth");
      ImGui::SameLine();
    }
    if (ImGui::Button(exchange_ ? tr("Cancel") : tr("Close")) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      exchange_ = {};
      ImGui::CloseCurrentPopup();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
  }

  void DrawSplitRoomInspector(Rom& rom,
                              const zelda3::Oosr2RoomInspection& view) {
    const bool editable = (on_expanded_object_ || on_expanded_creation_) &&
                          zelda3::HasStagedSplitRoomLoaders(rom);
    ImGui::TextDisabled("%s", editable ? "OOSR v2   $128–$14F"
                                       : "OOSR v2   $128–$14F   Read-only");
    std::vector<gui::MenuItemSpec> arrivals;
    AppendArrivals(inspected_room_, arrivals);
    ownership_menu_.Append(project_, inspected_room_, arrivals);
    gui::RenderMenuItems(arrivals);
    if (on_exchange_ && ImGui::MenuItem(tr("Swap Room Data..."))) {
      RequestExchange(inspected_room_);
      ImGui::CloseCurrentPopup();
      return;
    }
    const auto info = view.Read(inspected_room_);
    ImGui::Text("$%03X  %s", inspected_room_,
                zelda3::GetRoomLabel(inspected_room_).c_str());
    if (!info.ok()) {
      ImGui::TextWrapped("%s", std::string(info.status().message()).c_str());
    } else if (!info->staged) {
      ImGui::TextUnformatted(tr("Unstaged header"));
      if (editable && on_expanded_creation_ &&
          inspected_room_ == zelda3::kQualifiedSplitRoomCreationSlot) {
        if (ImGui::Button(tr("Create empty room"))) {
          edit_error_ =
              std::string(on_expanded_creation_(inspected_room_).message());
        }
        gui::AutoRegisterLastItem("button", "Create expanded room");
      }
    } else {
      ImGui::TextUnformatted(info->empty_objects ? tr("Empty object stream")
                                                 : tr("Staged room"));
      ImGui::Text("Palette $%02X   Blockset $%02X   Spriteset $%02X",
                  info->palette, info->blockset, info->spriteset);
      ImGui::Text("Objects $%06X   Doors $%06X", info->objects, info->doors);
      ImGui::Text("Sprites $%06X   Message $%04X", info->sprites,
                  info->message);
      if (editable && on_expanded_object_) {
        ImGui::InputInt(tr("Object ID (hex)"), &placement_.id, 0, 0,
                        ImGuiInputTextFlags_CharsHexadecimal);
        ImGui::InputInt(tr("Tile X"), &placement_.x);
        ImGui::InputInt(tr("Tile Y"), &placement_.y);
        ImGui::InputInt(tr("Object size"), &placement_.size);
        if (ImGui::Button(tr("Add object to primary layer"))) {
          edit_error_ = std::string(
              on_expanded_object_(inspected_room_, placement_).message());
        }
        gui::AutoRegisterLastItem("button", "Add expanded room object");
      }
    }
    if (!edit_error_.empty())
      ImGui::TextWrapped("%s", edit_error_.c_str());
  }
  std::function<absl::Status(int, zelda3::SplitRoomObjectPlacement)>
      on_expanded_object_;
  std::function<absl::Status(int)> on_expanded_creation_;
  zelda3::SplitRoomObjectPlacement placement_{0xC8, 16, 16, 0};
  std::string edit_error_;
  int inspected_room_ = zelda3::kLegacyDungeonRoomCount;

 public:
  void SetRooms(DungeonRoomStore* rooms) {
    if (rooms_ != rooms) {
      exchange_ = {};
      request_exchange_ = false;
      exchange_review_.clear();
      rooms_ = rooms;
      census_.Invalidate();
      InvalidatePreviewCache();
    }
  }

 private:
  friend class RoomMatrixContentTestPeer;

  void DrawFixedPreview(float height) {
    if (height <= 0.0f)
      return;
    const bool open = ImGui::BeginChild(
        "##RoomMatrixFixedPreview", ImVec2(0, height), ImGuiChildFlags_None,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (open) {
      const std::string caption = absl::StrFormat(
          "%03X  %s", preview_room_id_,
          dungeon_project_labels::GetRoomLabel(project_, preview_room_id_));
      const ImVec2 position = ImGui::GetCursorScreenPos();
      const ImVec2 label_size(ImGui::GetContentRegionAvail().x,
                              ImGui::GetTextLineHeight());
      auto* draw_list = ImGui::GetWindowDrawList();
      draw_list->PushClipRect(
          position,
          ImVec2(position.x + label_size.x, position.y + label_size.y), true);
      draw_list->AddText(position, ImGui::GetColorU32(ImGuiCol_TextDisabled),
                         caption.c_str());
      draw_list->PopClipRect();
      ImGui::Dummy(label_size);
      const ImVec2 available = ImGui::GetContentRegionAvail();
      const float size = std::max(0.0f, std::min(available.x, available.y));
      if (size > 0.0f) {
        if (auto* room = HoverPreviewRoom(preview_room_id_)) {
          auto& bitmap =
              PrepareCanonicalRoomComposite(*room, tooltip_composite_output_);
          gfx::EnsureCompositeBitmapTextureQueued(bitmap);
          gfx::Arena::Get().ProcessTextureQueue(nullptr);
          if (bitmap.is_active() && bitmap.texture() != 0) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                                 (available.x - size) * 0.5f);
            ImGui::Image((ImTextureID)(intptr_t)bitmap.texture(),
                         ImVec2(size, size));
          }
        }
      }
    }
    ImGui::EndChild();
  }

  // Every preview owns its room. Loaded rooms contribute their current authored
  // document, while unopened rooms load privately without losing pending imports
  // or materializing a room in the shared store.
  zelda3::Room* HoverPreviewRoom(int room_id) {
    Rom* rom = rooms_ ? rooms_->rom() : nullptr;
    if (rom == nullptr || !rom->is_loaded() || room_id < 0 ||
        room_id >= static_cast<int>(rooms_->size())) {
      return nullptr;
    }
    const auto* source = rooms_->GetIfMaterialized(room_id);
    std::optional<DungeonRoomDocument> document;
    if (source && source->IsLoaded())
      document = CaptureDungeonRoomDocument(*source);
    const bool document_changed =
        document.has_value() != hover_preview_document_.has_value() ||
        (document &&
         !SameDungeonRoomDocument(*document, *hover_preview_document_));
    if (!hover_preview_room_ || hover_preview_room_->id() != room_id ||
        hover_preview_room_->rom() != rom || document_changed) {
      tooltip_composite_output_.Retire();
      hover_preview_room_ =
          std::make_unique<zelda3::Room>(zelda3::LoadRoomFromRom(rom, room_id));
      hover_preview_room_->SetGameData(rooms_->game_data());
      if (document)
        ApplyDungeonRoomDocument(*hover_preview_room_, *document);
      // LoadRoomFromRom leaves sprites out, and an open room may not have read
      // its own yet.
      if (!document || !source->AreSpritesLoaded())
        hover_preview_room_->LoadSprites();
      hover_preview_document_ = std::move(document);
    }
    if (hover_preview_room_->game_data() != rooms_->game_data()) {
      tooltip_composite_output_.Retire();
      hover_preview_room_->SetGameData(rooms_->game_data());
      hover_preview_room_->MarkGraphicsDirty();
    }
    if (source) {
      if (hover_preview_room_->graphics_sheet_overrides() !=
          source->graphics_sheet_overrides()) {
        hover_preview_room_->SetGraphicsSheetOverrides(
            source->graphics_sheet_overrides());
      }
    } else if (!hover_preview_room_->graphics_sheet_overrides().empty()) {
      hover_preview_room_->SetGraphicsSheetOverrides({});
    }
    if (source && !source->IsLoaded()) {
      auto pending = CaptureDungeonRoomDocument(*hover_preview_room_);
      if (source->custom_collision_dirty() || source->has_custom_collision())
        pending.collision = source->custom_collision();
      if (source->water_fill_dirty() || source->water_fill_zone().has_data)
        pending.water = source->water_fill_zone();
      ApplyDungeonRoomDocument(*hover_preview_room_, pending);
    }
    const uint8_t blockset = preview_entrance_blockset_resolver_
                                 ? preview_entrance_blockset_resolver_(room_id)
                             : source ? source->render_entrance_blockset()
                                      : 0xFF;
    hover_preview_room_->SetRenderEntranceBlockset(blockset);
    if (prepare_preview_room_)
      prepare_preview_room_(*hover_preview_room_);
    return hover_preview_room_.get();
  }

  const project::YazeProject* project_ = nullptr;
  std::function<uint8_t(int)> preview_entrance_blockset_resolver_;
  std::function<void(zelda3::Room&)> prepare_preview_room_;
  std::unique_ptr<zelda3::Room> hover_preview_room_;
  std::optional<DungeonRoomDocument> hover_preview_document_;
  int preview_room_id_ = -1;
  int preview_owner_id_ = -1;
  bool show_room_preview_ = false;
  bool full_palette_ = false;
  bool fixed_preview_mode_ = false;
  float requested_preview_height_ = 144.0f;
  void DrawMatrixHeader(Rom* rom) {
    const float button_width = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const bool has_filter = search_filter_[0] != '\0';
    ImGui::SetNextItemWidth(
        std::max(1.0f, ImGui::GetContentRegionAvail().x -
                           (button_width + spacing) * (has_filter ? 2 : 1)));
    ImGui::InputTextWithHint("##RoomSearch", "Room ID or name...",
                             search_filter_, IM_ARRAYSIZE(search_filter_));
    if (has_filter) {
      ImGui::SameLine();
      if (gui::SmallIconButton(ICON_MD_CLOSE "##ClearFilter", button_width))
        search_filter_[0] = '\0';
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip(tr("Clear room filter"));
    }
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_MORE_HORIZ "##MatrixOptions",
                             button_width))
      ImGui::OpenPopup("##MatrixOptionsPopup");
    gui::AutoRegisterLastItem("button", "Room matrix options");
    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::TextUnformatted(tr("Room matrix options"));
      ImGui::TextDisabled("%d loaded rooms",
                          rooms_ ? static_cast<int>(rooms_->LoadedCount())
                                 : active_rooms_->Size);
      if (const auto meta = GetRoomMetadata(*current_room_id_))
        ImGui::TextDisabled("Palette %02X / Room GFX %02X", meta->first,
                            meta->second);
      ImGui::TextDisabled(
          "Click a room to open. Double-click for a separate panel.");
      ImGui::EndTooltip();
    }
    if (ImGui::BeginPopup("##MatrixOptionsPopup")) {
      if (fixed_preview_mode_) {
        ImGui::MenuItem(tr("Room preview"), nullptr, &show_room_preview_);
        gui::AutoRegisterLastItem("menuitem", "Room preview");
        ImGui::SetItemTooltip("%s", tr("Keep the preview below the grid "
                                       "instead of beside the cursor."));
      }
      ImGui::Checkbox(tr("Full palette colors"), &full_palette_);
      ImGui::TextDisabled("Open rooms are underlined in soft mode.");
      ImGui::TextUnformatted("Accent outline: current room");
      ImGui::Separator();
      census_.DrawControls(rom);
      ImGui::Separator();
      playtest_.DrawControls();
      ImGui::EndPopup();
    }
  }

  // Census marks: free/reclaimable outline, largest-free-block halo, orphan
  // corner.
  void DrawCensusCellMarks(ImDrawList* draw_list, int room_id,
                           const ImVec2& cell_min, const ImVec2& cell_max,
                           bool matches_filter, const gui::Theme& theme) const {
    const ImU32 dim_target =
        ImGui::ColorConvertFloat4ToU32(theme.agent.panel_bg_darker);
    if (census_.InLargestFreeBlock(room_id)) {
      draw_list->AddRect(
          ImVec2(cell_min.x - 1.5f, cell_min.y - 1.5f),
          ImVec2(cell_max.x + 1.5f, cell_max.y + 1.5f),
          RoomMatrixCensusOverlay::BlockHaloColor(matches_filter ? 0.5f : 0.2f),
          0.0f, 2.0f);
    }
    if (auto outline = census_.StatusOutline(room_id); outline.has_value()) {
      ImU32 color = *outline;
      if (!matches_filter) {
        color = BlendRoomColor(color, dim_target, 0.55f);
      }
      const bool can_inset =
          (cell_max.x - cell_min.x > 2.0f) && (cell_max.y - cell_min.y > 2.0f);
      const ImVec2 outline_min =
          can_inset ? ImVec2(cell_min.x + 1.0f, cell_min.y + 1.0f) : cell_min;
      const ImVec2 outline_max =
          can_inset ? ImVec2(cell_max.x - 1.0f, cell_max.y - 1.0f) : cell_max;
      draw_list->AddRect(outline_min, outline_max, color, 0.0f, 2.0f);
    }
    if (census_.IsOrphan(room_id)) {
      const float corner = std::max(4.0f, (cell_max.x - cell_min.x) * 0.3f);
      ImU32 color = RoomMatrixCensusOverlay::OrphanMarkColor();
      if (!matches_filter) {
        color = BlendRoomColor(color, dim_target, 0.55f);
      }
      draw_list->AddTriangleFilled(ImVec2(cell_max.x - corner, cell_min.y),
                                   ImVec2(cell_max.x, cell_min.y),
                                   ImVec2(cell_max.x, cell_min.y + corner),
                                   color);
    }
  }

  bool MatchesSearchFilter(int room_id) const {
    if (search_filter_[0] == '\0') {
      return true;
    }

    const std::string filter = NormalizeForSearch(search_filter_);
    char id_buf[16];
    snprintf(id_buf, sizeof(id_buf), "%03X", room_id);
    char hex_buf[16];
    snprintf(hex_buf, sizeof(hex_buf), "0x%03X", room_id);
    char compact_hex_buf[16];
    snprintf(compact_hex_buf, sizeof(compact_hex_buf), "0x%X", room_id);

    const std::string room_label = NormalizeForSearch(
        dungeon_project_labels::GetRoomLabel(project_, room_id));
    const std::string dungeon = NormalizeForSearch(
        dungeon_project_labels::GetDungeonNameForRoom(project_, room_id));
    const std::string id_text = NormalizeForSearch(id_buf);
    const std::string hex_text = NormalizeForSearch(hex_buf);
    const std::string compact_hex_text = NormalizeForSearch(compact_hex_buf);
    return room_label.find(filter) != std::string::npos ||
           dungeon.find(filter) != std::string::npos ||
           id_text.find(filter) != std::string::npos ||
           hex_text.find(filter) != std::string::npos ||
           compact_hex_text.find(filter) != std::string::npos;
  }

  static std::string NormalizeForSearch(const std::string& value) {
    std::string lowered;
    lowered.reserve(value.size());
    for (unsigned char ch : value) {
      lowered.push_back(static_cast<char>(std::tolower(ch)));
    }
    return lowered;
  }

  // Keep palette hues distinct against a dark workspace. Compress the
  // brightness range separately from chroma so the small hex IDs can use
  // consistent dark ink even on the brown and purple dungeon palettes.
  static ImU32 SoftenPaletteSwatch(ImU32 swatch) {
    auto c = ImGui::ColorConvertU32ToFloat4(swatch);
    const float luma = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
    const float target = 0.57f + 0.22f * luma;
    const float peak = std::max({c.x, c.y, c.z}) - luma;
    const float chroma =
        peak > 0.0f
            ? std::min(
                  {1.65f, (1.0f - target) / peak,
                   target / std::max(0.001f, luma - std::min({c.x, c.y, c.z}))})
            : 0.0f;
    const auto soften = [=](float channel) {
      return target + chroma * (channel - luma);
    };
    return ImGui::ColorConvertFloat4ToU32(
        ImVec4(soften(c.x), soften(c.y), soften(c.z), c.w));
  }

  static ImU32 BlendRoomColor(ImU32 source, ImU32 target, float blend) {
    ImVec4 src = ImGui::ColorConvertU32ToFloat4(source);
    ImVec4 dst = ImGui::ColorConvertU32ToFloat4(target);
    src.x = (src.x * (1.0f - blend)) + (dst.x * blend);
    src.y = (src.y * (1.0f - blend)) + (dst.y * blend);
    src.z = (src.z * (1.0f - blend)) + (dst.z * blend);
    src.w = 1.0f;
    return ImGui::ColorConvertFloat4ToU32(src);
  }

  std::optional<std::pair<int, int>> GetRoomMetadata(int room_id) const {
    if (!rooms_ || room_id < 0 || room_id >= static_cast<int>(rooms_->size())) {
      return std::nullopt;
    }

    if (const auto* room = rooms_->GetIfLoaded(room_id); room != nullptr) {
      return std::make_pair(static_cast<int>(room->palette()),
                            static_cast<int>(room->blockset()));
    }

    Rom* rom = rooms_->rom();
    if (rom == nullptr || !rom->is_loaded()) {
      return std::nullopt;
    }

    zelda3::Room header_room = zelda3::LoadRoomHeaderFromRom(rom, room_id);
    return std::make_pair(static_cast<int>(header_room.palette()),
                          static_cast<int>(header_room.blockset()));
  }

  // ZScream's MapPicturebox uses CGRAM [4, 2]: the fourth opaque
  // color in the first dungeon row (stored index 3; transparent is implicit).
  // Resolve the palette through the same two-level lookup as Room rendering.
  // Header-only reads avoid materializing/rendering all 296 rooms, and reading
  // GameData each frame keeps unsaved palette edits visible immediately.
  ImU32 GetSplitRoomColor(int room_id, Rom& rom,
                          const zelda3::Oosr2RoomInspection::RoomInfo& row,
                          const gui::Theme& theme) const {
    if (rooms_ && rooms_->game_data()) {
      const auto& palettes = rooms_->game_data()->palette_groups.dungeon_main;
      if (!palettes.empty()) {
        int palette_id = 0;
        if (room_id >= 0 && room_id < static_cast<int>(rooms_->size())) {
          if (const auto* loaded = rooms_->GetIfLoaded(room_id)) {
            palette_id = loaded->ResolveDungeonPaletteId();
          } else {
            zelda3::Room temp_room(room_id, &rom, rooms_->game_data());
            palette_id = temp_room.ResolveDungeonPaletteIdFor(row.palette);
          }
        } else {
          zelda3::Room temp_room(room_id, &rom, rooms_->game_data());
          palette_id = temp_room.ResolveDungeonPaletteIdFor(row.palette);
        }
        if (palette_id >= 0 && palette_id < static_cast<int>(palettes.size())) {
          const auto& palette = palettes.palette_ref(palette_id);
          if (palette.size() > 3) {
            const auto color = palette[3].rgb();
            return IM_COL32(color.x, color.y, color.z, 255);
          }
        }
      }
    }
    return ImGui::ColorConvertFloat4ToU32(theme.agent.panel_bg);
  }

  ImU32 GetRoomColor(int room_id, const gui::Theme& theme) const {
    if (rooms_ && rooms_->rom() && rooms_->rom()->is_loaded() &&
        rooms_->game_data() && room_id >= 0 &&
        room_id < static_cast<int>(rooms_->size())) {
      const auto& palettes = rooms_->game_data()->palette_groups.dungeon_main;
      if (!palettes.empty()) {
        int palette_id;
        if (const auto* room = rooms_->GetIfLoaded(room_id)) {
          palette_id = room->ResolveDungeonPaletteId();
        } else {
          auto header = zelda3::LoadRoomHeaderFromRom(rooms_->rom(), room_id);
          header.SetGameData(rooms_->game_data());
          palette_id = header.ResolveDungeonPaletteId();
        }
        const auto& palette = palettes.palette_ref(palette_id);
        if (palette.size() > 3) {
          const auto color = palette[3].rgb();
          return IM_COL32(color.x, color.y, color.z, 255);
        }
      }
    }
    return ImGui::ColorConvertFloat4ToU32(theme.agent.panel_bg);
  }

  int* current_room_id_ = nullptr;
  ImVector<int>* active_rooms_ = nullptr;
  DungeonRoomStore* rooms_ = nullptr;
  std::function<void(int)> on_room_selected_;
  ArrivalMenu arrivals_;
  ExchangeCallback on_exchange_;
  ExchangeCommand exchange_;
  std::string exchange_review_;
  int exchange_from_ = -1;
  int exchange_to_ = -1;
  char exchange_input_[4] = {};
  RoomOwnershipMenu ownership_menu_;
  bool request_exchange_ = false;
  std::function<void(int, int)> on_room_swap_;
  std::function<void(int, RoomSelectionIntent)> on_room_intent_;
  RoomCompositeOutput tooltip_composite_output_;
  RoomMatrixCensusOverlay census_;
  RoomMatrixPlaytestOverlay playtest_;
  bool navigation_shortcut_focus_ = false;
  int navigation_shortcut_last_draw_frame_ = -1;
  char search_filter_[64] = "";
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_MATRIX_CONTENT_H_
