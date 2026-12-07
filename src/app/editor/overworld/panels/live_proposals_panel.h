#ifndef YAZE_APP_EDITOR_OVERWORLD_PANELS_LIVE_PROPOSALS_PANEL_H
#define YAZE_APP_EDITOR_OVERWORLD_PANELS_LIVE_PROPOSALS_PANEL_H

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/core/icons.h"
#include "core/rom_settings.h"
#include "rom/expanded_overworld_layout_descriptor.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}
namespace zelda3 {
struct GameData;
}
}  // namespace yaze

namespace yaze::editor {

struct LiveProposal;
class OverworldEditor;

namespace region_diff {

/// Candidate handoff bundle or ROM discovered near the live workspace.
struct HandoffCandidate {
  std::string label;
  std::string path;
  bool is_project = false;
  std::string modified_hint;
};

/// Resolved files & optional address configuration from a .yaze project,
/// .yazeproj directory, or standalone .sfc/.smc ROM.
struct ResolvedSourceBundle {
  std::string label;
  std::string input_path;
  std::string project_path;
  std::string rom_path;
  std::string preview_path;
  bool is_project = false;
  bool experimental_page_tile16 = false;
  std::optional<core::RomAddressOverrides> address_overrides;
};

/// Per-map overworld Tile16 and definition diff summary (0x00..0xBF).
struct ChangedMapDiff {
  int map_id = 0;
  std::string name;
  int changed_tile16_cells = 0;
  int changed_definition_cells = 0;
  bool has_page_tile16_diff = false;
  uint8_t live_pal_set = 0;
  uint8_t handoff_pal_set = 0;
  // Row-major 32x32 cell diff flags:
  // bit 0 = Tile16 grid ID changed, bit 1 = effective Tile16 definition changed.
  std::array<uint8_t, 1024> diff_cell_mask{};
  std::array<uint16_t, 1024> live_tiles{};
  std::array<uint16_t, 1024> handoff_tiles{};
  bool selected = false;
};

enum class PaletteChangeKind {
  kVanillaPalSet,
  kBank45Main,
  kBank45Aux,
  kBank45Anim,
  kBank45PalSet,
  kBank45Raw,
  kMapPaletteAssignment,
};

/// Diff entry for vanilla PalSets (0x00..0x1E), Bank $45 extension tables
/// (0x22F400..0x22FFFF), or per-map palette selectors (OOSOW192 record 31 /
/// ZSv3 0x4C635).
struct ChangedPaletteEntry {
  PaletteChangeKind kind = PaletteChangeKind::kVanillaPalSet;
  int id = 0;
  std::string label;
  std::string detail;
  uint32_t live_pc_address = 0;
  uint32_t source_pc_address = 0;
  std::vector<uint8_t> live_bytes;
  std::vector<uint8_t> handoff_bytes;
  bool selected = false;
};

enum class PreviewChangeStatus { kAdded, kModified, kRemoved };

/// Diff entry for one `parent_map` entry in `preview-v1.json`.
struct ChangedPreviewEntry {
  int parent_map = 0;
  std::string label;
  PreviewChangeStatus status = PreviewChangeStatus::kModified;
  int transfer_count = 0;
  bool has_metadata = false;
  std::string metadata_path;
  std::vector<std::string> asset_paths;
  bool selected = false;
};

/// Full diff snapshot computed against the live ROM/project and a handoff source.
struct RegionDiffReport {
  std::string live_label;
  std::string handoff_label;
  std::string source_input_path;
  std::string source_project_path;
  std::string source_rom_path;
  std::string source_preview_path;
  std::string live_project_path;
  std::string live_rom_path;
  std::string live_preview_path;
  bool live_is_native_oosow = false;
  bool handoff_is_native_oosow = false;
  bool handoff_experimental_page_tile16 = false;
  std::optional<core::RomAddressOverrides> handoff_address_overrides;

  std::vector<ChangedMapDiff> changed_maps;
  std::vector<ChangedPaletteEntry> changed_palettes;
  std::vector<ChangedPreviewEntry> changed_previews;

  // Cached source data used for Before/After previews & selective import.
  std::vector<uint8_t> handoff_rom_bytes;
  std::vector<gfx::Tile16> handoff_tiles16_world0;
  std::vector<gfx::Tile16> handoff_tiles16_world1;
  std::vector<gfx::Tile16> handoff_tiles16_world2;
  bool handoff_has_world1_bank = false;
  bool handoff_has_world2_bank = false;
  std::vector<rom::NativePageTile16Definition> handoff_page_tile16;
  std::string handoff_preview_json;
};

/// Crisp 512x512 RGBA8888 comparison buffers for Live (Before), Handoff (After),
/// and a semi-transparent diff highlight overlay.
struct MapComparisonBitmaps {
  int width = 512;
  int height = 512;
  std::vector<uint8_t> live_rgba;
  std::vector<uint8_t> handoff_rgba;
  std::vector<uint8_t> diff_overlay_rgba;
  int changed_tile16_cells = 0;
  int changed_definition_cells = 0;
};

struct CherryPickOptions {
  bool create_backup = true;
  bool write_disk = true;
  bool update_project_hash = true;
};

struct CherryPickImportResult {
  std::string backup_path;
  std::string preview_path;
  std::string new_rom_sha1;
  bool rom_modified = false;
  bool preview_modified = false;
  bool crc_resealed = false;
  bool project_hash_updated = false;
  int maps_imported = 0;
  int palettes_imported = 0;
  int previews_imported = 0;
  int copied_asset_count = 0;
  std::vector<std::string> warnings;
};

/// Discover sibling/recent handoff .yaze project files and scratch bundles
/// present on disk without hardcoding required directory layouts.
std::vector<HandoffCandidate> DiscoverHandoffSources(
    const project::YazeProject* live_project, const Rom* live_rom);

/// Parse a .yaze descriptor cleanly without touching global resource labels,
/// or resolve a .yazeproj folder or raw .sfc/.smc ROM path.
absl::StatusOr<ResolvedSourceBundle> ResolveHandoffSource(
    const std::string& path);

/// Compute changed overworld maps (0x00..0xBF), changed PalSets / Bank $45
/// palettes / per-map palette assignments, and changed `preview-v1.json` entries.
absl::StatusOr<RegionDiffReport> ComputeRegionDiff(
    const Rom& live_rom, const project::YazeProject* live_project,
    const std::string& source_path);

/// Build 512x512 RGBA before/after map renders + diff cell highlight overlay.
absl::StatusOr<MapComparisonBitmaps> BuildMapComparisonBitmaps(
    const Rom& live_rom, const project::YazeProject* live_project,
    const RegionDiffReport& report, int changed_map_index);

/// Atomically back up the live ROM (when ROM bytes change) and cherry-pick only
/// checked maps, palettes, and preview-v1.json entries + companion assets into
/// the live ROM, project descriptor, and OverworldEditor (if non-null).
absl::StatusOr<CherryPickImportResult> ApplyCherryPickImport(
    Rom* live_rom, project::YazeProject* live_project,
    zelda3::GameData* live_game_data, OverworldEditor* editor_to_refresh,
    const RegionDiffReport& report, const CherryPickOptions& options = {});

}  // namespace region_diff

/// Inbox for agent-offered overworld proposals and visual Region Diff importer.
/// While Inbox is active the selected proposal draws as a ghost on the canvas.
class LiveProposalsPanel : public EditorPanel {
 public:
  LiveProposalsPanel() = default;
  ~LiveProposalsPanel() override;

  std::string GetId() const override { return "overworld.proposals"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Proposals"; }
  std::string GetIcon() const override { return ICON_MD_INBOX; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  // Wide enough for Inbox actions and side-by-side Region Diff comparison.
  float GetPreferredWidth() const override { return 420.0f; }
  // A standalone inbox: listed in the window browser, opened on demand (an
  // offer opens it). Not an inspector section, since it lists proposals for
  // every map, not the canvas selection.
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  void Draw(bool* p_open) override;

 private:
  void DrawInboxTab(OverworldEditor* editor);
  void DrawRegionDiffTab(OverworldEditor* editor);
  void RefreshRegionDiffPreview(OverworldEditor* editor);
  void ReleaseRegionDiffBitmaps();

  // Shows `status` under the buttons until the next action or a re-offer of
  // the same id; ok clears it.
  void Remember(const std::string& id, int offer_serial,
                const absl::Status& status);
  // Images: one texture per attachment of the selected proposal. The cache is
  // rebuilt when the selection (id + packet sha) changes.
  void DrawAttachments(const LiveProposal& proposal);
  void ReleaseImages();

  std::string images_for_;
  std::vector<std::unique_ptr<gfx::Bitmap>> images_;
  int enlarged_ = -1;  // attachment shown in the enlarge popup

  char comment_[512] = {};
  std::string error_id_;        // proposal the error belongs to
  int error_offer_serial_ = 0;  // ...and which offer of it
  std::string error_;

  // Region Diff & Cherry-Pick Importer state.
  char source_path_[1024] = {};
  std::vector<region_diff::HandoffCandidate> discovered_sources_;
  bool discovery_initialized_ = false;
  std::string discovery_project_key_;
  std::unique_ptr<region_diff::RegionDiffReport> diff_report_;
  int selected_changed_map_ = -1;
  bool show_diff_overlay_ = true;
  std::unique_ptr<gfx::Bitmap> preview_before_bmp_;
  std::unique_ptr<gfx::Bitmap> preview_after_bmp_;
  std::unique_ptr<gfx::Bitmap> preview_diff_bmp_;
  int preview_map_index_ = -1;
  int preview_changed_cells_ = 0;
  int preview_def_cells_ = 0;
  std::string diff_status_message_;
  bool diff_status_is_error_ = false;
  std::optional<region_diff::CherryPickImportResult> last_import_result_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_PANELS_LIVE_PROPOSALS_PANEL_H
