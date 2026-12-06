#include "app/editor/graphics/graphics_scratch_storage.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "util/indexed_png.h"
#include "util/macro.h"

namespace yaze::editor::graphics_scratch_storage {
namespace {

constexpr uint64_t kMaxBinContainerBytes = 64 * 1024 * 1024;

absl::StatusOr<std::filesystem::path> ResolveExportPath(
    const std::string& path, const char* empty_message) {
  if (path.empty() || path.find('\0') != std::string::npos)
    return absl::InvalidArgumentError(empty_message);
  std::error_code ec;
  const auto absolute = std::filesystem::absolute(path, ec);
  if (ec)
    return absl::InvalidArgumentError("Cannot resolve export path: " +
                                      ec.message());
  auto resolved = std::filesystem::weakly_canonical(absolute, ec);
  if (ec)
    return absl::InvalidArgumentError("Cannot resolve export path: " +
                                      ec.message());
  return resolved;
}

absl::StatusOr<std::filesystem::path> ResolveBinPath(const std::string& path) {
  return ResolveExportPath(path, "Select a BIN path");
}

bool PathsAlias(const std::filesystem::path& a,
                const std::filesystem::path& b) {
  std::error_code ec;
  if (std::filesystem::equivalent(a, b, ec) && !ec)
    return true;
  ec.clear();
  const auto first = std::filesystem::weakly_canonical(a, ec);
  if (ec)
    return false;
  const auto second = std::filesystem::weakly_canonical(b, ec);
  return !ec && first == second;
}

absl::StatusOr<std::optional<std::string>> ReadBinContainer(
    const std::filesystem::path& path) {
  std::error_code ec;
  const bool exists = std::filesystem::exists(path, ec);
  if (ec)
    return absl::PermissionDeniedError("Cannot inspect BIN destination: " +
                                       ec.message());
  if (!exists)
    return std::optional<std::string>{};
  if (!std::filesystem::is_regular_file(path, ec) || ec)
    return absl::FailedPreconditionError(
        "BIN destination is not a regular file");
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input)
    return absl::PermissionDeniedError("Cannot read BIN destination");
  const auto end = input.tellg();
  if (end < 0 || static_cast<uint64_t>(end) > kMaxBinContainerBytes)
    return absl::ResourceExhaustedError(
        "BIN container exceeds the 64 MiB export limit");
  std::string bytes(static_cast<size_t>(end), '\0');
  input.seekg(0);
  if ((!bytes.empty() && !input.read(bytes.data(), bytes.size())) ||
      input.peek() != std::char_traits<char>::eof())
    return absl::DataLossError("BIN destination changed while being read");
  return std::optional<std::string>(std::move(bytes));
}

absl::StatusOr<std::string> ReadLibrary(const std::string& path) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec)
    return absl::InternalError("Cannot inspect graphics scratch library: " +
                               ec.message());
  if (size > 4 * 1024 * 1024)
    return absl::ResourceExhaustedError(
        "Graphics scratch library exceeds 4 MiB");
  std::ifstream file(path, std::ios::binary);
  if (!file)
    return absl::InternalError("Cannot read graphics scratch library");
  std::string bytes((std::istreambuf_iterator<char>(file)), {});
  if (file.bad())
    return absl::DataLossError(
        "Cannot finish reading graphics scratch library");
  return bytes;
}

}  // namespace

absl::StatusOr<LibrarySnapshot> LoadLibrary(const std::string& path) {
  std::error_code ec;
  const bool exists = std::filesystem::exists(path, ec);
  if (ec)
    return absl::InternalError("Cannot inspect graphics scratch path: " +
                               ec.message());
  LibrarySnapshot result;
  if (exists) {
    ASSIGN_OR_RETURN(auto bytes, ReadLibrary(path));
    ASSIGN_OR_RETURN(result.library, GraphicsScratchLibrary::Parse(bytes));
    result.bytes = std::move(bytes);
  }
  return result;
}

absl::StatusOr<std::string> SaveLibrary(
    const std::string& path, const GraphicsScratchLibrary& library,
    const std::optional<std::string>& expected_bytes) {
#ifndef __EMSCRIPTEN__
  ASSIGN_OR_RETURN(auto lock, core::AcquireSourceArtifactPublicationLock(
                                  {std::filesystem::path(path)}));
#endif
  std::error_code ec;
  const bool exists = std::filesystem::exists(path, ec);
  if (ec || exists != expected_bytes.has_value())
    return absl::FailedPreconditionError(
        "Graphics scratch library changed outside this editor; export pending "
        "assets before reloading");
  if (exists) {
    ASSIGN_OR_RETURN(const auto bytes, ReadLibrary(path));
    if (bytes != *expected_bytes)
      return absl::FailedPreconditionError(
          "Graphics scratch library changed outside this editor; export "
          "pending assets before reloading");
  }
  const auto bytes = library.Serialize();
#ifndef __EMSCRIPTEN__
  RETURN_IF_ERROR(project::WriteProjectFileAtomically(path, bytes, exists));
#else
  return absl::UnimplementedError(
      "Scratch library persistence requires the desktop editor");
#endif
  return bytes;
}

absl::StatusOr<GraphicsScratchAsset> ImportBin(const std::string& path, int bpp,
                                               size_t offset,
                                               const std::string& name,
                                               bool allow_short_page) {
  if (bpp < 2 || bpp > 4)
    return absl::InvalidArgumentError("Select 2, 3 or 4 bpp");
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input)
    return absl::NotFoundError("Cannot open BIN file");
  const auto size = input.tellg();
  const size_t page_bytes = 64 * 8 * bpp;
  if (size < 0 || offset >= static_cast<uint64_t>(size))
    return absl::OutOfRangeError("BIN page starts outside the source file");
  const auto remaining = static_cast<uint64_t>(size) - offset;
  if (allow_short_page &&
      (offset % page_bytes != 0 || remaining % (8 * bpp) != 0))
    return absl::InvalidArgumentError(
        "Raw source must contain complete tiles and start on a page boundary");
  const size_t count = std::min<uint64_t>(remaining, page_bytes);
  if (!allow_short_page && count != page_bytes)
    return absl::OutOfRangeError(
        "BIN range does not contain 64 complete tiles");
  input.seekg(offset);
  std::vector<uint8_t> bytes(count);
  if (!input.read(reinterpret_cast<char*>(bytes.data()), count))
    return absl::DataLossError("Cannot finish reading BIN tiles");
  ASSIGN_OR_RETURN(const auto resolved, ResolveBinPath(path));
  ASSIGN_OR_RETURN(auto asset, DecodeScratchBin(bytes, bpp, name,
                                                resolved.string(), offset));
  asset.source = path + " @ " + std::to_string(offset);
  return asset;
}

absl::StatusOr<StagedBinPublication> StageCustomBinUpdate(
    const GraphicsScratchAsset& asset, const std::string& path,
    const std::string& library_path,
    const std::function<absl::Status(const std::string&)>& validator) {
  ASSIGN_OR_RETURN(const auto encoded, EncodeScratchBin(asset));
  ASSIGN_OR_RETURN(const auto target, ResolveBinPath(path));
  if (PathsAlias(target, library_path))
    return absl::FailedPreconditionError(
        "BIN export cannot replace the scratch library");
  if (validator)
    RETURN_IF_ERROR(validator(target.string()));
#ifndef __EMSCRIPTEN__
  ASSIGN_OR_RETURN(auto lock, core::AcquireSourceArtifactPublicationLock(
                                  {target}, {"graphics BIN", "exported BIN"}));
  ASSIGN_OR_RETURN(const auto before, ReadBinContainer(target));
  const bool same_source =
      !asset.source_path.empty() && PathsAlias(target, asset.source_path);
  if (same_source) {
    ASSIGN_OR_RETURN(const auto original_path,
                     ResolveBinPath(asset.source_path));
    if (target != original_path)
      return absl::FailedPreconditionError(
          "BIN destination is a hard-link alias of the source; select the "
          "original BIN path");
  }
  std::string after(reinterpret_cast<const char*>(encoded.data()),
                    encoded.size());
  if (same_source) {
    if (!before || asset.source_offset > before->size() ||
        encoded.size() > before->size() - asset.source_offset)
      return absl::FailedPreconditionError(
          "Original BIN source range is missing or truncated; asset retained");
    const std::string original(
        reinterpret_cast<const char*>(asset.original_chunk.data()),
        asset.original_chunk.size());
    if (before->compare(asset.source_offset, original.size(), original) != 0)
      return absl::AbortedError(
          "BIN source chunk changed since import/export; reimport to review "
          "it");
    after = *before;
    after.replace(asset.source_offset, encoded.size(),
                  reinterpret_cast<const char*>(encoded.data()),
                  encoded.size());
  } else if (before && before->size() != encoded.size()) {
    return absl::FailedPreconditionError(
        "Standalone BIN export cannot replace a differently sized file; choose "
        "a new BIN path");
  }
  if (before) {
    RETURN_IF_ERROR(core::PublishSourceArtifacts(
        *lock, {{target, before, after}},
        core::ComputeSourceArtifactSha256(*before)));
  } else {
    RETURN_IF_ERROR(
        project::WriteProjectFileAtomically(target.string(), after, false));
  }
  StagedBinPublication staged;
  staged.target_path = target;
  staged.same_source = same_source;
  staged.existed_before = before.has_value();
  staged.source_offset = same_source ? asset.source_offset : 0;
  if (before.has_value())
    staged.prior_bin_bytes = *before;
  staged.staged_bin_bytes = std::move(after);
  staged.published_chunk = encoded;
  return staged;
#else
  return absl::UnimplementedError("BIN export requires the desktop editor");
#endif
}

absl::Status RollbackStagedBinUpdate(const StagedBinPublication& staged) {
#ifndef __EMSCRIPTEN__
  if (staged.target_path.empty())
    return absl::InvalidArgumentError("Staged BIN target path is empty");
  ASSIGN_OR_RETURN(auto lock, core::AcquireSourceArtifactPublicationLock(
                                  {staged.target_path},
                                  {"graphics BIN rollback", "staged BIN"}));
  ASSIGN_OR_RETURN(const auto current, ReadBinContainer(staged.target_path));
  if (!staged.existed_before) {
    if (!current.has_value())
      return absl::OkStatus();
    std::error_code ec;
    if (!std::filesystem::remove(staged.target_path, ec) || ec)
      return absl::InternalError("Cannot remove staged BIN during rollback: " +
                                 ec.message());
    return absl::OkStatus();
  }
  if (current.has_value() && *current == staged.prior_bin_bytes)
    return absl::OkStatus();
  if (current.has_value()) {
    return core::PublishSourceArtifacts(
        *lock, {{staged.target_path, current, staged.prior_bin_bytes}},
        core::ComputeSourceArtifactSha256(*current));
  }
  return project::WriteProjectFileAtomically(staged.target_path.string(),
                                             staged.prior_bin_bytes, false);
#else
  (void)staged;
  return absl::UnimplementedError("BIN rollback requires the desktop editor");
#endif
}

absl::StatusOr<std::vector<uint8_t>> ReadVerifiedBinRange(
    const std::filesystem::path& path, size_t offset, size_t size) {
  ASSIGN_OR_RETURN(const auto bytes, ReadBinContainer(path));
  if (!bytes.has_value())
    return absl::NotFoundError("Synced BIN file is missing from disk: " +
                               path.string());
  if (offset > bytes->size() || size > bytes->size() - offset)
    return absl::DataLossError(
        "Synced BIN file was truncated before baseline commit: " +
        path.string());
  const auto* ptr = reinterpret_cast<const uint8_t*>(bytes->data() + offset);
  return std::vector<uint8_t>(ptr, ptr + size);
}

absl::StatusOr<BinExportResult> ExportBin(
    const GraphicsScratchAsset& asset, const std::string& path,
    const std::string& library_path,
    const std::function<absl::Status(const std::string&)>& validator) {
  ASSIGN_OR_RETURN(auto staged,
                   StageCustomBinUpdate(asset, path, library_path, validator));
  return BinExportResult{staged.same_source, std::move(staged.published_chunk)};
}

absl::StatusOr<std::vector<uint8_t>> EncodeScratchPng(
    const GraphicsScratchAsset& asset,
    std::optional<std::array<uint16_t, 16>> palette_override) {
  RETURN_IF_ERROR(asset.Validate());
  const auto& source_palette =
      palette_override ? *palette_override : asset.palette;
  const size_t color_count = static_cast<size_t>(1) << asset.bpp;
  std::vector<std::array<uint8_t, 4>> rgba_palette;
  rgba_palette.reserve(color_count);
  for (size_t i = 0; i < color_count; ++i) {
    const uint16_t c = source_palette[i] & 0x7FFF;
    rgba_palette.push_back({
        static_cast<uint8_t>((c & 31) * 255 / 31),
        static_cast<uint8_t>(((c >> 5) & 31) * 255 / 31),
        static_cast<uint8_t>(((c >> 10) & 31) * 255 / 31),
        static_cast<uint8_t>(i == 0 ? 0 : 255),
    });
  }
  return util::EncodeIndexedPng(128, 32, asset.pixels, rgba_palette);
}

absl::Status ExportPng(
    const GraphicsScratchAsset& asset, const std::string& path,
    const std::string& library_path,
    std::optional<std::array<uint16_t, 16>> palette_override,
    const std::function<absl::Status(const std::string&)>& validator) {
  ASSIGN_OR_RETURN(const auto png_bytes,
                   EncodeScratchPng(asset, std::move(palette_override)));
  ASSIGN_OR_RETURN(const auto target,
                   ResolveExportPath(path, "Select a PNG path"));
  if (!library_path.empty() && PathsAlias(target, library_path)) {
    return absl::FailedPreconditionError(
        "PNG export cannot replace the scratch library");
  }
  if (validator) {
    RETURN_IF_ERROR(validator(target.string()));
  }
#ifndef __EMSCRIPTEN__
  ASSIGN_OR_RETURN(auto lock, core::AcquireSourceArtifactPublicationLock(
                                  {target}, {"graphics PNG", "exported PNG"}));
  std::error_code ec;
  const bool exists = std::filesystem::exists(target, ec);
  if (ec) {
    return absl::PermissionDeniedError("Cannot inspect PNG destination: " +
                                       ec.message());
  }
  if (exists && !std::filesystem::is_regular_file(target, ec)) {
    return absl::FailedPreconditionError(
        "PNG destination is not a regular file");
  }
  std::string payload(reinterpret_cast<const char*>(png_bytes.data()),
                      png_bytes.size());
  return project::WriteProjectFileAtomically(target.string(), payload, exists);
#else
  (void)png_bytes;
  return absl::UnimplementedError("PNG export requires the desktop editor");
#endif
}

}  // namespace yaze::editor::graphics_scratch_storage
