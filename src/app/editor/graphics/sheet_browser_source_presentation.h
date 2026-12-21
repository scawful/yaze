#ifndef YAZE_APP_EDITOR_GRAPHICS_SHEET_BROWSER_SOURCE_PRESENTATION_H_
#define YAZE_APP_EDITOR_GRAPHICS_SHEET_BROWSER_SOURCE_PRESENTATION_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/types/span.h"
#include "app/editor/graphics/graphics_usage_palette.h"
#include "core/gfx_sheet_source.h"
#include "zelda3/gfx_sheet_inventory.h"

namespace yaze::zelda3 {
struct GameData;
}  // namespace yaze::zelda3

namespace yaze::editor {

enum class SheetSourceFormat {
  kNone = 0,
  kPng,
  kTextGrid,
};

enum class SheetRomSyncState {
  kNotApplicable = 0,
  kRomUnavailable,
  kMatchesRom,
  kDiffersFromRom,
  kSourceOnly,
};

enum class SheetCardBadgeTone {
  kNeutral = 0,
  kAccent,
  kInfo,
  kSuccess,
  kWarning,
  kError,
};

// Parsed once from source_sprite_sheets.json when the spec path changes;
// never re-read per frame.
struct SheetSourceSpecEntryMetadata {
  uint16_t sheet_id = 0;
  std::string source_rel;
  std::string why;
  std::string flag;
  std::vector<uint8_t> worlds;
  bool is_global = false;
  bool identity = false;
  std::string base_sha256;
};

class SheetSourceSpecMetadataIndex {
 public:
  static SheetSourceSpecMetadataIndex ParseSpecJson(std::string_view json_text);

  // Resolves the best-matching spec entry for `sheet_id`. Prefers exact
  // relative-path match against `source_path`, then world match, then first
  // entry for `sheet_id`.
  const SheetSourceSpecEntryMetadata* Find(
      uint16_t sheet_id, std::string_view source_path = {},
      std::optional<uint8_t> active_world = std::nullopt) const;

  bool empty() const { return entries_by_sheet_.empty(); }
  void clear() { entries_by_sheet_.clear(); }

 private:
  std::map<uint16_t, std::vector<SheetSourceSpecEntryMetadata>>
      entries_by_sheet_;
};

// Active-plane source provenance for a single sheet (0x00..0xFE).
struct SheetSourceOrigin {
  // True only when a source file actually backs `sheet_id` in the active
  // viewing plane. Never true for a world-scoped $DF-$FE row when viewing a
  // world that has no source entry for that sheet.
  bool is_source_backed_in_plane = false;
  // True when `sheet_id` is not source-backed in the active plane, but has
  // source entries in other OOSG worlds.
  bool has_source_in_other_worlds = false;
  // True for legacy sprite_sheet entries marked `"identity": true` in the spec.
  bool is_identity_override = false;
  // True for expanded global_sheet ($DF-$FE); false for sprite_sheet overrides.
  bool is_global = false;
  SheetSourceFormat format = SheetSourceFormat::kNone;
  std::string source_path;
  std::string source_filename;
  std::string flag;
  std::string spec_why;
  std::vector<uint8_t> worlds;
  std::vector<uint8_t> other_source_worlds;
  const core::GfxSheetSource::Sheet* active_sheet = nullptr;
};

struct SheetCardPresentationInput {
  uint16_t sheet_id = 0;
  SheetClassification classification;
  SheetSourceOrigin origin;
  SheetRomSyncState rom_sync = SheetRomSyncState::kNotApplicable;
  bool is_modified = false;
  bool loaded_pixels_match_source = true;
  bool rom_reserved = false;
  bool rom_flagged = false;
  bool is_4bpp_preview = false;
  std::optional<uint8_t> active_world;
  std::string sheet_label;
};

// Compact, non-overlapping card chrome metadata rendered outside the 128x32
// thumbnail pixels (header strip above art + footer strip below art).
struct SheetCardPresentation {
  std::string id_text;
  std::string bpp_text;
  std::string source_badge;
  SheetCardBadgeTone source_tone = SheetCardBadgeTone::kNeutral;
  std::string state_badge;
  SheetCardBadgeTone state_tone = SheetCardBadgeTone::kNeutral;
  std::string role_badge;
  std::string footer_label;
  std::string world_tag;
  std::string provenance_summary;
};

const char* SheetSourceFormatBadge(SheetSourceFormat format);
const char* SheetSourceFormatLabel(SheetSourceFormat format);
const char* SheetRomSyncLabel(SheetRomSyncState state);

std::string FormatWorldListCompact(const std::vector<uint8_t>& worlds);

// Resolves world-aware source origin for `sheet_id` using already-loaded
// GameData::gfx_sheet_source and optional cached spec metadata (no disk I/O).
SheetSourceOrigin ResolveSheetSourceOrigin(
    uint16_t sheet_id, const zelda3::GameData* game_data,
    std::optional<uint8_t> active_world = std::nullopt,
    const SheetSourceSpecMetadataIndex* spec_index = nullptr);

// Encodes 4096-byte 8bpp indexed pixels to 3bpp SNES planar data and returns
// the first 12 lowercase hex chars of its SHA-1, matching
// zelda3::GfxSheetInventoryEntry::sha1.
std::string ComputeSheet3bppSha1Short(absl::Span<const uint8_t> pixels);

// Compares a source-backed sheet's 3bpp SHA-1 against the ROM inventory entry.
SheetRomSyncState EvaluateSheetRomSyncState(
    const SheetSourceOrigin& origin, std::string_view source_sha1_short,
    const zelda3::GfxSheetInventoryEntry* rom_entry);

// Returns true when `displayed_pixels` match the active source sheet's loaded
// pixels (or when the sheet is not source-backed in the active plane).
bool LoadedPixelsMatchSource(const SheetSourceOrigin& origin,
                             absl::Span<const uint8_t> displayed_pixels);

// Builds compact card header/footer/provenance strings and badge tones.
SheetCardPresentation BuildSheetCardPresentation(
    const SheetCardPresentationInput& input);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_SHEET_BROWSER_SOURCE_PRESENTATION_H_
