#include "core/gfx_sheet_source_import.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string_view>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_tile.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "util/indexed_png.h"
#include "util/macro.h"

namespace yaze::core {
namespace {

constexpr int kSheetPixels = 128 * 32;
constexpr int kChars = 64;
constexpr int kCharBytes = 24;

std::string CharSha256(const std::vector<uint8_t>& planar, int ch) {
  return ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(planar.data()) + ch * kCharBytes,
      kCharBytes));
}

}  // namespace

absl::StatusOr<std::vector<uint8_t>> ReadGfxSheetSourceFile(
    const std::string& path) {
  ASSIGN_OR_RETURN(const auto raw, util::ReadBinaryFile(path));
  const std::string bytes(raw.begin(), raw.end());
  std::string extension = std::filesystem::path(path).extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  if (extension == ".png") {
    ASSIGN_OR_RETURN(auto decoded, GfxSheetSource::DecodePng(bytes));
    return std::move(decoded.pixels);
  }
  return GfxSheetSource::DecodeText(bytes);
}

absl::StatusOr<GfxSheetSourceImportResult> ImportGfxSheetSource(
    project::YazeProject& project, const GfxSheetSourceImportRequest& request) {
  if (request.pixels.size() != kSheetPixels ||
      std::any_of(request.pixels.begin(), request.pixels.end(),
                  [](uint8_t index) { return index > 7; })) {
    return absl::InvalidArgumentError(
        "Imported sheet must be 128x32 with indices 0..7");
  }
  if (request.allowed_chars) {
    for (int ch : *request.allowed_chars) {
      if (ch < 0 || ch >= kChars)
        return absl::InvalidArgumentError(
            absl::StrFormat("Allowed char 0x%02X is outside 0x00-0x3F", ch));
    }
  }
  if (!GfxSheetSource::Selected(project)) {
    return absl::FailedPreconditionError(
        "The project selects no graphics source spec ([graphics_sheets] "
        "source_spec / source_spec_sha1)");
  }
  ASSIGN_OR_RETURN(auto source, GfxSheetSource::Load(project));
  // CAS the descriptor against the bytes this project was opened from, as
  // the editor's Save does, so an external .yaze edit since Open refuses.
  if (project.loaded_descriptor_bytes().has_value())
    source.RebaseDescriptorBaseline(*project.loaded_descriptor_bytes());
  const auto* sheet = source.FindSheet(request.sheet, request.world);
  if (sheet == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("Sheet 0x%02X is not a project source sheet in %s",
                        request.sheet, source.spec_path()));
  }
  // Prepare edits the entry the source keeps per ID; a different world-only
  // entry would need its own plan.
  const auto by_id = source.sheets().find(request.sheet);
  if (by_id == source.sheets().end() || by_id->second.path != sheet->path) {
    return absl::UnimplementedError(absl::StrFormat(
        "Sheet 0x%02X world %d uses a world-only source (%s) that this import "
        "cannot edit; omit --world to edit %s",
        request.sheet, request.world.value_or(0), sheet->path,
        by_id == source.sheets().end() ? std::string("nothing")
                                       : by_id->second.path));
  }

  GfxSheetSourceImportResult result;
  result.sheet = request.sheet;
  result.code_folder = project.GetAbsolutePath(project.code_folder);
  result.spec_path = source.spec_path();
  result.source_path = sheet->path;
  result.source_is_png = sheet->is_png;
  result.worlds = sheet->worlds;
  result.descriptor_path = project.filepath;
  result.spec_sha1_before = source.spec_sha1();
  result.spec_sha1_after = source.spec_sha1();
  result.decoded_sha256_before = GfxSheetSource::DecodedSha256(sheet->pixels);
  result.decoded_sha256_after = GfxSheetSource::DecodedSha256(request.pixels);

  if (request.expect_spec_sha1 &&
      *request.expect_spec_sha1 != result.spec_sha1_before) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Spec SHA1 changed since the preview (expected %s, now %s); nothing "
        "written",
        *request.expect_spec_sha1, result.spec_sha1_before));
  }
  if (request.expect_decoded_sha256 &&
      *request.expect_decoded_sha256 != result.decoded_sha256_before) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Sheet 0x%02X decoded SHA256 changed since the preview (expected %s, "
        "now %s); nothing written",
        request.sheet, *request.expect_decoded_sha256,
        result.decoded_sha256_before));
  }

  const auto before_planar = gfx::IndexedToSnesSheet(sheet->pixels, 3);
  const auto after_planar = gfx::IndexedToSnesSheet(request.pixels, 3);
  for (int ch = 0; ch < kChars; ++ch) {
    const bool same = std::equal(before_planar.begin() + ch * kCharBytes,
                                 before_planar.begin() + (ch + 1) * kCharBytes,
                                 after_planar.begin() + ch * kCharBytes);
    if (same)
      continue;
    result.changes.push_back(
        {ch, CharSha256(before_planar, ch), CharSha256(after_planar, ch)});
    if (request.allowed_chars && !request.allowed_chars->contains(ch))
      result.refused_chars.push_back(ch);
  }
  if (result.changes.empty() || !result.refused_chars.empty())
    return result;

  // Prepare runs the binding, on-disk CAS, reserved sheet/block and hash
  // checks the editor's Save runs; a dry run reports the same refusals.
  ASSIGN_OR_RETURN(auto plan,
                   source.Prepare(project, {{request.sheet, request.pixels}}));
  result.spec_sha1_after = plan.sha1;
  for (const auto& update : plan.updates) {
    if (!update.before || *update.before != update.after)
      result.changed_files.push_back(update.target.string());
  }
  if (!request.write)
    return result;

  if (project.rom_metadata.write_policy == project::RomWritePolicy::kReadOnly)
    return absl::PermissionDeniedError(
        "The project's read-only policy refuses graphics source writes");
  auto candidate = project;
  candidate.graphics_sheets.source_spec_sha1 = plan.sha1;
  const auto expected_pixels = request.pixels;
  const uint16_t id = request.sheet;
  ASSIGN_OR_RETURN(
      auto saved,
      candidate.SaveWithSourceArtifacts(
          plan.updates,
          [&candidate, &expected_pixels, id]() -> absl::Status {
            ASSIGN_OR_RETURN(auto reloaded, GfxSheetSource::Load(candidate));
            const auto it = reloaded.sheets().find(id);
            if (it == reloaded.sheets().end() ||
                it->second.pixels != expected_pixels)
              return absl::DataLossError(
                  "Graphics source readback does not match the import");
            return absl::OkStatus();
          },
          plan.descriptor));
  (void)saved;
  project = std::move(candidate);
  result.changed_files.push_back(project.filepath);
  result.written = true;
  return result;
}

}  // namespace yaze::core
