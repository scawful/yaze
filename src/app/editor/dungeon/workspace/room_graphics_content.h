#ifndef YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_GRAPHICS_CONTENT_H_
#define YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_GRAPHICS_CONTENT_H_

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/backend/irenderer.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/icons.h"
#include "app/gui/layout/adaptive_sheet_layout.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/graphics_kit_index.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/gfx_sheet_inventory.h"

namespace yaze {
namespace editor {

class DungeonEditorV2;

/**
 * @class RoomGraphicsContent
 * @brief WindowContent for displaying room graphics blocks
 *
 * This panel shows the graphics blocks used by the current room,
 * displaying an adaptive grid of 128x32 graphics blocks.
 *
 * @see WindowContent - Base interface
 */
class RoomGraphicsContent : public WindowContent {
 public:
  // Default constructor for ContentRegistry self-registration
  RoomGraphicsContent()
      : room_gfx_canvas_("##RoomGfxCanvasPanel", ImVec2(256 + 1, 256 + 1)) {}

  // Legacy constructor for direct instantiation
  RoomGraphicsContent(int* current_room_id, DungeonRoomStore* rooms,
                      gfx::IRenderer* renderer = nullptr)
      : current_room_id_(current_room_id),
        rooms_(rooms),
        renderer_(renderer),
        room_gfx_canvas_("##RoomGfxCanvasPanel", ImVec2(256 + 1, 256 + 1)) {}

  ~RoomGraphicsContent() override;

  /**
   * @brief Set the current palette group for graphics rendering
   * @param group The palette group from the current room
   */
  void SetCurrentPaletteGroup(const gfx::PaletteGroup& group) {
    current_palette_group_ = group;
    palette_dirty_ = true;
  }

  using AssignmentCallback = std::function<absl::Status(int, int, int)>;
  void SetAssignmentCallback(AssignmentCallback callback) {
    assignment_callback_ = std::move(callback);
  }
  using UsageCallback =
      std::function<absl::StatusOr<zelda3::RoomsetUsageReport>(int)>;
  void SetUsageCallback(UsageCallback callback) {
    usage_callback_ = std::move(callback);
  }
  using KitIndexProvider = std::function<const zelda3::GraphicsKitIndex*()>;
  void SetGraphicsKitIndexProvider(KitIndexProvider provider) {
    kit_index_provider_ = std::move(provider);
  }
  using KitListProvider = std::function<std::vector<std::string>()>;
  using KitPreviewApplyCallback =
      std::function<absl::Status(int, std::string_view)>;
  using KitPreviewClearCallback = std::function<void(int)>;
  void SetKitPreviewCallbacks(KitListProvider list_kits,
                              KitPreviewApplyCallback apply_preview,
                              KitPreviewClearCallback clear_preview) {
    kit_list_provider_ = std::move(list_kits);
    kit_apply_callback_ = std::move(apply_preview);
    kit_clear_callback_ = std::move(clear_preview);
  }
  using SlotSheetActionCallback = std::function<void(int)>;
  void SetSlotActionCallbacks(SlotSheetActionCallback open_in_graphics_editor,
                              SlotSheetActionCallback import_image_for_sheet) {
    slot_open_callback_ = std::move(open_in_graphics_editor);
    slot_import_callback_ = std::move(import_image_for_sheet);
  }
  // Workspace content can outlive its session during terminal teardown.
  void DetachRuntimeContext();

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "dungeon.room_graphics"; }
  std::string GetDisplayName() const override { return "Room Graphics"; }
  std::string GetIcon() const override { return ICON_MD_IMAGE; }
  std::string GetEditorCategory() const override { return "Dungeon"; }
  int GetPriority() const override { return 50; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  float GetPreferredWidth() const override { return 440.0f; }

  // ==========================================================================
  // WindowContent Drawing
  // ==========================================================================

  void Draw(bool* p_open) override;

 private:
  friend struct RoomGraphicsContentTestAccess;

  struct SheetPreviewMetadata {
    uint8_t block_id = 0;
    size_t source_offset = 0;
    int width = 0;
    int height = 0;
    int nonzero_pixels = 0;
    int palette_colors = 0;
    bool bitmap_active = false;
    bool has_surface = false;
    bool has_texture = false;
  };

  void RefreshSheetPreviews(const zelda3::Room& room);
  void DrawAssignmentControls(zelda3::Room& room,
                              const zelda3::RoomGraphicsSummary& summary);
  void DrawAssignmentPicker(const zelda3::Room& room);
  void DrawSharedUsage(int roomset);
  void ClearPickerPreviews();
  void ApplyCatalogArtDropToSlot(zelda3::Room& room, int slot,
                                 const gui::CatalogArtDragPayload& payload,
                                 const zelda3::RoomGraphicsSummary& summary);

  int* current_room_id_ = nullptr;
  DungeonRoomStore* rooms_ = nullptr;
  gfx::IRenderer* renderer_ = nullptr;
  gui::Canvas room_gfx_canvas_;
  std::array<gfx::Bitmap, 16> sheet_previews_;
  std::array<SheetPreviewMetadata, 16> sheet_preview_metadata_{};
  std::array<uint8_t, 16> preview_block_ids_{};
  int preview_room_id_ = -1;
  uint64_t preview_graphics_revision_ = 0;
  bool preview_cache_valid_ = false;
  bool show_source_trace_ = false;
  bool runtime_detached_ = false;
  int selected_slot_ = 3;
  int selection_room_ = -1;
  int selection_group_ = -1;
  int pending_sheet_ = -1;
  bool show_picker_ = false;
  std::string assignment_error_;
  std::string preview_kit_selected_;
  std::string preview_kit_status_;
  bool preview_kit_error_ = false;
  std::string catalog_drop_status_;
  bool catalog_drop_error_ = false;
  AssignmentCallback assignment_callback_;
  UsageCallback usage_callback_;
  KitIndexProvider kit_index_provider_;
  KitListProvider kit_list_provider_;
  KitPreviewApplyCallback kit_apply_callback_;
  KitPreviewClearCallback kit_clear_callback_;
  SlotSheetActionCallback slot_open_callback_;
  SlotSheetActionCallback slot_import_callback_;
  std::map<int, gfx::Bitmap> picker_previews_;
  gui::AdaptiveSheetScaleMode sheet_scale_mode_ =
      gui::AdaptiveSheetScaleMode::kFit;

  // Palette tracking for proper sheet coloring
  gfx::PaletteGroup current_palette_group_;
  bool palette_dirty_ = true;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_GRAPHICS_CONTENT_H_
