#ifndef YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_STATE_H_
#define YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_STATE_H_

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "app/editor/overworld/catalog_drop_session.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/core/drag_drop.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {

namespace plan_art {
struct Review;
struct Surface;
}  // namespace plan_art

// A large area shares a cell grid. Its physical pages can still use
// different Tile16 definitions and sheets. Compare only the art in use.
inline bool CatalogTileMatchesPage(const ProjectGraphicsImportContext& anchor,
                                   const ProjectGraphicsImportContext& page,
                                   int id) {
  if (id < 0 || id >= static_cast<int>(anchor.definitions.size()) ||
      id >= static_cast<int>(page.definitions.size()))
    return false;
  for (int q = 0; q < 4; ++q) {
    const auto& part = zelda3::Tile16QuadrantInfo(anchor.definitions[id], q);
    if (!(part == zelda3::Tile16QuadrantInfo(page.definitions[id], q)))
      return false;
    const size_t ch = part.id_;
    if (ch >= anchor.characters.size() || ch >= page.characters.size() ||
        ch >= anchor.character_sources.size() ||
        ch >= page.character_sources.size() ||
        anchor.characters[ch] != page.characters[ch] ||
        anchor.character_sources[ch] != page.character_sources[ch])
      return false;
    const size_t start = part.palette_ * 16;
    if (start + 16 > anchor.palette.size())
      return false;
    for (size_t i = start; i < start + 16; ++i)
      if (anchor.palette[i] != page.palette[i])
        return false;
  }
  return true;
}

// A queued texture is not yet a review. Scrolling to the controls may
// clip the image again, so remember the last visible review until retirement.
struct CatalogPreviewReceipt {
  std::optional<CatalogDropFingerprint> shown;
  int first_frame = -1;
  const void* texture = nullptr;
  uint32_t generation = 0;

  // IsItemVisible also accepts a single uncovered edge of a scrolled image.
  static bool FullyShown(ImVec2 a, ImVec2 b, ImVec2 lo, ImVec2 hi) {
    return a.x < b.x && a.y < b.y && a.x >= lo.x && a.y >= lo.y &&
           b.x <= hi.x && b.y <= hi.y;
  }

  void Observe(const CatalogDropReview& drop, bool visible, int frame,
               const void* handle = nullptr, uint32_t version = 0) {
    if (handle != texture || version != generation) {
      shown.reset();
      first_frame = -1;
      texture = handle;
      generation = version;
    }
    if (!visible || !drop.preview_valid || drop.blocked)
      return;
    if (!shown || *shown != drop.fingerprint || frame < first_frame) {
      shown = drop.fingerprint;
      first_frame = frame;
    }
  }

  bool Ready(const CatalogDropReview& drop, bool texture_ready, int frame,
             const void* handle = nullptr, uint32_t version = 0) const {
    if (texture != handle || generation != version)
      return false;
    return texture_ready && drop.preview_valid && !drop.blocked && shown &&
           *shown == drop.fingerprint && frame > first_frame;
  }
};

/// Editor-side state for one catalog drop. The canvas receiver fills `payload`
/// and `target`; nothing here ever points into live document data.
struct CatalogDropEditorState {
  // Document lifetime, independent of opening and closing a review window.
  std::shared_ptr<struct CatalogSketch> sketch;
  // A failed stroke is copy-only. Keep it in this editor across document
  // switches, never as a placement, preview, or instruction to replay.
  // Project, proposal queue, project ROM, loaded ROM, logical surface.
  // The final field stays empty for the original overworld document.
  using DraftKey = std::array<std::string, 5>;
  std::map<DraftKey, std::string> stroke_copies;
  // Only saved command history survives a canvas switch. Never retain
  // drag payloads, brushes, previews, pending reviews or browser state.
  struct PausedHistory;
  std::map<DraftKey, std::shared_ptr<PausedHistory>> paused_history;
  void PauseSketch();
  void ResumeHistory();
  // A drawing drag cannot become a terrain review when switching canvases.
  // Retain only the press time, never a pointer to the retired document.
  std::optional<double> drawing_press;
  CatalogDropEditorState() = default;
  CatalogDropEditorState(const CatalogDropEditorState&) = delete;
  CatalogDropEditorState& operator=(const CatalogDropEditorState&) = delete;
  ~CatalogDropEditorState() { RetirePreview(); }

  // A drop is being reviewed, was refused, or shows the last outcome.
  bool active = false;
  bool focus_requested = false;
  ImVec2 window_pos{0.0f, 0.0f};

  gui::CatalogArtDragPayload payload;
  CatalogDropTarget target;
  std::optional<CatalogDropReview> review;
  // Why the drop could not be reviewed at all (fidelity refusal, bad crop,
  // area-edge footprint, ...). Shown in red; Place does not exist.
  std::string refusal;
  // Result of the last Place attempt (stale refusal or success note).
  std::string outcome;
  bool outcome_is_error = false;

  // Hover feedback while art is dragged over the canvas (no document access).
  struct Hover {
    bool valid = false;
    int frame = -1;
    CatalogDropTarget target;
    int art_width = 0;
    int art_height = 0;
    std::string refusal;  // Destination-fidelity refusal under the cursor.
  } hover;

  // Destination preview texture. Heap-allocated: queued texture commands hold
  // the bitmap's address.
  std::unique_ptr<gfx::Bitmap> preview;
  uint64_t preview_key = 0;
  CatalogPreviewReceipt receipt;

  bool TextureReady() const;

  bool CanPlace(int frame) const {
    return active && refusal.empty() && review && TextureReady() &&
           receipt.Ready(*review, true, frame, preview->texture(),
                         preview->generation());
  }

  void RetirePreview();
  void BindPlanReview(plan_art::Review pending);
  void Clear();
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_STATE_H_
