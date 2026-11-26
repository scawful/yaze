#ifndef YAZE_APP_GUI_CORE_DRAG_DROP_H_
#define YAZE_APP_GUI_CORE_DRAG_DROP_H_

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "util/i18n/tr.h"

#include "imgui/imgui.h"

namespace yaze {

namespace zelda3 {
class Room;
}

namespace gui {

// ============================================================================
// Payload type identifiers for ImGui drag-drop
// ============================================================================

constexpr const char* kDragPayloadTile16 = "YAZE_TILE16";
constexpr const char* kDragPayloadSprite = "YAZE_SPRITE";
constexpr const char* kDragPayloadPalette = "YAZE_PALETTE";
constexpr const char* kDragPayloadRoomObject = "YAZE_ROOM_OBJ";
constexpr const char* kDragPayloadPanel = "YAZE_PANEL";
constexpr const char* kDragPayloadGfxSheet = "YAZE_GFX_SHEET";
constexpr const char* kDragPayloadGfxTile = "YAZE_GFX_TILE";
constexpr const char* kDragPayloadCatalogArt = "YAZE_CATALOG_ART";
constexpr const char* kDragPayloadGfxSubset = "YAZE_GFX_SUBSET";

// ============================================================================
// Payload structs
// ============================================================================

struct TileDragPayload {
  int tile_id;
  int source_map_id;
};

struct SpriteDragPayload {
  int sprite_id;
  int source_room_id;
};

struct PaletteDragPayload {
  int group_index;
  int palette_index;
  int color_index;
};

struct RoomObjectDragPayload {
  uint16_t object_id;
  int source_room_id;
  int x;
  int y;
  uint8_t size;
  // Palette items have no source room, even when the palette displays one.
  const zelda3::Room* source_room = nullptr;
};

// Drag payload for the Layout Designer. Panel IDs are bounded strings
// ("dungeon.room_selector" style), so the payload stays POD-copyable
// through ImGui's raw-memory drag-drop.
struct PanelDragPayload {
  char panel_id[128] = {};
};

// Graphics sheet capture for Scratch / Catalog transfer.
struct GfxSheetDragPayload {
  uint16_t sheet_id = 0;
  const void* owner = nullptr;
};

// One 8x8 tile within a graphics sheet (tile_index = y/8*16 + x/8).
struct GfxTileDragPayload {
  uint16_t sheet_id = 0;
  uint16_t tile_index = 0;
};

// Logical art crop or sheet rectangle dragged from CatalogTileBrowser.
struct CatalogArtDragPayload {
  char catalog_path[256] = {};
  char source_id[128] = {};
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  int bpp = 3;
  const void* browser_state = nullptr;
};

struct GfxSubsetDragPayload {
  static constexpr int kMaxWidth = 128;
  static constexpr int kMaxHeight = 32;
  int source_sheet_id = -1;  // >= 0 for ROM sheet, -1 for scratch/imported
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  int bpp = 3;  // 3 (indices 0..7) or 4 (indices 0..15)
  bool skip_zero = true;
  unsigned char pixels[kMaxWidth * kMaxHeight]{};
};

inline bool BeginGfxSubsetDragSource(const GfxSubsetDragPayload& payload,
                                     ImGuiDragDropFlags flags = 0) {
  if (payload.width <= 0 || payload.height <= 0 ||
      payload.width > GfxSubsetDragPayload::kMaxWidth ||
      payload.height > GfxSubsetDragPayload::kMaxHeight) {
    return false;
  }
  if (!ImGui::BeginDragDropSource(flags)) {
    return false;
  }
  ImGui::SetDragDropPayload(kDragPayloadGfxSubset, &payload, sizeof(payload));
  ImGui::Text("%dx%d (%dbpp)", payload.width, payload.height, payload.bpp);
  return true;
}

inline bool AcceptGfxSubsetDrop(GfxSubsetDragPayload* out) {
  if (out == nullptr) {
    return false;
  }
  if (const ImGuiPayload* payload =
          ImGui::AcceptDragDropPayload(kDragPayloadGfxSubset);
      payload && payload->DataSize == sizeof(GfxSubsetDragPayload)) {
    *out = *static_cast<const GfxSubsetDragPayload*>(payload->Data);
    return true;
  }
  return false;
}

// ============================================================================
// Drag source helpers (call inside an ImGui widget loop)
// ============================================================================

/// Begin a tile16 drag source. Call after rendering a tile widget.
/// Returns true while dragging is active.
inline bool BeginTileDragSource(int tile_id, int map_id) {
  if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    TileDragPayload payload{tile_id, map_id};
    ImGui::SetDragDropPayload(kDragPayloadTile16, &payload, sizeof(payload));
    ImGui::Text(tr("Tile #%d"), tile_id);
    ImGui::EndDragDropSource();
    return true;
  }
  return false;
}

inline bool BeginSpriteDragSource(int sprite_id, int room_id) {
  if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    SpriteDragPayload payload{sprite_id, room_id};
    ImGui::SetDragDropPayload(kDragPayloadSprite, &payload, sizeof(payload));
    ImGui::Text(tr("Sprite #%d"), sprite_id);
    ImGui::EndDragDropSource();
    return true;
  }
  return false;
}

inline bool BeginPaletteDragSource(int group_idx, int palette_idx,
                                   int color_idx) {
  if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    PaletteDragPayload payload{group_idx, palette_idx, color_idx};
    ImGui::SetDragDropPayload(kDragPayloadPalette, &payload, sizeof(payload));
    ImGui::Text(tr("Color [%d:%d:%d]"), group_idx, palette_idx, color_idx);
    ImGui::EndDragDropSource();
    return true;
  }
  return false;
}

inline bool BeginRoomObjectDragSource(
    uint16_t object_id, int room_id, int pos_x, int pos_y, uint8_t size = 0,
    const zelda3::Room* source_room = nullptr) {
  if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    RoomObjectDragPayload payload{object_id, room_id, pos_x,
                                  pos_y,     size,    source_room};
    ImGui::SetDragDropPayload(kDragPayloadRoomObject, &payload,
                              sizeof(payload));
    ImGui::Text(tr("Object 0x%04X"), object_id);
    ImGui::EndDragDropSource();
    return true;
  }
  return false;
}

inline bool BeginPanelDragSource(const char* panel_id,
                                 const char* preview_label) {
  if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    PanelDragPayload payload;
    if (panel_id != nullptr) {
      std::strncpy(payload.panel_id, panel_id, sizeof(payload.panel_id) - 1);
    }
    ImGui::SetDragDropPayload(kDragPayloadPanel, &payload, sizeof(payload));
    ImGui::TextUnformatted(preview_label != nullptr ? preview_label : panel_id);
    ImGui::EndDragDropSource();
    return true;
  }
  return false;
}

inline bool BeginGfxSheetDragSource(uint16_t sheet_id, const void* owner) {
  if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    GfxSheetDragPayload payload{sheet_id, owner};
    ImGui::SetDragDropPayload(kDragPayloadGfxSheet, &payload, sizeof(payload));
    ImGui::Text(tr("Sheet 0x%02X"), sheet_id);
    ImGui::EndDragDropSource();
    return true;
  }
  return false;
}

inline bool BeginGfxTileDragSource(uint16_t sheet_id, uint16_t tile_index) {
  if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    GfxTileDragPayload payload{sheet_id, tile_index};
    ImGui::SetDragDropPayload(kDragPayloadGfxTile, &payload, sizeof(payload));
    ImGui::Text(tr("Sheet 0x%02X tile %d"), sheet_id, tile_index);
    ImGui::EndDragDropSource();
    return true;
  }
  return false;
}

// ============================================================================
// Drop target helpers (call inside a widget that should accept drops)
// ============================================================================

/// Accept a tile16 drop. Returns true if a payload was accepted.
inline bool AcceptTileDrop(TileDragPayload* out) {
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload =
            ImGui::AcceptDragDropPayload(kDragPayloadTile16)) {
      *out = *static_cast<const TileDragPayload*>(payload->Data);
      ImGui::EndDragDropTarget();
      return true;
    }
    ImGui::EndDragDropTarget();
  }
  return false;
}

inline bool AcceptSpriteDrop(SpriteDragPayload* out) {
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload =
            ImGui::AcceptDragDropPayload(kDragPayloadSprite)) {
      *out = *static_cast<const SpriteDragPayload*>(payload->Data);
      ImGui::EndDragDropTarget();
      return true;
    }
    ImGui::EndDragDropTarget();
  }
  return false;
}

inline bool AcceptPaletteDrop(PaletteDragPayload* out) {
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload =
            ImGui::AcceptDragDropPayload(kDragPayloadPalette)) {
      *out = *static_cast<const PaletteDragPayload*>(payload->Data);
      ImGui::EndDragDropTarget();
      return true;
    }
    ImGui::EndDragDropTarget();
  }
  return false;
}

// In-room drags already move the selected object through the canvas handler.
inline const RoomObjectDragPayload* RoomObjectDropFor(
    const zelda3::Room& destination) {
  const auto* active = ImGui::GetDragDropPayload();
  if (!active || !active->IsDataType(kDragPayloadRoomObject) ||
      active->DataSize != sizeof(RoomObjectDragPayload)) {
    return nullptr;
  }
  const auto* object = static_cast<const RoomObjectDragPayload*>(active->Data);
  return object->source_room == &destination ? nullptr : object;
}

inline bool AcceptRoomObjectDrop(const zelda3::Room& destination,
                                 RoomObjectDragPayload* out) {
  if (!RoomObjectDropFor(destination)) {
    return false;
  }
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload =
            ImGui::AcceptDragDropPayload(kDragPayloadRoomObject)) {
      *out = *static_cast<const RoomObjectDragPayload*>(payload->Data);
      ImGui::EndDragDropTarget();
      return true;
    }
    ImGui::EndDragDropTarget();
  }
  return false;
}

// Accepts a panel drag payload assuming BeginDragDropTarget has already
// been entered by the caller (so the target can draw drop-preview hints
// before committing to accept). Returns true when the user releases over
// the target with a YAZE_PANEL payload in flight.
inline bool AcceptPanelDropWithinTarget(PanelDragPayload* out) {
  if (const ImGuiPayload* payload =
          ImGui::AcceptDragDropPayload(kDragPayloadPanel)) {
    *out = *static_cast<const PanelDragPayload*>(payload->Data);
    return true;
  }
  return false;
}

inline bool AcceptGfxSheetDrop(GfxSheetDragPayload* out) {
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload =
            ImGui::AcceptDragDropPayload(kDragPayloadGfxSheet);
        payload && payload->DataSize == sizeof(GfxSheetDragPayload)) {
      *out = *static_cast<const GfxSheetDragPayload*>(payload->Data);
      ImGui::EndDragDropTarget();
      return true;
    }
    ImGui::EndDragDropTarget();
  }
  return false;
}

inline bool AcceptGfxTileDrop(GfxTileDragPayload* out) {
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload =
            ImGui::AcceptDragDropPayload(kDragPayloadGfxTile)) {
      *out = *static_cast<const GfxTileDragPayload*>(payload->Data);
      ImGui::EndDragDropTarget();
      return true;
    }
    ImGui::EndDragDropTarget();
  }
  return false;
}

inline bool BeginCatalogArtDragSource(const char* catalog_path,
                                      const char* source_id, int x, int y,
                                      int width, int height, int bpp,
                                      const void* browser_state,
                                      const char* preview_label = nullptr) {
  if (!source_id || source_id[0] == '\0' || width <= 0 || height <= 0) {
    return false;
  }
  if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
    CatalogArtDragPayload payload{};
    if (catalog_path) {
      std::snprintf(payload.catalog_path, sizeof(payload.catalog_path), "%s",
                    catalog_path);
    }
    std::snprintf(payload.source_id, sizeof(payload.source_id), "%s",
                  source_id);
    payload.x = x;
    payload.y = y;
    payload.width = width;
    payload.height = height;
    payload.bpp = bpp;
    payload.browser_state = browser_state;
    ImGui::SetDragDropPayload(kDragPayloadCatalogArt, &payload,
                              sizeof(payload));
    if (preview_label && preview_label[0] != '\0') {
      ImGui::Text("%s (%dx%d, %dbpp)", preview_label, width, height, bpp);
    } else {
      ImGui::Text(tr("Catalog Art: %s (%dx%d, %dbpp)"), payload.source_id,
                  width, height, bpp);
    }
    ImGui::EndDragDropSource();
    return true;
  }
  return false;
}

inline bool AcceptCatalogArtDrop(CatalogArtDragPayload* out) {
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* payload =
            ImGui::AcceptDragDropPayload(kDragPayloadCatalogArt);
        payload && payload->DataSize == sizeof(CatalogArtDragPayload)) {
      *out = *static_cast<const CatalogArtDragPayload*>(payload->Data);
      ImGui::EndDragDropTarget();
      return true;
    }
    ImGui::EndDragDropTarget();
  }
  return false;
}

}  // namespace gui
}  // namespace yaze

#endif  // YAZE_APP_GUI_CORE_DRAG_DROP_H_
