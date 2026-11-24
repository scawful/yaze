#include "core/proposal_queue.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <system_error>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "app/editor/dungeon/dungeon_proposal_overlay.h"
#include "app/editor/overworld/live_proposal.h"
#include "core/actor_proposal.h"
#include "core/project.h"
#include "core/proposal_merge_decision.h"
#include "core/proposal_workspace.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"

namespace yaze::core {
namespace fs = std::filesystem;
using nlohmann::json;

const char* ProposalQueueStateName(ProposalQueueState state) {
  switch (state) {
    case ProposalQueueState::kQueued:
      return "queued";
    case ProposalQueueState::kInReview:
      return "in_review";
    case ProposalQueueState::kLater:
      return "later";
    case ProposalQueueState::kApplied:
      return "applied";
    case ProposalQueueState::kDismissed:
      return "dismissed";
  }
  return "";
}

absl::StatusOr<ProposalQueueState> ParseProposalQueueState(
    std::string_view name) {
  for (auto state : {ProposalQueueState::kQueued, ProposalQueueState::kInReview,
                     ProposalQueueState::kLater, ProposalQueueState::kApplied,
                     ProposalQueueState::kDismissed}) {
    if (name == ProposalQueueStateName(state))
      return state;
  }
  return absl::InvalidArgumentError("Unknown proposal queue state: " +
                                    std::string(name));
}

fs::path ProposalQueueDirectory(const project::YazeProject& project) {
  if (project.filepath.empty())
    return {};
  const auto configured = project.ProposalsDirectoryPath();
  if (!configured.empty())
    return configured;
  return fs::path(project.filepath).parent_path() / ".workspace" / "proposals";
}

fs::path ProposalQueueFile(const fs::path& proposals_dir) {
  if (proposals_dir.empty())
    return {};
  return proposals_dir / "proposal-queue.json";
}

namespace {
constexpr char kQueueSchema[] = "yaze.proposal_queue.v1";
constexpr char kRomSchema[] = "yaze.private_rom_pair.v1";

// References in a project use its own directory as the anchor. For an external
// configured queue, only files under that directory move with the queue.
fs::path SourceAnchor(const fs::path& dir) {
  std::error_code ec;
  auto root = fs::weakly_canonical(dir, ec);
  if (ec || root.empty())
    return dir;
  for (auto at = root; !at.empty() && at != at.root_path();
       at = at.parent_path()) {
    if (at.filename() == ".workspace")
      return at.parent_path();
    if (at.extension() == ".yazeproj" ||
        fs::is_regular_file(at / "project.yaze", ec))
      return at;
  }
  return root;
}

std::string PortablePath(const fs::path& anchor, const std::string& absolute) {
  if (absolute.empty())
    return {};
  const fs::path path(absolute);
  auto relative = path.lexically_relative(anchor);
  if (!relative.empty() && !relative.is_absolute() && *relative.begin() != "..")
    return relative.generic_string();
  return path.generic_string();
}

absl::Status ResolveStoredPath(const fs::path& anchor, std::string& value) {
  if (value.empty())
    return absl::OkStatus();
  fs::path path(value);
  if (!path.is_absolute()) {
    if (path.has_root_name() || path.has_root_directory() ||
        std::any_of(path.begin(), path.end(),
                    [](const auto& part) { return part == ".."; })) {
      return absl::DataLossError("Invalid relative path in proposal queue");
    }
    path = anchor / path;
  }
  value = path.lexically_normal().string();
  return absl::OkStatus();
}

bool ValidId(const std::string& id) {
  return !id.empty() && id != "." && id != ".." && id.size() <= 128 &&
         id.find_first_not_of(
             "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-."
             "_") == std::string::npos;
}

absl::StatusOr<fs::path> SourcePath(const fs::path& path) {
  std::error_code ec;
  if (path.empty())
    return absl::InvalidArgumentError("Missing source path");
  auto resolved = fs::canonical(path, ec);
  if (ec)
    return absl::NotFoundError("Cannot locate " + path.string() + ": " +
                               ec.message());
  return resolved;
}

absl::StatusOr<std::string> ReadText(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return absl::FailedPreconditionError("Cannot read " + path.string());
  std::string text((std::istreambuf_iterator<char>(input)), {});
  if (input.bad())
    return absl::DataLossError("Cannot finish reading " + path.string());
  return text;
}

std::string Field(const json& obj, const char* field) {
  auto it = obj.find(field);
  return it != obj.end() && it->is_string() ? it->get<std::string>() : "";
}

std::string Target(const std::string& domain, int id) {
  return absl::StrFormat("%s $%03X", domain == "dungeon" ? "Room" : "Map", id);
}

std::string ContentRevision(const json& inputs) {
  return ComputeSourceArtifactSha256(inputs.dump());
}

void ApplyMetadata(const ProposalQueueMetadata& metadata,
                   ProposalQueueEntry& row) {
  if (!metadata.title.empty())
    row.title = metadata.title;
  if (!metadata.summary.empty())
    row.summary = metadata.summary;
  if (!metadata.author.empty())
    row.author = metadata.author;
  if (!metadata.branch.empty())
    row.branch = metadata.branch;
  if (row.title.empty())
    row.title = row.id;
}

absl::StatusOr<ProposalQueueEntry> InspectPrivateRom(
    const fs::path& baseline, const fs::path& candidate,
    const ProposalQueueMetadata& metadata, const fs::path& anchor) {
  ASSIGN_OR_RETURN(auto base, SourcePath(baseline));
  ASSIGN_OR_RETURN(auto next, SourcePath(candidate));
  ProposalQueueEntry entry;
  entry.kind = "private_rom";
  entry.schema = kRomSchema;
  entry.source_anchor = anchor;
  entry.id =
      metadata.id.empty()
          ? "rom-" + ContentRevision({PortablePath(anchor, base.string()),
                                      PortablePath(anchor, next.string())})
                         .substr(0, 24)
          : metadata.id;
  entry.baseline_rom_path = base.string();
  entry.candidate_rom_path = next.string();
  entry.packet_path = next.string();
  ASSIGN_OR_RETURN(entry.baseline_sha256,
                   ComputeSourceArtifactFileSha256(base));
  ASSIGN_OR_RETURN(entry.candidate_sha256,
                   ComputeSourceArtifactFileSha256(next));
  entry.revision_sha256 = ContentRevision(
      {PortablePath(anchor, base.string()), PortablePath(anchor, next.string()),
       entry.baseline_sha256, entry.candidate_sha256});
  entry.title = next.filename().string();
  ApplyMetadata(metadata, entry);
  return entry;
}

absl::Status InspectWorkspace(const fs::path& path,
                              const fs::path& requested_project,
                              const std::string& packet_sha,
                              ProposalQueueEntry& out) {
  ASSIGN_OR_RETURN(auto workspace, LoadProposalWorkspace(path.parent_path()));
  if (!requested_project.empty() && requested_project != workspace.project_file)
    return absl::FailedPreconditionError(
        "This project is not the packet’s bound draft");
  out.kind = "workbench";
  out.id = workspace.proposal_id;
  out.packet_path = workspace.root.string();
  out.target = Target(workspace.domain, workspace.target);
  out.summary = workspace.context_note;
  out.baseline_rom_path = (workspace.root / "baseline.rom").string();
  out.baseline_sha256 = workspace.baseline_rom_sha256;
  out.candidate_rom_path = workspace.rom_file.string();

  // The saved draft can change independently of proposal.json. Match the
  // Workbench feedback inventory (including source-only draft changes).
  json inventory = json::object();
  const auto draft = workspace.project_file.parent_path();
  try {
    for (const auto& file : fs::recursive_directory_iterator(draft)) {
      if (file.is_symlink())
        return absl::FailedPreconditionError("Draft contains a symlink");
      if (!file.is_regular_file())
        continue;
      ASSIGN_OR_RETURN(auto sha, ComputeSourceArtifactFileSha256(file.path()));
      inventory[file.path().lexically_relative(draft).generic_string()] = sha;
      if (file.path() == workspace.rom_file)
        out.candidate_sha256 = sha;
    }
  } catch (const fs::filesystem_error& e) {
    return absl::FailedPreconditionError(e.what());
  }
  if (out.candidate_sha256.empty())
    return absl::FailedPreconditionError("Draft ROM disappeared");
  out.revision_sha256 =
      ContentRevision({PortablePath(out.source_anchor, out.packet_path),
                       packet_sha, inventory});
  return absl::OkStatus();
}

absl::StatusOr<ProposalQueueEntry> InspectPacket(
    const fs::path& input, const ProposalQueueMetadata& metadata,
    const fs::path& anchor) {
  ASSIGN_OR_RETURN(auto path, SourcePath(input));
  std::error_code ec;
  fs::path requested_project;
  if (fs::is_directory(path, ec)) {
    if (path.extension() == ".yazeproj") {
      requested_project = path / "project.yaze";
      path = path.parent_path();
    }
    path /= "proposal.json";
  } else if (path.filename() == "project.yaze" &&
             path.parent_path().extension() == ".yazeproj") {
    requested_project = path;
    path = path.parent_path().parent_path() / "proposal.json";
  }
  ASSIGN_OR_RETURN(auto text, ReadText(path));
  const auto doc = json::parse(text, nullptr, false);
  if (!doc.is_object())
    return absl::InvalidArgumentError("Proposal packet must be a JSON object");
  ProposalQueueEntry entry;
  entry.source_anchor = anchor;
  entry.schema = Field(doc, "schema");
  if (!requested_project.empty() &&
      entry.schema != "yaze.proposal-workbench.v1")
    return absl::FailedPreconditionError(
        "This project has no Workbench proposal manifest");
  entry.packet_path = path.string();
  entry.author = Field(doc, "author");
  entry.summary = Field(doc, "summary");
  entry.branch = Field(doc, "branch");
  const auto sha = ComputeSourceArtifactSha256(text);
  entry.revision_sha256 =
      ContentRevision({PortablePath(anchor, entry.packet_path), sha});
  if (entry.schema == "yaze.proposal-workbench.v1") {
    if (path.filename() != "proposal.json")
      return absl::InvalidArgumentError(
          "Expected the Workbench packet's proposal.json");
    RETURN_IF_ERROR(InspectWorkspace(path, requested_project, sha, entry));
    entry.title = Field(doc, "title");
  } else if (entry.schema == kActorProposalSchema) {
    ASSIGN_OR_RETURN(auto actor, ParseActorProposal(text));
    entry.kind = "actor";
    entry.id = actor.id;
    entry.title = actor.name;
    entry.target = Target(actor.domain, actor.target);
  } else if (entry.schema == editor::kLiveProposalSchema ||
             entry.schema == editor::kLiveProposalSchemaV2) {
    ASSIGN_OR_RETURN(auto live, editor::ParseLiveProposal(text, 0xc0, 0x10000));
    live.packet_path = entry.packet_path;
    RETURN_IF_ERROR(editor::LoadLiveProposalAttachments(live));
    entry.kind = "overworld";
    entry.id = live.id;
    entry.title = live.title;
    if (entry.summary.empty())
      entry.summary = live.why;
    std::vector<std::string> maps;
    for (int id : editor::LiveProposalMaps(live))
      maps.push_back(Target("overworld", id));
    entry.target = absl::StrJoin(maps, ", ");
  } else if (Field(doc, "format") == editor::kProposalOverlayFormat) {
    ASSIGN_OR_RETURN(auto overlay,
                     editor::ParseDungeonProposalOverlay(text, 0xffff));
    entry.schema = std::string(editor::kProposalOverlayFormat);
    entry.kind = "dungeon";
    entry.id = Field(doc, "proposal_id");
    if (entry.id.empty())
      entry.id = Field(doc, "id");
    if (entry.id.empty())
      entry.id = metadata.id;
    // Overlays may have no intrinsic ID, including unrelated files both
    // named proposal.json. The reference, not mutable bytes, is their identity.
    if (entry.id.empty()) {
      entry.id = "overlay-" + ComputeSourceArtifactSha256(
                                  PortablePath(anchor, path.string()))
                                  .substr(0, 24);
    }
    entry.title = overlay.title.empty() ? path.stem().string() : overlay.title;
    if (entry.summary.empty() && !overlay.notes.empty())
      entry.summary = overlay.notes.front();
    std::vector<std::string> rooms;
    for (const auto& room : overlay.rooms)
      rooms.push_back(Target("dungeon", room.room_id));
    entry.target = absl::StrJoin(rooms, ", ");
  } else {
    return absl::InvalidArgumentError("Unsupported proposal schema or format");
  }
  if (!metadata.id.empty() && metadata.id != entry.id)
    return absl::InvalidArgumentError(
        "The offered ID differs from the packet's proposal ID");
  ApplyMetadata(metadata, entry);
  return entry;
}

json Encode(const ProposalQueueEntry& e) {
  std::vector<std::string> prior;
  for (const auto& path : e.previous_packet_paths)
    prior.push_back(PortablePath(e.source_anchor, path));
  return {
      {"kind", e.kind},
      {"id", e.id},
      {"title", e.title},
      {"summary", e.summary},
      {"author", e.author},
      {"branch", e.branch},
      {"target", e.target},
      {"schema", e.schema},
      {"packet_path", PortablePath(e.source_anchor, e.packet_path)},
      {"previous_packet_paths", prior},
      {"baseline_rom_path", PortablePath(e.source_anchor, e.baseline_rom_path)},
      {"candidate_rom_path",
       PortablePath(e.source_anchor, e.candidate_rom_path)},
      {"baseline_sha256", e.baseline_sha256},
      {"candidate_sha256", e.candidate_sha256},
      {"revision_sha256", e.revision_sha256},
      {"offered_at", e.offered_at},
      {"updated_at", e.updated_at},
      {"revision", e.revision},
      {"state", ProposalQueueStateName(e.state)}};
}

absl::StatusOr<ProposalQueueEntry> Decode(const json& j,
                                          const fs::path& anchor) {
  ProposalQueueEntry e;
  e.source_anchor = anchor;
  j.at("kind").get_to(e.kind);
  j.at("id").get_to(e.id);
  j.at("title").get_to(e.title);
  j.at("summary").get_to(e.summary);
  j.at("author").get_to(e.author);
  j.at("branch").get_to(e.branch);
  j.at("target").get_to(e.target);
  j.at("schema").get_to(e.schema);
  j.at("packet_path").get_to(e.packet_path);
  j.at("previous_packet_paths").get_to(e.previous_packet_paths);
  j.at("baseline_rom_path").get_to(e.baseline_rom_path);
  j.at("candidate_rom_path").get_to(e.candidate_rom_path);
  j.at("baseline_sha256").get_to(e.baseline_sha256);
  j.at("candidate_sha256").get_to(e.candidate_sha256);
  j.at("revision_sha256").get_to(e.revision_sha256);
  j.at("revision").get_to(e.revision);
  j.at("offered_at").get_to(e.offered_at);
  j.at("updated_at").get_to(e.updated_at);
  ASSIGN_OR_RETURN(e.state,
                   ParseProposalQueueState(j.at("state").get<std::string>()));
  for (auto* path :
       {&e.packet_path, &e.baseline_rom_path, &e.candidate_rom_path}) {
    RETURN_IF_ERROR(ResolveStoredPath(anchor, *path));
  }
  for (auto& path : e.previous_packet_paths) {
    RETURN_IF_ERROR(ResolveStoredPath(anchor, path));
  }
  if (!ValidId(e.id) || e.revision < 1 || e.revision_sha256.size() != 64 ||
      (e.kind != "actor" && e.kind != "dungeon" && e.kind != "overworld" &&
       e.kind != "workbench" && e.kind != "private_rom")) {
    return absl::DataLossError("Invalid proposal queue entry identity");
  }
  return e;
}

absl::StatusOr<std::unique_ptr<SourceArtifactPublicationLock>> LockQueue(
    const fs::path& file) {
  if (file.empty())
    return absl::InvalidArgumentError("Missing proposal queue directory");
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  if (ec)
    return absl::FailedPreconditionError("Cannot create proposal directory: " +
                                         ec.message());
  ASSIGN_OR_RETURN(auto absolute, SourcePath(file.parent_path()));
  return AcquireSourceArtifactPublicationLock({absolute / file.filename()});
}

absl::Status Write(const fs::path& file,
                   const std::vector<ProposalQueueEntry>& entries) {
  json rows = json::array();
  for (const auto& e : entries)
    rows.push_back(Encode(e));
  const json doc = {{"schema", kQueueSchema}, {"entries", std::move(rows)}};
  return project::WriteProjectFileAtomically(file.string(), doc.dump(2) + "\n",
                                             true);
}

std::string Now() {
  return absl::FormatTime(absl::RFC3339_full, absl::Now(), absl::UTCTimeZone());
}

auto Find(std::vector<ProposalQueueEntry>& rows, std::string_view kind,
          std::string_view id) {
  return std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
    return row.kind == kind && row.id == id;
  });
}

// The v1 queue stays unchanged. Decision writes use its publication lock so a
// concurrent re-offer cannot slip between checking the revision and recording it.
constexpr char kMergeDecisionSchema[] = "yaze.proposal_merge_decisions.v1";

absl::StatusOr<json> ReadDecisionLedger(const fs::path& dir) {
  if (dir.empty())
    return absl::InvalidArgumentError("Missing proposal queue directory");
  const auto path = ProposalMergeDecisionFile(dir);
  std::error_code ec;
  const bool exists = fs::exists(path, ec);
  if (ec)
    return absl::FailedPreconditionError(ec.message());
  if (!exists)
    return json{{"schema", kMergeDecisionSchema}, {"decisions", json::array()}};
  ASSIGN_OR_RETURN(const auto text, ReadText(path));
  auto ledger = json::parse(text, nullptr, false);
  if (!ledger.is_object() || Field(ledger, "schema") != kMergeDecisionSchema ||
      !ledger.contains("decisions") || !ledger["decisions"].is_array())
    return absl::DataLossError("Invalid proposal decision ledger: " +
                               path.string());
  return ledger;
}

absl::StatusOr<ProposalMergeDecisions> IndexDecisions(const json& ledger) {
  ProposalMergeDecisions result;
  for (const auto& row : ledger.at("decisions")) {
    const auto kind = Field(row, "kind");
    const auto id = Field(row, "id");
    const auto sha = Field(row, "sha256");
    const auto at = Field(row, "decided_at");
    const auto decision = Field(row, "decision");
    if (!ValidId(kind) || !ValidId(id) || sha.size() != 64 ||
        sha.find_first_not_of("0123456789abcdef") != std::string::npos ||
        at.empty() || !row.contains("revision") ||
        !row["revision"].is_number_integer() || row["revision"] < 1 ||
        row["revision"] > std::numeric_limits<int>::max() ||
        (decision != "approved_for_merge" && decision != "withdrawn"))
      return absl::DataLossError("Invalid proposal merge decision");
    result[{kind, id, row["revision"].get<int>(), sha}] = {
        decision == "approved_for_merge", at};
  }
  return result;
}

// Both offer entry points hold the same lock from reading the packet through
// replacing the registry, so a slow older offer cannot overwrite a newer one.
absl::StatusOr<ProposalQueueEntry> RecordOffer(
    const fs::path& dir, ProposalQueueEntry next,
    const ProposalQueueMetadata& metadata) {
  if (!ValidId(next.id))
    return absl::InvalidArgumentError("Invalid proposal ID: " + next.id);
  const auto file = ProposalQueueFile(dir);
  ASSIGN_OR_RETURN(auto rows, LoadProposalQueue(dir));
  auto it = Find(rows, next.kind, next.id);
  if (it == rows.end()) {
    next.offered_at = next.updated_at = Now();
    rows.push_back(next);
  } else {
    const bool same_source = next.revision_sha256 == it->revision_sha256;
    if (metadata.title.empty() && same_source)
      next.title = it->title;
    if (metadata.summary.empty() && (same_source || next.summary.empty()))
      next.summary = it->summary;
    if (metadata.author.empty() && (same_source || next.author.empty()))
      next.author = it->author;
    if (metadata.branch.empty() && (same_source || next.branch.empty()))
      next.branch = it->branch;
    next.offered_at = it->offered_at;
    next.updated_at = it->updated_at;
    next.revision = it->revision;
    next.state = it->state;
    next.previous_packet_paths = it->previous_packet_paths;
    if (next.packet_path != it->packet_path &&
        std::find(next.previous_packet_paths.begin(),
                  next.previous_packet_paths.end(),
                  it->packet_path) == next.previous_packet_paths.end()) {
      next.previous_packet_paths.push_back(it->packet_path);
    }
    if (!same_source) {
      ++next.revision;
      next.state = ProposalQueueState::kQueued;
    }
    if (Encode(next) == Encode(*it))
      return next;
    next.updated_at = Now();
    *it = next;
  }
  RETURN_IF_ERROR(Write(file, rows));
  return next;
}
}  // namespace

absl::StatusOr<std::vector<ProposalQueueEntry>> LoadProposalQueue(
    const fs::path& dir) {
  const auto file = ProposalQueueFile(dir);
  if (file.empty())
    return absl::InvalidArgumentError("Missing proposal queue directory");
  std::error_code ec;
  bool exists = fs::exists(file, ec);
  if (ec)
    return absl::FailedPreconditionError("Cannot inspect proposal queue: " +
                                         ec.message());
  if (!exists)
    return std::vector<ProposalQueueEntry>{};
  ASSIGN_OR_RETURN(auto text, ReadText(file));
  const auto doc = json::parse(text, nullptr, false);
  if (!doc.is_object() || Field(doc, "schema") != kQueueSchema ||
      !doc.contains("entries") || !doc["entries"].is_array()) {
    return absl::DataLossError("Invalid proposal queue: " + file.string());
  }
  try {
    std::set<std::pair<std::string, std::string>> ids;
    std::vector<ProposalQueueEntry> rows;
    const auto anchor = SourceAnchor(dir);
    for (const auto& j : doc.at("entries")) {
      ASSIGN_OR_RETURN(auto row, Decode(j, anchor));
      if (!ids.emplace(row.kind, row.id).second)
        return absl::DataLossError("Duplicate proposal in queue");
      rows.push_back(std::move(row));
    }
    return rows;
  } catch (const json::exception& e) {
    return absl::DataLossError(e.what());
  }
}

absl::StatusOr<ProposalQueueEntry> OfferProposalToQueue(
    const fs::path& dir, const fs::path& packet,
    const ProposalQueueMetadata& metadata) {
  ASSIGN_OR_RETURN(auto lock, LockQueue(ProposalQueueFile(dir)));
  ASSIGN_OR_RETURN(auto entry,
                   InspectPacket(packet, metadata, SourceAnchor(dir)));
  return RecordOffer(dir, std::move(entry), metadata);
}

absl::StatusOr<ProposalQueueEntry> OfferPrivateRomToQueue(
    const fs::path& dir, const fs::path& baseline, const fs::path& candidate,
    const ProposalQueueMetadata& metadata) {
  ASSIGN_OR_RETURN(auto lock, LockQueue(ProposalQueueFile(dir)));
  ASSIGN_OR_RETURN(auto entry, InspectPrivateRom(baseline, candidate, metadata,
                                                 SourceAnchor(dir)));
  return RecordOffer(dir, std::move(entry), metadata);
}

absl::Status VerifyProposalQueueEntry(const ProposalQueueEntry& entry) {
  ProposalQueueMetadata metadata;
  metadata.id = entry.id;
  auto fresh =
      entry.kind == "private_rom"
          ? InspectPrivateRom(entry.baseline_rom_path, entry.candidate_rom_path,
                              metadata, entry.source_anchor)
          : InspectPacket(entry.packet_path, metadata, entry.source_anchor);
  if (!fresh.ok())
    return fresh.status();
  if (fresh->kind != entry.kind || fresh->id != entry.id ||
      fresh->revision_sha256 != entry.revision_sha256 ||
      fresh->baseline_sha256 != entry.baseline_sha256 ||
      fresh->candidate_sha256 != entry.candidate_sha256) {
    return absl::FailedPreconditionError(
        "The proposal source changed. Ask its author to offer the new "
        "revision.");
  }
  return absl::OkStatus();
}

namespace {
absl::StatusOr<ProposalQueueEntry> UpdateQueueState(
    const fs::path& dir, std::string_view kind, std::string_view id,
    ProposalQueueState state, std::string_view expected_revision_sha256,
    const ProposalQueueEntry* expected) {
  if (!*ProposalQueueStateName(state))
    return absl::InvalidArgumentError("Invalid proposal queue state");
  const auto file = ProposalQueueFile(dir);
  ASSIGN_OR_RETURN(auto lock, LockQueue(file));
  ASSIGN_OR_RETURN(auto rows, LoadProposalQueue(dir));
  auto it = Find(rows, kind, id);
  if (it == rows.end())
    return absl::NotFoundError("Proposal not present in this queue");
  if ((expected &&
       (it->revision != expected->revision || it->state != expected->state)) ||
      (!expected_revision_sha256.empty() &&
       expected_revision_sha256 != it->revision_sha256))
    return absl::AbortedError(
        "The queued proposal changed. Refresh before updating its state.");
  if (it->state != state) {
    it->state = state;
    it->updated_at = Now();
    RETURN_IF_ERROR(Write(file, rows));
  }
  return *it;
}

}  // namespace

absl::StatusOr<ProposalQueueEntry> SetProposalQueueState(
    const fs::path& dir, std::string_view kind, std::string_view id,
    ProposalQueueState state, std::string_view expected_revision_sha256) {
  return UpdateQueueState(dir, kind, id, state, expected_revision_sha256,
                          nullptr);
}

absl::StatusOr<ProposalQueueEntry> SetProposalQueueStateForRevision(
    const fs::path& dir, const ProposalQueueEntry& expected,
    ProposalQueueState next) {
  return UpdateQueueState(dir, expected.kind, expected.id, next,
                          expected.revision_sha256, &expected);
}

fs::path ProposalMergeDecisionFile(const fs::path& dir) {
  return dir / "proposal-merge-decisions.json";
}

absl::StatusOr<ProposalMergeDecisions> LoadProposalMergeDecisions(
    const fs::path& dir) {
  ASSIGN_OR_RETURN(const auto ledger, ReadDecisionLedger(dir));
  return IndexDecisions(ledger);
}

const ProposalMergeDecision* FindProposalMergeDecision(
    const ProposalMergeDecisions& decisions, const ProposalQueueEntry& entry) {
  const auto it = decisions.find(
      {entry.kind, entry.id, entry.revision, entry.revision_sha256});
  return it == decisions.end() ? nullptr : &it->second;
}

absl::Status SetProposalMergeApproval(const fs::path& dir,
                                      const ProposalQueueEntry& expected,
                                      bool approve) {
  ASSIGN_OR_RETURN(auto lock, LockQueue(ProposalQueueFile(dir)));
  ASSIGN_OR_RETURN(auto rows, LoadProposalQueue(dir));
  const auto row = Find(rows, expected.kind, expected.id);
  if (row == rows.end() || row->revision != expected.revision ||
      row->revision_sha256 != expected.revision_sha256 ||
      row->state != expected.state)
    return absl::AbortedError(
        "This proposal changed. Review the updated entry.");
  ASSIGN_OR_RETURN(auto ledger, ReadDecisionLedger(dir));
  ASSIGN_OR_RETURN(const auto decisions, IndexDecisions(ledger));
  const auto* previous = FindProposalMergeDecision(decisions, *row);
  if (approve) {
    if (row->state != ProposalQueueState::kInReview)
      return absl::FailedPreconditionError(
          "Open this revision for review before approving it.");
    RETURN_IF_ERROR(VerifyProposalQueueEntry(*row));
  } else if (!previous) {
    return absl::FailedPreconditionError("There is no approval to withdraw.");
  }
  if (previous && previous->approved == approve)
    return absl::OkStatus();
  ledger["decisions"].push_back(
      {{"kind", row->kind},
       {"id", row->id},
       {"revision", row->revision},
       {"sha256", row->revision_sha256},
       {"decision", approve ? "approved_for_merge" : "withdrawn"},
       {"decided_at", Now()}});
  return project::WriteProjectFileAtomically(
      ProposalMergeDecisionFile(dir).string(), ledger.dump(2) + "\n", true);
}

}  // namespace yaze::core
