#ifndef YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_SCRATCH_STORAGE_H_
#define YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_SCRATCH_STORAGE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/graphics/graphics_scratch_asset.h"

namespace yaze::editor::graphics_scratch_storage {

struct LibrarySnapshot {
  GraphicsScratchLibrary library;
  // Missing is distinct from an unreadable or malformed existing library.
  std::optional<std::string> bytes;
};

absl::StatusOr<LibrarySnapshot> LoadLibrary(const std::string& path);
// Locks, compares the complete last-read bytes, and publishes atomically.
// Returns the exact serialized bytes only after a successful disk write.
absl::StatusOr<std::string> SaveLibrary(
    const std::string& path, const GraphicsScratchLibrary& library,
    const std::optional<std::string>& expected_bytes);

absl::StatusOr<GraphicsScratchAsset> ImportBin(const std::string& path, int bpp,
                                               size_t offset,
                                               const std::string& name,
                                               bool allow_short_page = false);

struct BinExportResult {
  bool same_source = false;
  std::vector<uint8_t> published_chunk;
};

struct StagedBinPublication {
  std::filesystem::path target_path;
  bool same_source = false;
  bool existed_before = false;
  size_t source_offset = 0;
  std::string prior_bin_bytes;
  std::string staged_bin_bytes;
  std::vector<uint8_t> published_chunk;
};

// Validates, locks, CAS-checks any same-source chunk, preserves neighboring
// bytes/pages, and atomically writes the staged BIN update while keeping the
// full pre-stage container bytes in `prior_bin_bytes` for rollback.
absl::StatusOr<StagedBinPublication> StageCustomBinUpdate(
    const GraphicsScratchAsset& asset, const std::string& path,
    const std::string& library_path,
    const std::function<absl::Status(const std::string&)>& validator = {});

// Atomically restores the target BIN to its pre-stage contents (or removes it
// if it did not exist before staging).
absl::Status RollbackStagedBinUpdate(const StagedBinPublication& staged);

// Reads back and verifies `[offset, offset + size)` from a BIN container.
absl::StatusOr<std::vector<uint8_t>> ReadVerifiedBinRange(
    const std::filesystem::path& path, size_t offset, size_t size);

// A same-source export validates and replaces the recorded chunk in its
// container. Other destinations receive a standalone chunk. The publication
// lock is released before returning, so callers may save their library next.
absl::StatusOr<BinExportResult> ExportBin(
    const GraphicsScratchAsset& asset, const std::string& path,
    const std::string& library_path,
    const std::function<absl::Status(const std::string&)>& validator = {});

// Encodes `asset` as a 128x32 indexed PNG using either `palette_override`
// (when provided) or `asset.palette`. Color index 0 is exported transparent.
absl::StatusOr<std::vector<uint8_t>> EncodeScratchPng(
    const GraphicsScratchAsset& asset,
    std::optional<std::array<uint16_t, 16>> palette_override = std::nullopt);

// Validates, locks, and atomically writes `asset` as a 128x32 indexed PNG.
absl::Status ExportPng(
    const GraphicsScratchAsset& asset, const std::string& path,
    const std::string& library_path,
    std::optional<std::array<uint16_t, 16>> palette_override = std::nullopt,
    const std::function<absl::Status(const std::string&)>& validator = {});

}  // namespace yaze::editor::graphics_scratch_storage

#endif  // YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_SCRATCH_STORAGE_H_
