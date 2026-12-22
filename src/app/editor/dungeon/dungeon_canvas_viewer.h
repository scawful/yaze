#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_CANVAS_VIEWER_H
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_CANVAS_VIEWER_H

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>
#include "app/editor/sprite/actor_canvas_preview.h"
#include "zelda3/sprite/sprite_directory.h"

#include "app/editor/dungeon/castle_guard_view.h"
#include "app/editor/dungeon/d4_water_preview.h"
#include "app/editor/dungeon/dungeon_abyss_gbc_controls.h"
#include "app/editor/dungeon/dungeon_entrance_camera.h"
#include "app/editor/dungeon/dungeon_mechanic_collision.h"
#include "app/editor/dungeon/dungeon_project_wall_kit_controls.h"
#include "app/editor/dungeon/dungeon_proposal_markup.h"
#include "app/editor/dungeon/dungeon_proposal_overlay.h"
#include "app/editor/dungeon/dungeon_room_composite.h"
#include "app/editor/dungeon/dungeon_room_edit.h"
#include "app/editor/dungeon/inspectors/dungeon_chest_editor.h"
#include "app/editor/dungeon/inspectors/dungeon_connection_editor.h"
#include "app/editor/dungeon/inspectors/dungeon_room_transfer_editor.h"
#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"
#include "app/editor/editor.h"
#include "app/gfx/backend/irenderer.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/canvas/canvas_touch_handler.h"
#include "core/project.h"
#include "dungeon_object_interaction.h"
#include "dungeon_rendering_helpers.h"
#include "dungeon_room_store.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/lru_cache.h"
#include "zelda3/dungeon/dungeon_editor_system.h"
#include "zelda3/dungeon/dungeon_layout_lints.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/game_data.h"
#include "zelda3/sprite/sprite_oam_tables.h"

// Room-based plans and tools must follow canvas.h's ImGui math configuration.
#include "app/editor/annotation/annotation_canvas_tool.h"
#include "app/editor/dungeon/dungeon_connection_edit.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"
#include "app/editor/dungeon/room_state_preview.h"
#include "app/editor/dungeon/ui/crumble/crumble_floor_view.h"
#include "app/editor/dungeon/ui/minecart/minecart_canvas_tool.h"
#include "app/editor/dungeon/ui/minecart/minecart_collision_tool.h"

namespace yaze {
namespace editor {

namespace dungeon_art {
struct Picker;
}
class MinecartTrackEditorPanel;
class DungeonCanvasViewerTestPeer;

enum class DungeonConnectedLinkType : uint8_t {
  Door,
  Staircase,
  Holewarp,
};

struct DungeonConnectedRoomLink {
  int from_room_id = -1;
  int to_room_id = -1;
  DungeonConnectedLinkType type = DungeonConnectedLinkType::Door;
  zelda3::DoorDirection direction = zelda3::DoorDirection::North;
  // Provenance fields populated by CollectDungeonConnectedRoomLinkDiagnostics
  // for hover tooltips and issue reports. Defaults represent "not applicable".
  int slot_index = -1;     // Staircase slot 0..3, -1 otherwise.
  int16_t object_id = -1;  // Placed staircase tile-object id, -1 otherwise.
  int door_index = -1;     // Index in room.GetDoors() for Door links.
  zelda3::DoorType door_type = zelda3::DoorType::NormalDoor;
};

// Discriminator for staircase configuration anomalies surfaced through
// CollectDungeonConnectedRoomLinkDiagnostics. Each kind explains a different
// failure mode the runtime silently ignores.
enum class DungeonStaircaseIssueKind : uint8_t {
  // Header destination is non-zero but no placed interroom-stair object
  // consumes that slot. Runtime never traverses the link.
  UnusedHeader,
  // Placed interroom-stair object exists but its resolved destination is out
  // of range. A consumed zero byte is valid room $000 or $100.
  MissingDestination,
  // Placed interroom-stair object beyond the 4 header slots. The runtime
  // can only consume four; extras can never be reached.
  ExtraPlacedObject,
  // Placed interroom-stair object whose destination Yaze cannot tell, because
  // the ROM's stair code is neither the stock loader nor a supported override.
  // The header byte itself may be fine.
  UnreadableStairCode,
};

// Captures one anomaly found while resolving a room's staircase connectivity.
// Field meaning depends on `kind`; defaults represent "not applicable".
struct DungeonStaircaseIssue {
  int from_room_id = -1;
  DungeonStaircaseIssueKind kind = DungeonStaircaseIssueKind::UnusedHeader;
  int slot_index = -1;      // 0..3, or -1 for ExtraPlacedObject.
  int header_room_id = -1;  // Header destination value (raw, may be invalid).
  int16_t object_id = -1;   // Placed object id, -1 for UnusedHeader.
};

struct DungeonConnectedRoomLinkDiagnostics {
  std::vector<DungeonConnectedRoomLink> links;
  std::vector<DungeonStaircaseIssue> staircase_issues;
};

enum class DungeonIssueCategory : int {
  PaletteMismatch = 0,
  ObjectDrawMismatch = 1,
  DoorRenderMismatch = 2,
  EntityMismatch = 3,
  OverlayCollisionMismatch = 4,
  GeneralRoomRenderMismatch = 5,
};

inline constexpr std::array<const char*, 6> kDungeonIssueCategoryLabels = {{
    "Palette mismatch",
    "Object draw mismatch",
    "Door render mismatch",
    "Entity mismatch",
    "Overlay or collision mismatch",
    "General room render mismatch",
}};

constexpr int ToIssueCategoryIndex(DungeonIssueCategory category) {
  return static_cast<int>(category);
}

inline const char* GetIssueCategoryLabel(int index) {
  if (index < 0 ||
      index >= static_cast<int>(kDungeonIssueCategoryLabels.size())) {
    return kDungeonIssueCategoryLabels.back();
  }
  return kDungeonIssueCategoryLabels[static_cast<size_t>(index)];
}

inline DungeonIssueCategory GetDefaultSelectionIssueCategory(
    const DungeonObjectInteraction& object_interaction) {
  if (!object_interaction.GetSelectedObjectIndices().empty()) {
    return DungeonIssueCategory::ObjectDrawMismatch;
  }
  if (object_interaction.HasEntitySelection()) {
    switch (object_interaction.GetSelectedEntity().type) {
      case EntityType::Door:
        return DungeonIssueCategory::DoorRenderMismatch;
      case EntityType::Sprite:
      case EntityType::Item:
        return DungeonIssueCategory::EntityMismatch;
      default:
        break;
    }
  }
  return DungeonIssueCategory::GeneralRoomRenderMismatch;
}

std::vector<DungeonConnectedRoomLink> CollectDungeonConnectedRoomLinks(
    int room_id, const zelda3::Room& room,
    const std::function<bool(int, zelda3::DoorDirection)>& has_reciprocal_door,
    const zelda3::RoomLinkFacts* link_facts = nullptr,
    const std::set<uint8_t>& warp_tag_ids = {});

// Returns the same set of links as CollectDungeonConnectedRoomLinks plus any
// stale staircase header slots — i.e. header destinations with no placed
// interroom-stair object consuming them. Provenance fields on each returned
// link are populated for tooltip/issue-report surfacing.
DungeonConnectedRoomLinkDiagnostics CollectDungeonConnectedRoomLinkDiagnostics(
    int room_id, const zelda3::Room& room,
    const std::function<bool(int, zelda3::DoorDirection)>& has_reciprocal_door,
    const zelda3::RoomLinkFacts* link_facts = nullptr,
    const std::set<uint8_t>& warp_tag_ids = {});

// Renders a single connectivity link as a one-line human-readable description
// for tooltips and issue reports. Caller decides separator/heading.
std::string FormatDungeonConnectedLinkDescription(
    const DungeonConnectedRoomLink& link);

// Renders a staircase issue entry as a one-line warning for tooltips and
// issue reports.
std::string FormatDungeonStaircaseIssueDescription(
    const DungeonStaircaseIssue& issue);

// Returns the room id adjacent to `room_id` in the given direction, or -1 if
// no such neighbor exists within [0, room_count).
inline int NeighborRoomId(int room_id, zelda3::DoorDirection dir,
                          int room_count = zelda3::kNumberOfRooms) {
  if (room_id < 0 || room_id >= room_count) {
    return -1;
  }

  constexpr int kCols = 16;
  const int row = room_id / kCols;
  const int col = room_id % kCols;

  int candidate = -1;
  switch (dir) {
    case zelda3::DoorDirection::North:
      candidate = row > 0 ? room_id - kCols : -1;
      break;
    case zelda3::DoorDirection::South:
      candidate = room_id + kCols;
      break;
    case zelda3::DoorDirection::West:
      candidate = col > 0 ? room_id - 1 : -1;
      break;
    case zelda3::DoorDirection::East:
      candidate = col < kCols - 1 ? room_id + 1 : -1;
      break;
  }

  return (candidate >= 0 && candidate < room_count) ? candidate : -1;
}

// Returns the opposite cardinal direction (N<->S, E<->W).
inline zelda3::DoorDirection OppositeDir(zelda3::DoorDirection dir) {
  switch (dir) {
    case zelda3::DoorDirection::North:
      return zelda3::DoorDirection::South;
    case zelda3::DoorDirection::South:
      return zelda3::DoorDirection::North;
    case zelda3::DoorDirection::West:
      return zelda3::DoorDirection::East;
    case zelda3::DoorDirection::East:
      return zelda3::DoorDirection::West;
  }

  return zelda3::DoorDirection::North;
}

/**
 * @brief Handles the main dungeon canvas rendering and interaction
 */
enum class ObjectRenderMode {
  Manual,    // Use ObjectDrawer routines
  Emulator,  // Use SNES emulator
  Hybrid     // Emulator with manual fallback
};

class DungeonCanvasViewer {
  friend class MinecartPaletteWorkflowTestPeer;

 public:
  explicit DungeonCanvasViewer(Rom* rom = nullptr)
      : rom_(rom), object_interaction_(&canvas_) {
    object_interaction_.SetRom(rom);
    object_interaction_.SetDoorPairNavigationCallback(
        [this](int target_room, std::optional<size_t> target_door_index,
               int target_tile_x, int target_tile_y) {
          if (target_door_index &&
              NavigateToDoorConnectionTarget(target_room, *target_door_index)) {
            return;
          }
          NavigateToRoom(target_room);
          bool focused_target_door = false;
          if (target_door_index.has_value() && rooms_ != nullptr) {
            auto* target = rooms_->TryEnsureRoom(target_room);
            if (target != nullptr &&
                *target_door_index < target->GetDoors().size()) {
              const auto [x, y, width, height] =
                  target->GetDoors()[*target_door_index].GetEditorBounds();
              ScrollToTile((x + width / 2) / 8, (y + height / 2) / 8);
              TriggerCanvasPingRect(x, y, width, height);
              object_interaction_.SelectEntity(EntityType::Door,
                                               *target_door_index);
              focused_target_door = true;
            }
          }
          if (!focused_target_door && target_tile_x >= 0 &&
              target_tile_y >= 0) {
            ScrollToTile(target_tile_x, target_tile_y);
            TriggerCanvasPingRect(target_tile_x * 8, target_tile_y * 8, 24, 24);
          } else if (!focused_target_door) {
            TriggerChangePing();
          }
        });
    object_interaction_.SetObjectSelectionVisibilityPredicate(
        [this](int room_id, const zelda3::RoomObject& object) {
          const auto semantics =
              zelda3::GetEffectiveObjectLayerSemantics(object);
          auto is_visible = [this, room_id](zelda3::LayerType layer) {
            return IsLayerVisible(room_id, layer) &&
                   GetLayerBlendMode(room_id, layer) !=
                       zelda3::LayerBlendMode::Off;
          };
          switch (semantics.effective_bg_layer) {
            case zelda3::EffectiveBgLayer::kBg1:
              return is_visible(zelda3::LayerType::BG1_Objects);
            case zelda3::EffectiveBgLayer::kBg2:
              return is_visible(zelda3::LayerType::BG2_Objects);
            case zelda3::EffectiveBgLayer::kBothBg1Bg2:
              return is_visible(zelda3::LayerType::BG1_Objects) ||
                     is_visible(zelda3::LayerType::BG2_Objects);
          }
          return true;
        });
  }
  ~DungeonCanvasViewer();

  void DrawBuildFootprintsControl();
  void DrawPlanArtMenuItem(int room_id);
  void DrawDungeonCanvas(int room_id);
  std::optional<int> DrawConnectedRoomMatrix(int center_room_id);
  // Read-only direct-neighbor thumbnails within the caller's spare height,
  // including captions. Does not change the room view; clicks use normal room
  // navigation after drawing. Empty connections consume no layout space.
  void DrawNearbyRoomPreviews(int room_id, float height);
  // Read-only proposal preview: overlay.rooms rendered left to right with the
  // visible layers drawn on top. Never edits room data.
  void DrawProposalPreview(const DungeonProposalOverlay& overlay,
                           const std::vector<char>& layer_visible,
                           bool show_overlay, float scale,
                           DungeonProposalMarkup* markup = nullptr,
                           bool fit_to_view = false);
  ImVec2 GetProposalPreviewContentSize(const DungeonProposalOverlay& overlay,
                                       float scale) const;
  void DrawConnectedToolbarControls(int center_room_id);
  void DrawConnectedOverviewBar(int center_room_id);
  void Draw(int room_id);
  void CancelMinecartGesture() {
    minecart_canvas_tool_.Cancel();
    minecart_collision_tool_.Cancel();
  }
  void CancelMinecartNodeDrag();
  void TriggerChangePing();
  using MetadataEditCallback =
      std::function<absl::Status(int, const RoomMetadataEdit&)>;
  using MetadataBatchEditCallback =
      std::function<absl::Status(const std::vector<RoomMetadataRequest>&)>;
  using ChestEditCallback =
      std::function<absl::Status(int, size_t, uint8_t, bool)>;
  using ChestDeleteCallback = std::function<absl::Status(int, size_t)>;
  using DoorConnectionPreviewCallback =
      std::function<absl::StatusOr<DungeonConnectionPlan>(
          const DungeonConnectionRequest&)>;
  using DoorConnectionApplyCallback =
      std::function<absl::Status(const DungeonConnectionPlan&)>;
  void SetMetadataEditCallback(MetadataEditCallback callback) {
    metadata_edit_callback_ = std::move(callback);
  }
  void SetMetadataBatchEditCallback(MetadataBatchEditCallback callback) {
    metadata_batch_edit_callback_ = std::move(callback);
  }
  void SetChestEditCallback(ChestEditCallback callback) {
    chest_edit_callback_ = std::move(callback);
  }
  void SetChestDeleteCallback(ChestDeleteCallback callback) {
    chest_delete_callback_ = std::move(callback);
  }
  void SetDoorConnectionCallbacks(DoorConnectionPreviewCallback preview,
                                  DoorConnectionApplyCallback apply) {
    door_connection_preview_callback_ = std::move(preview);
    door_connection_apply_callback_ = std::move(apply);
  }
  absl::StatusOr<DungeonConnectionPlan> PreviewDoorConnection(
      const DungeonConnectionRequest& request);
  absl::Status ApplyDoorConnection(const DungeonConnectionPlan& plan);
  void SetDoorConnectionNavigationCallback(
      std::function<void(int, size_t)> callback) {
    door_connection_navigation_callback_ = std::move(callback);
  }
  bool CanNavigateDoorConnectionTarget() const {
    return static_cast<bool>(door_connection_navigation_callback_);
  }
  bool NavigateToDoorConnectionTarget(int room_id, size_t door_index) {
    if (!door_connection_navigation_callback_) {
      return false;
    }
    door_connection_navigation_callback_(room_id, door_index);
    return true;
  }
  DungeonConnectionEditorState& connection_editor_state() {
    return connection_editor_state_;
  }
  using RoomDocumentExportCallback =
      std::function<absl::StatusOr<std::string>(int)>;
  using RoomTransferPreviewCallback =
      std::function<absl::StatusOr<DungeonRoomTransferPlan>(
          int, int, const std::string&, const DungeonRoomTransferOptions&)>;
  using RoomTransferApplyCallback =
      std::function<absl::Status(const DungeonRoomTransferPlan&)>;
  void SetRoomTransferCallbacks(RoomDocumentExportCallback export_document,
                                RoomTransferPreviewCallback preview,
                                RoomTransferApplyCallback apply) {
    room_document_export_callback_ = std::move(export_document);
    room_transfer_preview_callback_ = std::move(preview);
    room_transfer_apply_callback_ = std::move(apply);
  }
  absl::StatusOr<std::string> ExportRoomDocument(int room_id);
  absl::StatusOr<DungeonRoomTransferPlan> PreviewRoomTransfer(
      int source_room_id, const std::string& json,
      const DungeonRoomTransferOptions& options);
  absl::Status ApplyRoomTransfer(const DungeonRoomTransferPlan& plan);
  DungeonRoomTransferEditorState& room_transfer_state() {
    return room_transfer_state_;
  }
  absl::Status EditRoomMetadata(int room_id, const RoomMetadataEdit& edit);
  absl::Status EditRoomMetadataBatch(
      const std::vector<RoomMetadataRequest>& requests);
  absl::Status EditChest(int room_id, size_t index, uint8_t item_id,
                         bool big_chest);
  absl::Status DeleteChest(int room_id, size_t index);
  absl::Status OpenChestEditor(int room_id, size_t index);
  void DrawChestEditorPopup();
  DungeonChestEditorState& chest_editor_state() { return chest_editor_state_; }
  void InvalidateConnectedRoomGraph() {
    connected_graph_cache_start_room_id_ = -1;
    connected_graph_cache_ = ConnectedRoomGraphData{};
  }
  struct ChangePingRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
  };

  void ReturnToSelectMode();
  void TriggerCanvasPingRect(int pixel_x, int pixel_y, int pixel_w,
                             int pixel_h);
  void TriggerCanvasPingRects(const std::vector<ChangePingRect>& rects);
  void TriggerObjectChangePing(
      const std::vector<zelda3::RoomObject>& previous_objects,
      const std::vector<zelda3::RoomObject>& next_objects);
  void TriggerSpriteChangePing(
      const std::vector<zelda3::Sprite>& previous_sprites,
      const std::vector<zelda3::Sprite>& next_sprites);
  void TriggerItemChangePing(const std::vector<zelda3::PotItem>& previous_items,
                             const std::vector<zelda3::PotItem>& next_items);
  void TriggerDoorChangePing(
      const std::vector<zelda3::Room::Door>& previous_doors,
      const std::vector<zelda3::Room::Door>& next_doors);
  void TriggerCollisionChangePing(
      const zelda3::CustomCollisionMap& previous_map,
      const zelda3::CustomCollisionMap& next_map);
  void TriggerWaterFillChangePing(const std::vector<uint16_t>& previous_offsets,
                                  const std::vector<uint16_t>& next_offsets);

  // Unscaled content size of the connected-room graph centered on
  // `center_room_id`. Used by the workbench to reserve scroll space for the
  // body child before DrawConnectedRoomMatrix runs, so the matrix doesn't need
  // to open its own BeginChild scroll wrapper.
  ImVec2 GetConnectedContentSize(int center_room_id);
  // Clamped connected-canvas zoom scale that matches the one used by
  // DrawConnectedRoomMatrix when it next runs.
  float ConnectedCanvasScale() const;
  void SetConnectedControlsInline(bool inline_controls) {
    connected_controls_inline_ = inline_controls;
  }

  void SetContext(EditorContext ctx) {
    if (rom_ != ctx.rom || game_data_ != ctx.game_data) {
      crumble_floor_view_.Reset();
      ResetRoomCompositeOutputs();
    }
    rom_ = ctx.rom;
    game_data_ = ctx.game_data;
    object_interaction_.SetRom(ctx.rom);
    connected_graph_cache_start_room_id_ = -1;
    connected_graph_cache_ = ConnectedRoomGraphData{};
  }
  EditorContext context() const { return {rom_, game_data_}; }
  void SetRom(Rom* rom) {
    crumble_floor_view_.Reset();
    if (rom_ != rom) {
      ResetRoomCompositeOutputs();
    }
    rom_ = rom;
    object_interaction_.SetRom(rom);
    connected_graph_cache_start_room_id_ = -1;
    connected_graph_cache_ = ConnectedRoomGraphData{};
  }
  Rom* rom() const { return rom_; }
  void SetGameData(zelda3::GameData* game_data) {
    if (game_data_ != game_data) {
      ResetRoomCompositeOutputs();
    }
    game_data_ = game_data;
  }
  zelda3::GameData* game_data() const { return game_data_; }
  void SetRenderer(gfx::IRenderer* renderer) { renderer_ = renderer; }

  // Room data access
  void SetRooms(DungeonRoomStore* rooms) {
    if (rooms_ != rooms) {
      CancelRoomPalettePreview();
      ResetRoomCompositeOutputs();
    }
    rooms_ = rooms;
    connected_graph_cache_start_room_id_ = -1;
    connected_graph_cache_ = ConnectedRoomGraphData{};
  }
  // Rebind ROM-backed context without replacing this viewer. This preserves
  // panel aliases into viewer state while discarding selections and caches
  // that may refer to data decoded from the previous ROM bytes.
  void RefreshRomBackedState(Rom* rom, zelda3::GameData* game_data,
                             DungeonRoomStore* rooms, int room_id);
  DungeonRoomStore* rooms() const { return rooms_; }
  bool HasRooms() const { return rooms_ != nullptr; }

  // Best-effort "current room" context for auxiliary panels that are driven by
  // whichever room the viewer is currently drawing.
  std::weak_ptr<ActorCanvasPreview> character_preview;
  int current_room_id() const { return current_room_id_; }

  // Workbench/Inspector integration.
  void SetCompactHeaderMode(bool compact) { compact_header_mode_ = compact; }
  bool compact_header_mode() const { return compact_header_mode_; }
  void SetRoomDetailsExpanded(bool expanded) { show_room_details_ = expanded; }

  // Used by overworld editor when double-clicking entrances
  void set_active_rooms(const ImVector<int>& rooms) { active_rooms_ = rooms; }
  void set_current_active_room_tab(int tab) { current_active_room_tab_ = tab; }

  // Palette access
  struct PalettePreviewSession {
    ImGuiID popup_id = 0;
    int room_id = -1;
    int last_frame = -1;
    int original = -1;
    std::optional<uint8_t> candidate;
    std::vector<std::vector<int>> shared_rows;
  };
  PalettePreviewSession& room_palette_preview() {
    return room_palette_preview_;
  }
  void CancelRoomPalettePreview();
  bool HasSharedPaletteEditor() const {
    return !!show_palette_editor_callback_;
  }
  void OpenSharedPaletteEditor() {
    if (show_palette_editor_callback_)
      show_palette_editor_callback_();
  }
  void set_current_palette_group_id(uint64_t id) {
    current_palette_group_id_ = id;
  }
  void SetCurrentPaletteId(uint64_t id) { current_palette_id_ = id; }
  void SetCurrentPaletteGroup(const gfx::PaletteGroup& group,
                              bool force_refresh = false) {
    bool palette_changed = current_palette_group_.name() != group.name() ||
                           current_palette_group_.size() != group.size();
    for (int i = 0; !palette_changed && i < static_cast<int>(group.size());
         ++i) {
      palette_changed =
          current_palette_group_.palette_ref(i) != group.palette_ref(i);
    }
    if (!palette_changed && !force_refresh) {
      return;
    }

    current_palette_group_ = group;
    object_interaction_.SetCurrentPaletteGroup(group, force_refresh);
  }
  void SetEntranceRenderContext(int entrance_id, uint8_t entrance_blockset) {
    current_entrance_id_ = entrance_id;
    current_entrance_blockset_ = entrance_blockset;
  }
  void ClearEntranceRenderContext() {
    current_entrance_id_ = -1;
    current_entrance_blockset_ = 0xFF;
  }
  int current_entrance_id() const { return current_entrance_id_; }
  uint8_t current_entrance_blockset() const {
    return current_entrance_blockset_;
  }
  // Auto may assign different graphics to rooms in a connected preview.
  // The editor owns inference; standalone viewers retain their fixed context.
  void SetEntranceBlocksetResolver(std::function<uint8_t(int)> resolver) {
    entrance_blockset_resolver_ = std::move(resolver);
  }
  // Oracle Eon Abyss GBC view and style controls; nullptr hides them.
  void SetAbyssGbcController(DungeonAbyssGbcController* controller) {
    abyss_gbc_ = controller;
  }
  void SetProjectWallKitController(
      DungeonProjectWallKitController* controller) {
    project_wall_kits_ = controller;
  }
  void SetEntranceCameraOverlay(int entrance_slot,
                                const DungeonEntranceCameraState& state) {
    camera_overlay_entrance_slot_ = entrance_slot;
    entrance_camera_overlay_ = state;
  }
  void ClearEntranceCameraOverlay() {
    camera_overlay_entrance_slot_ = -1;
    entrance_camera_overlay_.reset();
  }
  const std::optional<DungeonEntranceCameraState>& entrance_camera_overlay()
      const {
    return entrance_camera_overlay_;
  }
  void SetRoomNavigationCallback(std::function<void(int)> callback) {
    room_navigation_callback_ = std::move(callback);
  }
  // Callback to swap the current room in-place (for arrow navigation)
  void SetRoomSwapCallback(std::function<void(int, int)> callback) {
    room_swap_callback_ = std::move(callback);
  }

  bool CanNavigateRooms() const {
    return room_swap_callback_ != nullptr ||
           room_navigation_callback_ != nullptr;
  }

  // Navigate to another dungeon room using the same semantics as the header
  // arrow buttons:
  // - If a swap callback exists (workbench mode), swap in-place.
  // - Otherwise, use the navigation callback (opens/switches room view).
  void NavigateToRoom(int target_room) {
    const int room_count =
        rooms_ ? static_cast<int>(rooms_->size()) : zelda3::kNumberOfRooms;
    if (target_room < 0 || target_room >= room_count) {
      return;
    }
    if (room_swap_callback_) {
      room_swap_callback_(current_room_id_, target_room);
    } else if (room_navigation_callback_) {
      room_navigation_callback_(target_room);
    }
  }
  void SetShowObjectPanelCallback(std::function<void()> callback) {
    show_object_panel_callback_ = std::move(callback);
  }
  void SetShowSpritePanelCallback(std::function<void()> callback) {
    show_sprite_panel_callback_ = std::move(callback);
  }
  void SetShowItemPanelCallback(std::function<void()> callback) {
    show_item_panel_callback_ = std::move(callback);
  }
  void SetShowRoomListCallback(std::function<void()> callback) {
    show_room_list_callback_ = std::move(callback);
  }
  void SetShowRoomMatrixCallback(std::function<void()> callback) {
    show_room_matrix_callback_ = std::move(callback);
  }
  void SetShowEntranceListCallback(std::function<void()> callback) {
    show_entrance_list_callback_ = std::move(callback);
  }
  void SetPopOutRoomCallback(std::function<void(int)> callback) {
    pop_out_room_callback_ = std::move(callback);
  }
  void SetDuplicateRoomViewCallback(std::function<void(int)> callback) {
    duplicate_room_view_callback_ = std::move(callback);
  }

  void set_show_custom_collision_overlay(bool show) {
    show_custom_collision_overlay_ = show;
  }
  bool show_custom_collision_overlay() const {
    return show_custom_collision_overlay_;
  }

  void set_show_water_fill_overlay(bool show) {
    show_water_fill_overlay_ = show;
  }
  bool show_water_fill_overlay() const { return show_water_fill_overlay_; }
  // Tints each cell by what its collision says about water (shallow, deep,
  // dive, unknown) for the room or the previewed room state.
  void set_show_water_class_overlay(bool show) {
    show_water_class_overlay_ = show;
  }
  bool show_water_class_overlay() const { return show_water_class_overlay_; }
  void set_show_layout_lint_overlay(bool show) {
    show_layout_lint_overlay_ = show;
  }
  bool show_layout_lint_overlay() const { return show_layout_lint_overlay_; }
  bool* mutable_show_layout_lint_overlay() {
    return &show_layout_lint_overlay_;
  }
  void set_focused_layout_lint_index(std::optional<size_t> index) {
    focused_layout_lint_index_ = index;
  }
  std::optional<size_t> focused_layout_lint_index() const {
    return focused_layout_lint_index_;
  }
  const std::vector<zelda3::DungeonLayoutLintFinding>& GetRoomLayoutLints(
      const zelda3::Room& room, int room_id);
  // True while the canvas shows a read-only room state from the project's
  // room-state manifest instead of the saved room.
  bool IsPreviewingRoomState(int room_id) const {
    return room_state_preview_.previewing(room_id);
  }
  RoomStatePreview& room_state_preview() { return room_state_preview_; }

  // Overlay toggles (used by settings panels / workbench UI).
  bool show_track_collision_overlay() const {
    return show_track_collision_overlay_;
  }
  void set_show_track_collision_overlay(bool show) {
    show_track_collision_overlay_ = show;
  }
  bool show_entrance_camera() const { return show_entrance_camera_; }
  void set_show_entrance_camera(bool show) { show_entrance_camera_ = show; }
  bool show_camera_quadrant_overlay() const {
    return show_camera_quadrant_overlay_;
  }
  void set_show_camera_quadrant_overlay(bool show) {
    show_camera_quadrant_overlay_ = show;
  }
  bool show_minecart_sprite_overlay() const {
    return show_minecart_sprite_overlay_;
  }
  void set_show_minecart_sprite_overlay(bool show) {
    show_minecart_sprite_overlay_ = show;
  }
  bool show_track_gap_overlay() const { return show_track_gap_overlay_; }
  void set_show_track_gap_overlay(bool show) { show_track_gap_overlay_ = show; }
  bool show_track_route_overlay() const { return show_track_route_overlay_; }
  void set_show_track_route_overlay(bool show) {
    show_track_route_overlay_ = show;
  }
  bool show_custom_objects_overlay() const {
    return show_custom_objects_overlay_;
  }
  void set_show_custom_objects_overlay(bool show) {
    show_custom_objects_overlay_ = show;
  }

  bool show_grid() const { return show_grid_; }
  void set_show_grid(bool show) { show_grid_ = show; }
  int custom_grid_size() const { return custom_grid_size_; }
  void set_custom_grid_size(int size) {
    custom_grid_size_ = size > 0 ? size : 1;
  }
  bool show_object_bounds() const { return show_object_bounds_; }
  void set_show_object_bounds(bool show) { show_object_bounds_ = show; }
  bool show_coordinate_overlay() const { return show_coordinate_overlay_; }
  void set_show_coordinate_overlay(bool show) {
    show_coordinate_overlay_ = show;
  }
  bool show_room_debug_info() const { return show_room_debug_info_; }
  void set_show_room_debug_info(bool show) { show_room_debug_info_ = show; }
  bool show_texture_debug() const { return show_texture_debug_; }
  void set_show_texture_debug(bool show) { show_texture_debug_ = show; }
  bool show_layer_info() const { return show_layer_info_; }
  void set_show_layer_info(bool show) { show_layer_info_ = show; }
  bool show_crumble_floor() const { return show_crumble_floor_; }
  bool is_crumble_floor_rehearsing() const {
    return crumble_floor_view_.rehearsing();
  }
  bool is_minecart_track_editing() const;
  void set_show_crumble_floor(bool show) {
    show_crumble_floor_ = show;
    if (!show)
      crumble_floor_view_.Stop();
  }
  // The Annotate tool and annotation layer for this room canvas. Marks are
  // kept in the project's annotations.json, never in room data.
  AnnotationCanvasTool& annotation_tool() { return annotation_tool_; }
  const AnnotationCanvasTool& annotation_tool() const {
    return annotation_tool_;
  }
  bool show_minecart_tracks() const { return show_minecart_tracks_; }
  void set_show_minecart_tracks(bool show) { show_minecart_tracks_ = show; }
  bool show_track_collision_legend() const {
    return show_track_collision_legend_;
  }
  void set_show_track_collision_legend(bool show) {
    show_track_collision_legend_ = show;
  }

  // Mutable pointer accessors for OverlayManagerPanel binding.
  bool* mutable_show_grid() { return &show_grid_; }
  bool* mutable_show_object_bounds() { return &show_object_bounds_; }
  bool* mutable_show_coordinate_overlay() { return &show_coordinate_overlay_; }
  bool* mutable_show_room_debug_info() { return &show_room_debug_info_; }
  bool* mutable_show_texture_debug() { return &show_texture_debug_; }
  bool* mutable_show_layer_info() { return &show_layer_info_; }
  bool* mutable_show_minecart_tracks() { return &show_minecart_tracks_; }
  bool* mutable_show_custom_collision_overlay() {
    return &show_custom_collision_overlay_;
  }
  bool* mutable_show_track_collision_overlay() {
    return &show_track_collision_overlay_;
  }
  bool* mutable_show_camera_quadrant_overlay() {
    return &show_camera_quadrant_overlay_;
  }
  bool* mutable_show_minecart_sprite_overlay() {
    return &show_minecart_sprite_overlay_;
  }
  bool* mutable_show_track_collision_legend() {
    return &show_track_collision_legend_;
  }
  void SetShowRoomGraphicsCallback(std::function<void()> callback) {
    show_room_graphics_callback_ = std::move(callback);
  }
  void SetShowDoorEditorCallback(std::function<void()> callback) {
    show_door_editor_callback_ = std::move(callback);
  }
  void SetShowDungeonSettingsCallback(std::function<void()> callback) {
    show_dungeon_settings_callback_ = std::move(callback);
  }
  void SetShowPaletteEditorCallback(std::function<void()> callback) {
    show_palette_editor_callback_ = std::move(callback);
  }
  void SetPlacedPatternCallback(
      std::function<void(int, bool, size_t)> callback) {
    placed_pattern_callback_ = std::move(callback);
  }
  void SetShowWallKitStudioCallback(std::function<void()> callback) {
    show_wall_kit_studio_callback_ = std::move(callback);
  }
  bool HasShowWallKitStudioCallback() const {
    return static_cast<bool>(show_wall_kit_studio_callback_);
  }
  void ShowWallKitStudio() const {
    if (show_wall_kit_studio_callback_) {
      show_wall_kit_studio_callback_();
    }
  }
  void SetShowCustomCollisionCallback(std::function<void()> callback) {
    show_custom_collision_callback_ = std::move(callback);
  }
  void SetGraphicsKitCallbacks(
      std::function<std::vector<std::string>()> list_kits,
      std::function<absl::Status(int, std::string_view)> apply_preview,
      std::function<void(int)> clear_preview) {
    list_graphics_kits_callback_ = std::move(list_kits);
    apply_graphics_kit_preview_callback_ = std::move(apply_preview);
    clear_graphics_kit_preview_callback_ = std::move(clear_preview);
  }
  bool HasGraphicsKitCallbacks() const {
    return static_cast<bool>(list_graphics_kits_callback_) &&
           static_cast<bool>(apply_graphics_kit_preview_callback_);
  }
  std::vector<std::string> ListGraphicsKits() const {
    return list_graphics_kits_callback_ ? list_graphics_kits_callback_()
                                        : std::vector<std::string>{};
  }
  absl::Status ApplyGraphicsKitPreview(int room_id, std::string_view kit_id) {
    if (!apply_graphics_kit_preview_callback_) {
      return absl::FailedPreconditionError(
          "Graphics kit preview is unavailable");
    }
    const absl::Status status =
        apply_graphics_kit_preview_callback_(room_id, kit_id);
    if (status.ok()) {
      if (kit_id.empty()) {
        active_graphics_kit_previews_.erase(room_id);
      } else {
        active_graphics_kit_previews_[room_id] = std::string(kit_id);
      }
    }
    return status;
  }
  void ClearGraphicsKitPreview(int room_id) {
    if (clear_graphics_kit_preview_callback_) {
      clear_graphics_kit_preview_callback_(room_id);
    }
    active_graphics_kit_previews_.erase(room_id);
  }
  std::string GetActiveGraphicsKitPreview(int room_id) const {
    const auto it = active_graphics_kit_previews_.find(room_id);
    return it != active_graphics_kit_previews_.end() ? it->second
                                                     : std::string{};
  }
  void SetSaveRoomCallback(std::function<void(int)> callback) {
    save_room_callback_ = std::move(callback);
  }
  void SetEditGraphicsCallback(
      std::function<void(int, const zelda3::RoomObject&)> callback) {
    edit_graphics_callback_ = std::move(callback);
  }
  void SetEditObjectTilesCallback(
      std::function<void(int, const zelda3::RoomObject&)> callback) {
    edit_object_tiles_callback_ = std::move(callback);
  }
  // Opens Object Coverage on the selected object's ID.
  void SetCheckObjectCoverageCallback(
      std::function<void(int, const zelda3::RoomObject&)> callback) {
    check_object_coverage_callback_ = std::move(callback);
  }
  void SetMinecartTrackPanel(MinecartTrackEditorPanel* panel) {
    minecart_track_panel_ = panel;
  }
  MinecartTrackEditorPanel* minecart_track_panel() const {
    return minecart_track_panel_;
  }
  MinecartRideInspectorState& minecart_ride_state() {
    return minecart_ride_state_;
  }
  const MinecartRideInspectorState& minecart_ride_state() const {
    return minecart_ride_state_;
  }
  void SetPinned(bool pinned) { is_pinned_ = pinned; }
  void SetPinCallback(std::function<void(bool)> callback) {
    pin_callback_ = std::move(callback);
  }
  void SetProject(const project::YazeProject* project);
  // Refresh external previews without replacing room data or editing state.
  void InvalidateExternalSpriteResources();
  const project::YazeProject* project() const { return project_; }
  const zelda3::SpriteDirectoryEntry* ProjectSpriteEntry(int id) const;
  const std::string& sprite_directory_problem() const {
    return sprite_directory_problem_;
  }
  CastleGuardView& guard_view() { return guard_view_; }
  DungeonMechanicCollision& mechanic_collision() { return mechanic_collision_; }
  d4_water::Preview& water_preview() { return d4_water_preview_; }

  // Canvas access
  gui::Canvas& canvas() { return canvas_; }
  const gui::Canvas& canvas() const { return canvas_; }
  bool is_room_viewport_auto_fit() const {
    if (room_viewport_last_scale_ < 0.0f) {
      return std::abs(canvas_.global_scale() - 1.0f) < 0.0001f;
    }
    return room_viewport_auto_fit_ &&
           std::abs(canvas_.global_scale() - room_viewport_last_scale_) <=
               0.0001f;
  }
  void ZoomInRoom();
  void ZoomOutRoom();
  void ResetRoomZoomTo100();
  void FitRoomToViewport();
  gfx::Bitmap* PrepareRoomCompositeBitmap(int room_id);

  // Object interaction access
  DungeonObjectInteraction& object_interaction() { return object_interaction_; }
  const DungeonObjectInteraction& object_interaction() const {
    return object_interaction_;
  }

  void SetEditorSystem(zelda3::DungeonEditorSystem* system) {
    object_interaction_.SetEditorSystem(system);
  }

  // Enable/disable object interaction mode
  void SetObjectInteractionEnabled(bool enabled) {
    if (object_interaction_enabled_ && !enabled) {
      CancelMinecartNodeDrag();
      CancelRoomPalettePreview();
    }
    object_interaction_enabled_ = enabled;
  }
  bool IsObjectInteractionEnabled() const {
    return object_interaction_enabled_;
  }

  // Make the room header controls non-interactive while retaining centered
  // canvas zoom (useful for split/compare views).
  void SetHeaderReadOnly(bool read_only) {
    if (!header_read_only_ && read_only) {
      CancelMinecartNodeDrag();
      CancelRoomPalettePreview();
    }
    header_read_only_ = read_only;
  }
  bool header_read_only() const { return header_read_only_; }

  // Hide the header chrome entirely (useful for stitched/split layouts where a
  // parent container provides its own metadata/controls).
  void SetHeaderVisible(bool visible) { header_visible_ = visible; }
  bool header_visible() const { return header_visible_; }
  void SetHeaderHiddenMetadataHudVisible(bool visible) {
    show_header_hidden_metadata_hud_ = visible;
  }
  bool show_header_hidden_metadata_hud() const {
    return show_header_hidden_metadata_hud_;
  }

  // Set and get the object render mode
  void SetObjectRenderMode(ObjectRenderMode mode) {
    object_render_mode_ = mode;
  }
  ObjectRenderMode GetObjectRenderMode() const { return object_render_mode_; }

  // Layer visibility controls (per-room) using RoomLayerManager
  void SetLayerVisible(int room_id, zelda3::LayerType layer, bool visible) {
    GetRoomLayerManager(room_id).SetLayerVisible(layer, visible);
  }
  bool IsLayerVisible(int room_id, zelda3::LayerType layer) const {
    auto it = room_layer_managers_.find(room_id);
    return it != room_layer_managers_.end()
               ? it->second.manager.IsLayerVisible(layer)
               : true;
  }

  // Legacy compatibility - BG1 visibility (combines layout + objects)
  void SetBG1Visible(int room_id, bool visible) {
    auto& mgr = GetRoomLayerManager(room_id);
    mgr.SetLayerVisible(zelda3::LayerType::BG1_Layout, visible);
    mgr.SetLayerVisible(zelda3::LayerType::BG1_Objects, visible);
  }
  void SetBG2Visible(int room_id, bool visible) {
    auto& mgr = GetRoomLayerManager(room_id);
    mgr.SetLayerVisible(zelda3::LayerType::BG2_Layout, visible);
    mgr.SetLayerVisible(zelda3::LayerType::BG2_Objects, visible);
  }
  bool IsBG1Visible(int room_id) const {
    auto it = room_layer_managers_.find(room_id);
    if (it == room_layer_managers_.end())
      return true;
    return it->second.manager.IsLayerVisible(zelda3::LayerType::BG1_Layout) ||
           it->second.manager.IsLayerVisible(zelda3::LayerType::BG1_Objects);
  }
  bool IsBG2Visible(int room_id) const {
    auto it = room_layer_managers_.find(room_id);
    if (it == room_layer_managers_.end())
      return true;
    return it->second.manager.IsLayerVisible(zelda3::LayerType::BG2_Layout) ||
           it->second.manager.IsLayerVisible(zelda3::LayerType::BG2_Objects);
  }

  // Animated background tile preview playback and manual 0/1/2 scrubber.
  bool animate_tiles() const { return animate_tiles_; }
  void SetAnimateTiles(bool animate) {
    if (animate_tiles_ != animate) {
      animate_tiles_ = animate;
      anim_timer_seconds_ = 0.0f;
    }
  }
  int manual_anim_frame() const { return manual_anim_frame_; }
  void SetAnimatedFramePreview(int frame) {
    const int normalized = ((frame % 3) + 3) % 3;
    animate_tiles_ = false;
    anim_timer_seconds_ = 0.0f;
    manual_anim_frame_ = normalized;
  }

  // Layer blend mode controls
  void SetLayerBlendMode(int room_id, zelda3::LayerType layer,
                         zelda3::LayerBlendMode mode) {
    GetRoomLayerManager(room_id).SetLayerBlendMode(layer, mode);
  }
  zelda3::LayerBlendMode GetLayerBlendMode(int room_id,
                                           zelda3::LayerType layer) const {
    auto it = room_layer_managers_.find(room_id);
    return it != room_layer_managers_.end()
               ? it->second.manager.GetLayerBlendMode(layer)
               : zelda3::LayerBlendMode::Normal;
  }

  // Per-object translucency
  void SetObjectTranslucent(int room_id, size_t object_index, bool translucent,
                            uint8_t alpha = 128) {
    GetRoomLayerManager(room_id).SetObjectTranslucency(object_index,
                                                       translucent, alpha);
  }

  // Layer manager access
  zelda3::RoomLayerManager& GetRoomLayerManager(int room_id);
  const zelda3::RoomLayerManager& GetRoomLayerManager(int room_id) const {
    static zelda3::RoomLayerManager default_manager;
    auto it = room_layer_managers_.find(room_id);
    return it != room_layer_managers_.end() ? it->second.manager
                                            : default_manager;
  }

  // Legacy BG2 layer type (mapped to blend mode)
  void SetBG2LayerType(int room_id, int type) {
    auto& mgr = GetRoomLayerManager(room_id);
    zelda3::LayerBlendMode mode;
    switch (type) {
      case 0:
        mode = zelda3::LayerBlendMode::Normal;
        break;
      case 1:
        mode = zelda3::LayerBlendMode::Translucent;
        break;
      case 2:
        mode = zelda3::LayerBlendMode::Addition;
        break;
      case 3:
        mode = zelda3::LayerBlendMode::Dark;
        break;
      case 4:
        mode = zelda3::LayerBlendMode::Off;
        break;
      default:
        mode = zelda3::LayerBlendMode::Normal;
        break;
    }
    mgr.SetLayerBlendMode(zelda3::LayerType::BG2_Layout, mode);
    mgr.SetLayerBlendMode(zelda3::LayerType::BG2_Objects, mode);
  }
  int GetBG2LayerType(int room_id) const {
    auto mode = GetLayerBlendMode(room_id, zelda3::LayerType::BG2_Layout);
    switch (mode) {
      case zelda3::LayerBlendMode::Normal:
        return 0;
      case zelda3::LayerBlendMode::Translucent:
        return 1;
      case zelda3::LayerBlendMode::Addition:
        return 2;
      case zelda3::LayerBlendMode::Dark:
        return 3;
      case zelda3::LayerBlendMode::Off:
        return 4;
    }
    return 0;
  }

  // Set the object to be placed
  void SetPreviewObject(const zelda3::RoomObject& object) {
    // Pass palette group first so ghost preview can render correctly
    object_interaction_.SetCurrentPaletteGroup(current_palette_group_);
    object_interaction_.SetPreviewObject(object, true);
  }
  void ClearPreviewObject() {
    object_interaction_.SetPreviewObject(zelda3::RoomObject{0, 0, 0, 0, 0},
                                         false);
  }

  // Scroll the canvas to center on the given tile coordinates.
  // The pending target is consumed by Draw() on the next frame.
  void ScrollToTile(int tile_x, int tile_y) {
    pending_scroll_target_ = {tile_x, tile_y};
  }
  bool HasPendingScrollTarget() const {
    return pending_scroll_target_.has_value();
  }
  std::optional<std::pair<int, int>> GetPendingScrollTarget() const {
    return pending_scroll_target_;
  }

  // Object manipulation
  void DeleteSelectedObjects() {
    (void)object_interaction_.HandleDeleteSelected();
  }
  bool CanHandleRoomCanvasShortcut() const {
    return ImGui::GetCurrentContext() != nullptr &&
           HasRoomCanvasShortcutFocusForFrame(ImGui::GetFrameCount());
  }
  bool OwnsRoomNavigationShortcutFocus() const {
    return ImGui::GetCurrentContext() != nullptr &&
           object_interaction_enabled_ && room_canvas_shortcut_focus_ &&
           room_canvas_last_draw_frame_ >= ImGui::GetFrameCount() - 1;
  }

  // Entity visibility controls
  void SetSpritesVisible(bool visible) {
    entity_visibility_.show_sprites = visible;
  }
  bool AreSpritesVisible() const { return entity_visibility_.show_sprites; }

  // Sprite picker feeds artwork conflicts here (placement index -> why).
  // Markers draw only while the room matches; an empty map clears them.
  void SetSpriteConflicts(int room_id,
                          std::unordered_map<size_t, std::string> conflicts) {
    sprite_conflict_room_ = room_id;
    sprite_conflicts_ = std::move(conflicts);
  }
  void SetPotItemsVisible(bool visible) {
    entity_visibility_.show_pot_items = visible;
  }
  bool ArePotItemsVisible() const { return entity_visibility_.show_pot_items; }
  void SetChestContentsVisible(bool visible) {
    entity_visibility_.show_chests = visible;
  }
  bool AreChestContentsVisible() const {
    return entity_visibility_.show_chests;
  }

  struct ConnectedRoomGraphData {
    struct RoomPlacement {
      int col = 0;
      int row = 0;
      bool placed = false;
      bool connected_to_start = false;
    };

    std::array<bool, zelda3::kMaxExpandedDungeonRooms> room_mask{};
    std::array<RoomPlacement, zelda3::kMaxExpandedDungeonRooms>
        room_positions{};
    std::array<std::string, zelda3::kMaxExpandedDungeonRooms>
        room_floor_labels{};
    std::vector<std::string> floor_order;
    std::vector<DungeonConnectedRoomLink> links;
    std::map<int, DungeonConnectedRoomLinkDiagnostics> room_diagnostics;
    // Staircase configuration anomalies aggregated across the whole
    // connected component. Order is "first-encountered during BFS".
    std::vector<DungeonStaircaseIssue> staircase_issues;
    // Resolved links whose destination room falls outside the project's
    // current dungeon registry scope (only populated when scoping is active).
    // The runtime would still traverse these; the matrix omits the target
    // rooms by default but surfaces the link as a diagnostic so the user can
    // see "current dungeon connects out to room X via staircase".
    std::vector<DungeonConnectedRoomLink> out_of_scope_links;
    // True when BFS is restricted to a project-registry dungeon group.
    bool dungeon_scope_active = false;
    int room_count = 0;
    int unlinked_room_count = 0;
    int min_col = 0;
    int max_col = 0;
    int min_row = 0;
    int max_row = 0;
  };

 private:
  friend class DungeonCanvasViewerTestPeer;
  friend class DungeonCanvasMinecartTestPeer;
  friend class DungeonRoomTransferEditorTestPeer;
  friend class DungeonRoomEditsTestPeer;
  friend class DungeonEditorPaletteRefreshTestPeer;
  friend class
      DungeonEditorPaletteRefreshTest_CachedRoomRefreshesThroughViewerCompositePreparation_Test;
  friend class
      DungeonEditorPaletteRefreshTest_CachedCompositePreparationPreservesTargetEntranceContext_Test;
  friend class
      DungeonEditorPaletteRefreshTest_CachedPanelPaletteRefreshSurvivesWorkbenchModeAndPreservesRoomPalette_Test;
  friend class
      DungeonEditorPaletteRefreshTest_DungeonMainNotificationSkipsUnrelatedCachedViewerWork_Test;

  struct ProposalMarkupGesture {
    enum class Tool { kInspect, kPen, kArrow, kComment };
    const DungeonProposalMarkup* session = nullptr;
    uint64_t generation = 0;
    Tool tool = Tool::kInspect;
    std::optional<ProposalMarkupEntry> draft;
    std::array<char, kProposalMarkupMaxCommentBytes + 1> comment{};
    bool dragging = false;
    bool show = true;
  };
  ProposalMarkupGesture proposal_markup_gesture_;

  void DisplayObjectInfo(const gui::CanvasRuntime& rt,
                         const zelda3::RoomObject& object, int canvas_x,
                         int canvas_y);
  void DrawRoomHeader(zelda3::Room& room, int room_id);
  void DrawRoomNavigation(int room_id);
  void DrawRoomPropertyTable(zelda3::Room& room, int room_id);
  void DrawRecentRoomBreadcrumbs(int room_id);
  void DrawLayerControls(zelda3::Room& room, int room_id);
  void DrawCompactLayerToggles(int room_id);
  // Room-state switcher and read-only state preview
  // (dungeon_canvas_room_states.cc).
  void DrawRoomStateSwitcher(int room_id);
  void SelectRoomState(int room_id, const std::string& state_name);
  void DrawRoomStatePreviewContent(const gui::CanvasRuntime& rt, int room_id);
  void DrawRoomWaterClassOverlay(const gui::CanvasRuntime& rt,
                                 const zelda3::Room& room, bool state_preview);
  void PopulateCanvasContextMenu(int room_id);
  void AddInteractionContextMenuItems(int room_id);
  void AddLoadedRoomContextMenuItems(int room_id);
  gui::CanvasMenuItem BuildInsertContextMenu();
  std::vector<gui::CanvasMenuItem> BuildSelectionContextMenuItems(int room_id);
  std::vector<gui::CanvasMenuItem> BuildSelectionContextMenuItems(
      int room_id, std::optional<zelda3::RoomObject> context_object);
  std::optional<zelda3::RoomObject> GetObjectUnderContextCursor(int room_id);
  std::optional<size_t> GetObjectIndexUnderContextCursor(int room_id);
  gui::CanvasMenuItem BuildRoomContextMenu(int room_id);
  gui::CanvasMenuItem BuildReportContextMenu(int room_id);
  std::optional<gui::CanvasMenuItem> BuildOpenContextMenu();
  gui::CanvasMenuItem BuildCopyExportContextMenu(int room_id);
  gui::CanvasMenuItem BuildLayerVisibilityContextMenu(int room_id);
  gui::CanvasMenuItem BuildOverlayContextMenu();
  gui::CanvasMenuItem BuildDebugContextMenu(int room_id);
  std::string BuildRoomMetadataSummary(const zelda3::Room& room,
                                       int room_id) const;
  std::string BuildDrawIssueReport(const zelda3::Room& room, int room_id);
  std::string BuildSelectionIssueReport(const zelda3::Room& room,
                                        int room_id) const;
  void OpenIssueReportPopup(const std::string& title,
                            const std::string& summary,
                            const std::string& kind_label,
                            const std::string& diagnostics, int room_id,
                            int default_category_index);
  absl::Status PrepareIssueReportPopup(const std::string& title,
                                       const std::string& summary,
                                       const std::string& kind_label,
                                       const std::string& diagnostics,
                                       int room_id, int default_category_index);
  std::string BuildIssueReportClipboardText() const;
  absl::Status CaptureIssueReportScreenshot();
  absl::Status AppendIssueReportToLog();
  absl::Status EnsureIssueReportPersisted();
  void MarkIssueReportDirty();
  void RefreshIssueReportOutputTargets();
  void SetIssueReportPopupStatus(std::string message, bool is_error);
  void DrawIssueReportStorageSummary() const;
  void DrawIssueReportStatusMessage() const;
  void RenderSprites(const gui::CanvasRuntime& rt, const zelda3::Room& room);
  void RenderPotItems(const gui::CanvasRuntime& rt, const zelda3::Room& room);
  void RenderChestContents(const gui::CanvasRuntime& rt,
                           const zelda3::Room& room);
  void RenderMovableBlockBadges(const gui::CanvasRuntime& rt,
                                const zelda3::Room& room);
  void RenderEntityOverlay(const gui::CanvasRuntime& rt,
                           const zelda3::Room& room);

  // Touch interaction: long-press context menu for entities
  void HandleTouchLongPressContextMenu(const gui::CanvasRuntime& rt,
                                       const zelda3::Room& room);

  // Visualization
  void DrawObjectPositionOutlines(const gui::CanvasRuntime& rt,
                                  const zelda3::Room& room);
  void ApplyTrackCollisionConfig();
  const DungeonRenderingHelpers::CollisionOverlayCache&
  GetCollisionOverlayCache(int room_id);

  // Draw semi-transparent overlay on stored value 1 / BG2 overlay objects when
  // mask mode is active.
  void DrawMaskHighlights(const gui::CanvasRuntime& rt,
                          const zelda3::Room& room);
  void DrawPersistentDebugWindows(int room_id);
  void DrawRoomDebugWindow(zelda3::Room& room, int room_id);
  void DrawTextureDebugWindow(zelda3::Room& room, int room_id);
  void DrawLayerInfoWindow(int room_id);
  void DrawRoomCanvasOverlays(const gui::CanvasRuntime& rt, zelda3::Room& room,
                              int room_id);
  void DrawCoordinateOverlayHud(int room_id);
  bool ValidateRoomCanvasRequest(int room_id);
  gui::CanvasFrameOptions BuildRoomCanvasFrameOptions() const;
  void UpdateRoomCanvasViewport(ImVec2 viewport_size);
  void HandleRoomCanvasNavigation(gui::CanvasRuntime& canvas_rt);
  void SyncCanvasConfigFromViewerState();
  void SyncViewerStateFromCanvasConfig();
  void RefreshActiveRoomCanvasState(zelda3::Room& room, int room_id);
  zelda3::Room* PrepareActiveRoomForCanvasFrame(int room_id);
  void SyncCanvasCaptureRegion(const gui::CanvasRuntime& canvas_rt);
  void ConsumePendingCanvasScroll(const gui::CanvasRuntime& canvas_rt);
  void DrawHeaderHiddenMetadataHud(int room_id);
  void PrepareRoomStateForCanvas(zelda3::Room& room, int room_id);
  void DrawRoomCanvasContent(const gui::CanvasRuntime& canvas_rt,
                             zelda3::Room& room, int room_id);
  void HandleRoomCanvasInput(const gui::CanvasRuntime& canvas_rt,
                             zelda3::Room& room, int room_id);
  void HandleRoomCanvasDropTargets(zelda3::Room& room, int room_id);
  void DrawChangePingOverlay(const gui::CanvasRuntime& canvas_rt,
                             const zelda3::Room& room);
  void DrawGuardDeleteHold(const gui::CanvasRuntime& canvas_rt, int room_id);
  void RecordVisitedRoom(int room_id);
  gfx::Bitmap* PrepareRoomCompositeWithOutput(int room_id,
                                              RoomCompositeOutput& output);
  void PruneConnectedRoomCompositeOutputs();
  void ResetRoomCompositeOutputs();
  void UpdateRoomCanvasShortcutFocus(bool hovered, bool pointer_pressed,
                                     int frame_index);
  bool HasRoomCanvasShortcutFocusForFrame(int frame_index) const;

  // Room graphics management
  // Load: Read from ROM, Render: Process pixels, Draw: Display on canvas
  absl::Status LoadAndRenderRoomGraphics(int room_id);
  gfx::Bitmap* PrepareConnectedRoomCompositeBitmap(int room_id);
  zelda3::Room* EnsureRoomLoadedForConnectedView(int room_id);
  bool RoomHasNonExitDoorInDirection(int room_id, zelda3::DoorDirection dir);
  ConnectedRoomGraphData BuildConnectedRoomGraph(int start_room_id);
  int ApplyConnectedStaircaseIssueAutoFixes(int center_room_id);
  bool DrawRoomBackgroundLayers(int room_id);  // Draw room buffers to canvas

  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  gui::Canvas canvas_{"##DungeonCanvas", ImVec2(0x200, 0x200)};
  bool room_viewport_auto_fit_ = true;
  float room_viewport_last_scale_ = -1.0f;
  float room_wheel_zoom_residual_ = 0.0f;
  float room_wheel_zoom_idle_seconds_ = 0.0f;
  gui::Canvas connected_canvas_{"##DungeonConnectedCanvas",
                                ImVec2(0x200, 0x200)};
  // ObjectRenderer removed - use ObjectDrawer for rendering (production system)
  DungeonObjectInteraction object_interaction_;

  // Touch gesture handler for long-press context menus on touch devices
  gui::CanvasTouchHandler touch_handler_;

  // Scroll target
  std::optional<std::pair<int, int>> pending_scroll_target_;

  // Room data
  DungeonRoomStore* rooms_ = nullptr;
  int current_room_id_ = -1;
  std::vector<int> recently_visited_rooms_;
  int current_entrance_id_ = -1;
  uint8_t current_entrance_blockset_ = 0xFF;
  std::function<uint8_t(int)> entrance_blockset_resolver_;
  DungeonAbyssGbcController* abyss_gbc_ = nullptr;
  DungeonProjectWallKitController* project_wall_kits_ = nullptr;
  int camera_overlay_entrance_slot_ = -1;
  std::optional<DungeonEntranceCameraState> entrance_camera_overlay_;
  // Used by overworld editor for double-click entrance → open dungeon room
  ImVector<int> active_rooms_;
  int current_active_room_tab_ = 0;
  int last_connected_matrix_room_id_ = -1;
  int connected_hover_room_ = -1;
  bool connected_canvas_initialized_ = false;
  bool show_connected_overview_ = false;
  bool show_connected_current_room_preview_ = false;
  bool connected_controls_inline_ = false;
  bool connected_canvas_fit_requested_ = false;
  bool connected_canvas_reset_requested_ = false;
  // Last-frame visibility of the connected-mode side panel (overview /
  // preview). Used to apply hysteresis when the viewport width crosses the
  // panel's min-size threshold, so dragging the pane splitter past the
  // threshold doesn't cause a sudden ~220 px horizontal snap.
  bool connected_side_panel_visible_last_frame_ = false;
  bool connected_controls_custom_position_ = false;
  ImVec2 connected_controls_custom_position_value_ = ImVec2(0.0f, 0.0f);
  int connected_graph_cache_start_room_id_ = -1;
  ConnectedRoomGraphData connected_graph_cache_{};
  std::string connected_action_status_message_;
  bool connected_action_status_is_error_ = false;

  // Object interaction state
  bool object_interaction_enabled_ = true;
  bool room_canvas_shortcut_focus_ = false;
  int room_canvas_last_draw_frame_ = -1;

  // Per-room layer managers (4-way visibility, blend modes, per-object translucency)
  struct RoomLayerState {
    zelda3::RoomLayerManager manager;
    std::optional<std::pair<zelda3::LayerMergeType, zelda3::EffectKey>>
        room_settings;
  };
  std::map<int, RoomLayerState> room_layer_managers_;

  // The primary output is pinned because Canvas retains its Bitmap pointer.
  // Connected previews keep stable outputs for rooms visible this frame.
  RoomCompositeOutput primary_composite_output_;
  // Composite for the detached room-state preview room; never the saved room.
  RoomCompositeOutput preview_composite_output_;
  uint64_t preview_composite_generation_ = 0;
  struct ConnectedRoomCompositeEntry {
    std::unique_ptr<RoomCompositeOutput> output;
    int last_used_frame = -1;
  };
  std::map<int, ConnectedRoomCompositeEntry> connected_composite_outputs_;
  int connected_composite_prune_frame_ = -1;

  // Palette data
  PalettePreviewSession room_palette_preview_;
  uint64_t current_palette_group_id_ = 0;
  uint64_t current_palette_id_ = 0;
  gfx::PaletteGroup current_palette_group_;
  std::function<void(int)> room_navigation_callback_;
  std::function<void(int, int)>
      room_swap_callback_;  // (old_room_id, new_room_id)
  std::function<void()> show_object_panel_callback_;
  std::function<void()> show_sprite_panel_callback_;
  std::function<void()> show_item_panel_callback_;
  std::function<void()> show_room_list_callback_;
  std::function<void()> show_room_matrix_callback_;
  std::function<void()> show_entrance_list_callback_;
  std::function<void()> show_room_graphics_callback_;
  std::function<void()> show_door_editor_callback_;
  std::function<void()> show_dungeon_settings_callback_;
  std::function<void()> show_palette_editor_callback_;
  std::function<void(int, bool, size_t)> placed_pattern_callback_;
  std::function<void()> show_wall_kit_studio_callback_;
  std::function<void()> show_custom_collision_callback_;
  std::function<std::vector<std::string>()> list_graphics_kits_callback_;
  std::function<absl::Status(int, std::string_view)>
      apply_graphics_kit_preview_callback_;
  std::function<void(int)> clear_graphics_kit_preview_callback_;
  std::map<int, std::string> active_graphics_kit_previews_;
  std::function<void(int)> save_room_callback_;
  std::function<void(int)> pop_out_room_callback_;
  std::function<void(int)> duplicate_room_view_callback_;
  std::function<void(int, const zelda3::RoomObject&)> edit_graphics_callback_;
  MinecartTrackEditorPanel* minecart_track_panel_ = nullptr;
  MinecartRideInspectorState minecart_ride_state_;
  MinecartCanvasTool minecart_canvas_tool_;
  MinecartCollisionTool minecart_collision_tool_;
  bool minecart_owned_input_ = false;
  friend class DungeonCanvasCrumbleTestPeer;
  bool DrawCrumbleCanvas(const gui::CanvasRuntime& rt);
  bool DrawMinecartCanvas(const gui::CanvasRuntime& rt, zelda3::Room& room,
                          int room_id);
  bool DrawMinecartNodePlacement(const gui::CanvasRuntime& rt,
                                 zelda3::Room& room, int room_id);
  bool show_crumble_floor_ = false;
  CrumbleFloorView crumble_floor_view_;
  RoomStatePreview room_state_preview_;
  // Syncs the annotation tool to the room and draws its controls row.
  void DrawAnnotationControls(int room_id);
  // Draws the annotation layer; true while the Annotate tool owns input.
  bool DrawAnnotationCanvas(const gui::CanvasRuntime& rt);
  // Drops any in-flight room edit gesture before another tool takes input.
  void CancelRoomEditGesturesForTool();
  AnnotationCanvasTool annotation_tool_;
  bool show_minecart_tracks_ = false;
  bool is_pinned_ = false;
  std::function<void(bool)> pin_callback_;
  const project::YazeProject* project_ = nullptr;
  mutable std::string directory_project_file_;
  mutable std::string directory_code_root_;
  mutable std::vector<zelda3::SpriteDirectoryEntry> sprite_directory_;
  mutable std::string sprite_directory_problem_;
  CastleGuardView guard_view_;
  int sprite_conflict_room_ = -1;
  std::unordered_map<size_t, std::string> sprite_conflicts_;
  DungeonMechanicCollision mechanic_collision_;
  std::unique_ptr<DungeonMechanicCollision> build_footprints_;
  int footprint_room_ = -1;
  d4_water::Preview d4_water_preview_;
  zelda3::SpritePreviewResourceCache sprite_preview_resources_;
  // Room graphics revisions are globally unique. Retain indexed pixels across
  // connected-room draws; presentation (palette, position, zoom) stays live.
  using SpritePreviewKey = std::tuple<uint64_t, uint8_t, int, bool, bool,
                                      const zelda3::SpriteOamLayout*>;
  using ItemPreviewKey = std::pair<uint64_t, uint8_t>;
  struct CachedSpritePreview {
    std::vector<uint8_t> pixels;
    SDL_Rect bounds{};
    uint64_t sheet_revision = 0;
  };
  util::LruCache<SpritePreviewKey, CachedSpritePreview> sprite_preview_cache_{
      128};
  util::LruCache<ItemPreviewKey, CachedSpritePreview> item_preview_cache_{64};

  bool show_track_collision_overlay_ = false;
  bool show_track_collision_legend_ = true;
  bool show_entrance_camera_ = false;
  bool show_camera_quadrant_overlay_ = false;
  bool show_minecart_sprite_overlay_ = false;
  bool show_track_gap_overlay_ = false;
  bool show_track_route_overlay_ = false;
  bool show_custom_objects_overlay_ = false;
  bool show_custom_collision_overlay_ = false;
  bool show_water_fill_overlay_ = false;
  bool show_water_class_overlay_ = false;
  bool show_layout_lint_overlay_ = true;
  std::optional<size_t> focused_layout_lint_index_;
  struct CachedRoomLintState {
    int room_id = -1;
    uint64_t fingerprint = 0;
    std::vector<zelda3::DungeonLayoutLintFinding> findings;
  };
  CachedRoomLintState layout_lint_cache_;
  bool show_room_details_ = false;
  MetadataEditCallback metadata_edit_callback_;
  MetadataBatchEditCallback metadata_batch_edit_callback_;
  ChestEditCallback chest_edit_callback_;
  ChestDeleteCallback chest_delete_callback_;
  DungeonChestEditorState chest_editor_state_;
  DungeonChestEditDialogState chest_edit_dialog_state_;
  DoorConnectionPreviewCallback door_connection_preview_callback_;
  DoorConnectionApplyCallback door_connection_apply_callback_;
  std::function<void(int, size_t)> door_connection_navigation_callback_;
  DungeonConnectionEditorState connection_editor_state_;
  RoomDocumentExportCallback room_document_export_callback_;
  RoomTransferPreviewCallback room_transfer_preview_callback_;
  RoomTransferApplyCallback room_transfer_apply_callback_;
  DungeonRoomTransferEditorState room_transfer_state_;
  bool compact_header_mode_ = false;
  bool header_read_only_ = false;
  std::shared_ptr<dungeon_art::Picker> art_picker_;
  bool header_visible_ = true;
  bool show_header_hidden_metadata_hud_ = true;

  bool track_direction_map_enabled_ = true;
  std::vector<uint16_t> track_tile_order_;
  std::vector<uint16_t> switch_tile_order_;
  DungeonRenderingHelpers::TrackCollisionConfig track_collision_config_;
  std::unordered_map<int, DungeonRenderingHelpers::CollisionOverlayCache>
      collision_overlay_cache_;
  std::bitset<256> minecart_sprite_ids_{};

  // Object rendering cache
  struct ObjectRenderCache {
    int object_id;
    int object_x, object_y, object_size;
    uint64_t palette_hash;
    gfx::Bitmap rendered_bitmap;
    bool is_valid;
  };
  std::vector<ObjectRenderCache> object_render_cache_;
  uint64_t last_palette_hash_ = 0;

  // Debug state flags
  bool show_room_debug_info_ = false;
  bool show_texture_debug_ = false;
  bool show_object_bounds_ = false;
  bool show_layer_info_ = false;
  bool show_grid_ = false;  // Grid off by default for dungeon editor
  bool show_coordinate_overlay_ =
      false;  // Show camera coordinates on hover (toggle via Debug menu)
  int layout_override_ = -1;  // -1 for no override
  int custom_grid_size_ = 8;
  bool animate_tiles_ = false;
  float anim_timer_seconds_ = 0.0f;
  int manual_anim_frame_ = 0;
  ObjectRenderMode object_render_mode_ =
      ObjectRenderMode::Emulator;  // Default to emulator rendering

  // Object outline filtering toggles
  struct ObjectOutlineToggles {
    bool show_type1_objects = true;   // Standard objects (0x00-0xFF)
    bool show_type2_objects = true;   // Extended objects (0x100-0x1FF)
    bool show_type3_objects = true;   // Special objects (0xF00-0xFFF)
    bool show_layer0_objects = true;  // Primary / upper layer (BG1)
    bool show_layer1_objects = true;  // BG2 overlay / lower layer (BG2)
    bool show_layer2_objects = true;  // BG1 overlay room stream
  };
  ObjectOutlineToggles object_outline_toggles_;

  // Entity overlay visibility toggles
  struct EntityVisibility {
    bool show_sprites = true;    // Show sprite entities
    bool show_pot_items = true;  // Show pot item entities
    bool show_chests = true;  // Show chest receipt labels above chest objects
  };
  EntityVisibility entity_visibility_;

  gfx::IRenderer* renderer_ = nullptr;

  // Previous room state for change detection (per-viewer)
  int prev_blockset_ = -1;
  int prev_palette_ = -1;
  int prev_layout_ = -1;
  int prev_spriteset_ = -1;

  std::string issue_report_popup_title_;
  std::string issue_report_popup_kind_;
  std::string issue_report_popup_diagnostics_;
  std::string issue_report_popup_log_target_path_;
  std::string issue_report_popup_screenshot_dir_;
  std::string issue_report_popup_screenshot_path_;
  std::string issue_report_popup_last_log_path_;
  std::string issue_report_popup_status_message_;
  std::string issue_report_popup_id_ =
      "Report Dungeon Issue##DungeonIssueReportPopup";
  int issue_report_popup_room_id_ = -1;
  int issue_report_category_index_ = 0;
  bool issue_report_popup_persisted_ = false;
  bool issue_report_popup_status_is_error_ = false;
  char issue_report_summary_[256]{};
  char issue_report_notes_[2048]{};
  bool has_canvas_capture_region_ = false;
  int canvas_capture_x_ = 0;
  int canvas_capture_y_ = 0;
  int canvas_capture_width_ = 0;
  int canvas_capture_height_ = 0;
  std::vector<ChangePingRect> change_ping_rects_;
  double change_ping_start_time_ = -1.0;
  std::function<void(int, const zelda3::RoomObject&)>
      edit_object_tiles_callback_;
  std::function<void(int, const zelda3::RoomObject&)>
      check_object_coverage_callback_;
};

}  // namespace editor
}  // namespace yaze

#endif
