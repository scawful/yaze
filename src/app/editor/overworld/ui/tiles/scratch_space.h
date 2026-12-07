#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_TILES_SCRATCH_SPACE_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_TILES_SCRATCH_SPACE_H_

#include <filesystem>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "app/editor/overworld/painting/tile_brush.h"
#include "app/editor/overworld/scratch_workspace.h"

namespace yaze::editor {

class OverworldEditor;

inline constexpr float kMinScratchPageListWidth = 140.0f;
inline constexpr float kMaxScratchPageListWidth = 420.0f;
inline constexpr float kDefaultScratchPageListWidth = 200.0f;
inline constexpr float kMinScratchZoomScale = 0.5f;
inline constexpr float kMaxScratchZoomScale = 4.0f;

/// @brief Zoom presets for the Overworld Scratch Space canvas viewer.
enum class OverworldScratchZoomMode : int {
  kFit = 0,
  k1x = 1,
  k2x = 2,
  k3x = 3,
  k4x = 4,
  kCustom = 5,
};

/// @brief Persistent UI layout and viewer preferences for Overworld Scratch.
struct OverworldScratchPrefs {
  static constexpr int kCurrentVersion = 1;

  int version = kCurrentVersion;
  float page_list_width = kDefaultScratchPageListWidth;
  OverworldScratchZoomMode zoom_mode = OverworldScratchZoomMode::kFit;
  float custom_zoom = 2.0f;
  bool show_tile16_grid = true;
  bool show_tile8_grid = false;
  bool details_open = false;

  bool operator==(const OverworldScratchPrefs& other) const = default;

  static float ClampPageListWidth(float width);
  static float ClampZoomScale(float scale);
  static std::filesystem::path PrefsPathForScratchFile(
      const std::filesystem::path& scratch_path);

  std::string ToJsonString() const;
  static absl::StatusOr<OverworldScratchPrefs> FromJsonString(
      absl::string_view contents);
  absl::Status Save(const std::filesystem::path& path) const;
  static absl::StatusOr<OverworldScratchPrefs> Load(
      const std::filesystem::path& path);
};

/// @brief Resolve effective aspect-locked zoom scale for the scratch canvas.
float ResolveScratchZoomScale(OverworldScratchZoomMode mode, float custom_scale,
                              float avail_w, float avail_h, int page_width,
                              int page_height);

/// @brief Step zoom across 1x/2x/3x/4x presets on Ctrl/Cmd+Wheel input.
float StepScratchZoom(float current_scale, float wheel_delta,
                      OverworldScratchZoomMode* out_mode);

/// @brief Step page index safely on Up/Down keyboard navigation.
int StepScratchPageIndex(int current_idx, int page_count, int delta);

/// @brief Count populated (non-zero when in use) Tile16 slots on a page.
int CountPopulatedScratchSlots(const ScratchPage& page);

/// @brief Format a compact dimension and slot count summary for a page row.
std::string FormatScratchPageSlotSummary(const ScratchPage& page);

/// @brief Extract a row-major TileBrush from a clamped page cell rectangle.
TileBrush BuildScratchBrushFromRect(const ScratchPage& page, int min_x,
                                    int min_y, int max_x, int max_y);

/// @brief Format aligned hex Tile16 IDs for the raw dump disclosure view.
std::string FormatScratchRawTileIdsDump(const ScratchPage& page,
                                        bool selection_only, int min_x,
                                        int min_y, int max_x, int max_y);

/// @brief Access per-editor scratch UI preferences (for unit tests).
OverworldScratchPrefs GetOverworldScratchPrefsForTesting(
    const OverworldEditor* editor);
void SetOverworldScratchPrefsForTesting(const OverworldEditor* editor,
                                        const OverworldScratchPrefs& prefs);

/// @brief Release transient per-editor scratch UI state on editor teardown.
void ClearOverworldScratchUiState(const OverworldEditor* editor);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_TILES_SCRATCH_SPACE_H_
