#ifndef YAZE_CORE_COMPILED_BUILD_RECEIPT_H_
#define YAZE_CORE_COMPILED_BUILD_RECEIPT_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "nlohmann/json_fwd.hpp"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::core {

// Outcome rule for Oracle's build receipt (Scripts/Build/build_receipt.py,
// schema 1): completed, exit 0 and no required gaps. A missing member throws
// nlohmann::json::exception like every other receipt field read.
bool IsSuccessfulBuildReceipt(const nlohmann::json& build);

enum class BuildReceiptRoot { kProjectCode, kProjectOrPublishedSnapshot };

struct CompiledBuildIdentity {
  std::string receipt_path;
  std::string receipt_sha256;
  std::string state;
  std::string base_rom_path;
  std::string base_rom_sha256;
  // Where verified output bytes are on disk; for a project receipt, empty when
  // only the loaded ROM holds them.
  std::string output_rom_path;
  std::string output_rom_sha256;
  uint64_t output_rom_size = 0;
  // Empty when the receipt records no output manifest.
  std::string manifest_path;
  std::string manifest_sha256;
  // A published Dev Build links the saved project to a retained compiler
  // snapshot. Export destinations must not alias those verification inputs.
  std::string native_save_sha256;
  std::vector<std::string> publication_inputs;
};

struct CompiledPlacementSymbols {
  uint32_t directory, find, draw;
  std::string path, sha256;
};

absl::StatusOr<CompiledPlacementSymbols> ReadCompiledPlacementSymbols(
    const CompiledBuildIdentity& build);

// Authenticates a receipt against an opened authoring project without writing
// anything. The receipt root must be the project code folder by default.
// kProjectOrPublishedSnapshot also accepts an isolated Dev Build in this
// bundle when the retained and published Build and native Save receipts match,
// the Save binds this descriptor and ROM, and the published output still
// matches its compiler snapshot. ROMs are bound by
// SHA-256 and byte count, not by where the build wrote them: the project ROM
// must hold the recorded base bytes (and still satisfy expected_hash), and the
// recorded output bytes must be held by `loaded_rom` when given, else by the
// project build target or, when no target file exists, the recorded output
// path. A cartridge copied or moved after the Build is therefore accepted;
// different bytes are refused, and so is a receipt whose build target now
// holds other bytes (superseded by a later Build).
// Any recorded manifest is re-hashed at its recorded path. The source tree is
// not re-hashed, and the descriptor is bound only through its code folder and
// base ROM. Returns Unimplemented without JSON support.
absl::StatusOr<CompiledBuildIdentity> VerifyProjectBuildReceipt(
    const project::YazeProject& project,
    const std::filesystem::path& receipt_path,
    const uint8_t* loaded_rom = nullptr, size_t loaded_size = 0,
    BuildReceiptRoot root_policy = BuildReceiptRoot::kProjectCode);

// Binds a detached authoring image and the selected manifest to a completed
// build for read-only access to its object catalog.
absl::StatusOr<CompiledBuildIdentity> VerifyCatalogBuildReceipt(
    const std::filesystem::path& receipt_path, const uint8_t* base, size_t size,
    const std::filesystem::path& manifest_path);

// Requires loaded ROM bytes to be exactly the verified output.
absl::Status CheckCompiledBuildBytes(const CompiledBuildIdentity& build,
                                     const uint8_t* data, size_t size);

}  // namespace yaze::core

#endif  // YAZE_CORE_COMPILED_BUILD_RECEIPT_H_
