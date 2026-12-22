#include "cli/handlers/rom/proposal_preview_commands.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "cli/handlers/rom/private_rom_preview.h"
#include "cli/service/resources/review_file.h"
#include "core/project.h"
#include "core/proposal_queue.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/private_rom_diff.h"
#include "util/macro.h"

namespace yaze::cli::handlers {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::ordered_json;

// The pictures always show the recorded pair. This says whether the project's
// ROM is still the one the proposal started from.
json DescribeLiveRom(const std::string& path,
                     const core::ProposalQueueEntry& entry) {
  json out = {{"path", path}};
  std::error_code ec;
  if (path.empty() || !fs::is_regular_file(path, ec)) {
    out["status"] = "missing";
    out["detail"] = "The project ROM was not found, so it was not compared.";
    return out;
  }
  const auto hash = core::ComputeSourceArtifactFileSha256(path);
  if (!hash.ok()) {
    out["status"] = "unreadable";
    out["detail"] = std::string(hash.status().message());
    return out;
  }
  out["sha256"] = *hash;
  if (*hash == entry.baseline_sha256) {
    out["status"] = "same_as_baseline";
    out["detail"] = "The project ROM is still the proposal's baseline.";
  } else if (*hash == entry.candidate_sha256) {
    out["status"] = "same_as_private";
    out["detail"] = "The project ROM already matches the private ROM.";
  } else {
    out["status"] = "changed_since_baseline";
    out["detail"] =
        "The project ROM has changed since the proposal's baseline. The "
        "\"before\" pictures show the baseline, not the project ROM.";
  }
  return out;
}

// Resolves symlinks in the part of the path that exists.
fs::path Resolved(const fs::path& path) {
  std::error_code ec;
  const auto absolute = fs::absolute(path, ec);
  const auto resolved = fs::weakly_canonical(ec ? path : absolute, ec);
  return (ec ? absolute : resolved).lexically_normal();
}

bool IsInside(const fs::path& path, const fs::path& directory) {
  for (auto part = path; !part.empty(); part = part.parent_path()) {
    if (part == directory)
      return true;
    if (part == part.parent_path())
      break;
  }
  return false;
}

absl::Status CheckOutputDirectory(const fs::path& out, const fs::path& queue) {
  if (IsInside(Resolved(out), Resolved(queue))) {
    return absl::InvalidArgumentError(
        "--out is inside the proposal queue folder. Choose another folder: " +
        out.string());
  }
  std::error_code ec;
  if (!fs::exists(out, ec))
    return absl::OkStatus();
  if (!fs::is_directory(out, ec) || !fs::is_empty(out, ec) || ec) {
    return absl::FailedPreconditionError(
        "--out must be a new or empty folder: " + out.string());
  }
  return absl::OkStatus();
}
}  // namespace

resources::CommandHandler::Descriptor ProposalPreviewCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Proposal Preview";
  desc.summary =
      "Write a before/after picture of every overworld area that a queued "
      "private ROM changes, plus a preview.json list. Never opens yaze and "
      "never changes the queue, the project or a ROM.";
  desc.entries = {
      {"--project", "Project that holds the queue and render settings", ""},
      {"--id", "Queued proposal id, as listed by proposal-list --queue", ""},
      {"--out", "New or empty folder for the pictures", ""},
      {"--kind", "Proposal kind, needed only when two kinds share the id", ""},
      {"--proposals-dir", "Read the queue from this folder instead", ""},
  };
  return desc;
}

absl::Status ProposalPreviewCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return parser.RequireArgs({"project", "id", "out"});
}

absl::Status ProposalPreviewCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  project::YazeProject project;
  RETURN_IF_ERROR(project.Open(*parser.GetString("project")));
  const auto override_dir = parser.GetString("proposals-dir").value_or("");
  const fs::path queue_dir = override_dir.empty()
                                 ? core::ProposalQueueDirectory(project)
                                 : fs::path(override_dir);
  const fs::path out = *parser.GetString("out");
  RETURN_IF_ERROR(CheckOutputDirectory(out, queue_dir));

  ASSIGN_OR_RETURN(const auto queue, core::LoadProposalQueue(queue_dir));
  ASSIGN_OR_RETURN(
      const auto entry,
      core::FindQueuedProposal(queue, *parser.GetString("id"),
                               parser.GetString("kind").value_or("")));
  if (entry.kind != "private_rom") {
    return absl::UnimplementedError(absl::StrFormat(
        "%s is a %s proposal. proposal-preview draws private_rom proposals; "
        "use proposal-open --id %s for this one.",
        entry.id, entry.kind, entry.id));
  }
  RETURN_IF_ERROR(CheckPrivateRomFiles(entry));
  // Reads both files again and checks the bytes that are actually drawn.
  ASSIGN_OR_RETURN(
      const auto pair,
      rom::LoadPrivateRomDiff(entry.baseline_rom_path, entry.baseline_sha256,
                              entry.candidate_rom_path, entry.candidate_sha256,
                              /*current=*/{0}, /*current_header=*/{}));
  ASSIGN_OR_RETURN(auto preview, PrivateRomPreview::Create(
                                     pair.baseline, pair.candidate, &project));

  std::error_code ec;
  fs::create_directories(out, ec);
  if (ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Cannot create %s: %s", out.string(), ec.message()));
  }
  json maps = json::array();
  json pictures = json::array();
  for (const auto& area : preview->areas()) {
    ASSIGN_OR_RETURN(const auto picture, preview->Render(area));
    ASSIGN_OR_RETURN(const auto png, ComposeBeforeAfterPng(area, picture));
    const auto name = absl::StrFormat("map-%02X.png", area.parent);
    RETURN_IF_ERROR(resources::WriteNewReviewFile(
        out / name, std::span<const uint8_t>(png)));
    json ids = json::array();
    for (const auto& map : area.maps) {
      const auto id = absl::StrFormat("0x%02X", map.diff.map_id);
      ids.push_back(id);
      maps.push_back({{"map", id},
                      {"picture", name},
                      {"categories", map.Categories()},
                      {"summary", map.Summary()},
                      {"changes", map.Sentences()}});
    }
    pictures.push_back({{"file", name},
                        {"area", absl::StrFormat("0x%02X", area.parent)},
                        {"maps", ids},
                        {"warnings", picture.warnings}});
  }

  const json live =
      DescribeLiveRom(project.GetAbsolutePath(project.rom_filename), entry);
  json report = {
      {"schema", "yaze.private-rom-pictures.v1"},
      {"id", entry.id},
      {"kind", entry.kind},
      {"title", entry.title},
      {"state", std::string(core::ProposalQueueStateName(entry.state))},
      {"baseline",
       {{"path", entry.baseline_rom_path}, {"sha256", entry.baseline_sha256}}},
      {"private",
       {{"path", entry.candidate_rom_path},
        {"sha256", entry.candidate_sha256}}},
      {"live_rom", live},
      {"compared_maps", preview->compared_maps()},
      {"changed_byte_ranges", pair.ranges.size()},
      {"maps", maps},
      {"pictures", pictures},
      {"not_compared", preview->not_compared()},
  };
  if (const auto reason = preview->EmptyReason(); !reason.empty())
    report["note"] = reason;
  const std::string text = report.dump(2) + "\n";
  RETURN_IF_ERROR(resources::WriteNewReviewFile(
      out / "preview.json",
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()),
                               text.size())));

  formatter.AddField("out", Resolved(out).string());
  for (const auto& [key, value] : report.items()) {
    if (value.is_string())
      formatter.AddField(key, value.get<std::string>());
    else
      formatter.AddRawJsonField(key, value.dump());
  }
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
