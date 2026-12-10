#ifndef YAZE_CORE_GFX_SHEET_SOURCE_H_
#define YAZE_CORE_GFX_SHEET_SOURCE_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "core/source_artifact_publisher.h"

namespace yaze::project {
struct YazeProject;
}
namespace yaze::core {

// Current authoring source, independent of a compiled ROM's pointer provenance.
// The owning session's GraphicsSheetStore holds draft pixels and Undo history.
class GfxSheetSource {
 public:
  struct Sheet {
    std::string path;
    std::string bytes;
    std::vector<uint8_t> pixels;
    // The !ENABLE_* define that selected this entry; empty when unflagged.
    std::string flag;
    // Optional authenticated 64-byte Tile8 collision attributes for this
    // dedicated global source sheet. Absent preserves legacy global-table
    // behavior for that sheet.
    std::optional<std::vector<uint8_t>> collision_attributes;
    // True for expanded global_sheet entries ($DF..$FE); false for legacy
    // sprite_sheet overrides ($0C..$66 -> global ID $7F..$D9).
    bool is_global = true;
    // True when the backing file is an indexed 128x32 3bpp PNG instead of text.
    bool is_png = false;
    // Preserved PLTE+tRNS palette entries from the source PNG.
    std::vector<std::array<uint8_t, 4>> png_palette;
    // Optional per-world window assignments ([0..3]) for global_sheet rows.
    std::vector<uint8_t> worlds;
  };
  struct DecodedPngSheet {
    std::vector<uint8_t> pixels;
    std::vector<std::array<uint8_t, 4>> palette;
  };
  struct Plan {
    std::string descriptor;
    std::string spec;
    std::string sha1;
    std::vector<SourceArtifactUpdate> updates;
    std::map<uint16_t, Sheet> sheets;
    std::map<std::pair<uint8_t, uint16_t>, Sheet> world_sheets;
  };
  struct SpecSha1MismatchInfo {
    std::string spec_path;
    std::string recorded_sha1;
    std::string on_disk_sha1;
    bool spec_valid = false;
    std::string validation_error;
  };
  static bool Selected(const project::YazeProject& project);
  static absl::StatusOr<GfxSheetSource> Load(
      const project::YazeProject& project);
  static std::optional<SpecSha1MismatchInfo> InspectSpecSha1Mismatch(
      const project::YazeProject& project);
  // Test-only: install already-validated sheet rows without a project spec.
  static GfxSheetSource WithSheetsForTest(std::map<uint16_t, Sheet> sheets);
  static absl::StatusOr<std::vector<uint8_t>> DecodeText(
      const std::string& text);
  static std::string EncodeText(const std::vector<uint8_t>& pixels);
  static absl::StatusOr<DecodedPngSheet> DecodePng(const std::string& bytes);
  static absl::StatusOr<std::string> EncodePng(
      const std::vector<uint8_t>& pixels,
      const std::vector<std::array<uint8_t, 4>>& palette);
  static std::string SpecSha1(const std::string& bytes);
  static std::string DecodedSha256(const std::vector<uint8_t>& pixels);

  const std::map<uint16_t, Sheet>& sheets() const { return sheets_; }
  const std::map<std::pair<uint8_t, uint16_t>, Sheet>& world_sheets() const {
    return world_sheets_;
  }
  // Active `window_worlds` assignments: the per-world window an overworld map
  // ($00-$BF) or dungeon room reads, 0-4 (lw, dw, special, dungeon, minish).
  // The built ROM's OOSG v2 world-select block carries the same table.
  const std::map<int, uint8_t>& window_map_worlds() const {
    return window_map_worlds_;
  }
  const std::map<int, uint8_t>& window_room_worlds() const {
    return window_room_worlds_;
  }
  const Sheet* FindSheet(uint16_t id,
                         std::optional<uint8_t> world = std::nullopt) const;
  const std::map<std::string, std::string>& inputs() const { return inputs_; }
  const std::string& spec_path() const { return spec_path_; }
  const std::string& spec_sha1() const { return spec_sha1_; }
  absl::Status CheckBinding(const project::YazeProject& project) const;
  absl::Status CheckDisk() const;
  // Refresh after the source compiler atomically publishes a global sheet.
  // Advance only the project and source named by its before/after SHA1 receipt.
  absl::Status AcceptPublishedSpec(project::YazeProject& project,
                                   const std::string& output);
  absl::StatusOr<Plan> Prepare(
      const project::YazeProject& project,
      const std::map<uint16_t, std::vector<uint8_t>>& pixels,
      const std::map<std::pair<uint8_t, uint16_t>, std::vector<uint8_t>>&
          world_pixels = {}) const;
  void Commit(Plan plan, std::string descriptor);
  void RebaseDescriptorBaseline(std::string descriptor) {
    descriptor_ = std::move(descriptor);
  }

 private:
  std::map<std::string, std::string> inputs_;
  // Every define file read to select flagged entries, nullopt when absent at
  // load; checked, never published.
  std::map<std::string, std::optional<std::string>> defines_;
  std::string descriptor_;
  std::string root_;
  std::string spec_path_;
  std::string spec_;
  std::string spec_sha1_;
  // Bind the other canonical spec too. Standard requires D4 only when it
  // exists; D4 always requires standard. Absence is part of the binding.
  std::string alternate_spec_path_;
  std::optional<std::string> alternate_spec_;
  std::map<uint16_t, Sheet> sheets_;
  std::map<std::pair<uint8_t, uint16_t>, Sheet> world_sheets_;
  std::map<int, uint8_t> window_map_worlds_;
  std::map<int, uint8_t> window_room_worlds_;
};
}  // namespace yaze::core
#endif
