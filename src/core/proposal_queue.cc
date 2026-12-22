#include "core/proposal_queue.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <system_error>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/ascii.h"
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
    case ProposalQueueState::kLanded:
      return "landed";
    case ProposalQueueState::kDismissed:
      return "dismissed";
  }
  return "";
}

absl::StatusOr<ProposalQueueState> ParseProposalQueueState(
    std::string_view name) {
  for (auto state :
       {ProposalQueueState::kQueued, ProposalQueueState::kInReview,
        ProposalQueueState::kLater, ProposalQueueState::kApplied,
        ProposalQueueState::kLanded, ProposalQueueState::kDismissed}) {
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

bool IsCoreQueueKey(std::string_view key) {
  static constexpr std::string_view kCoreKeys[] = {
      "kind",
      "id",
      "title",
      "summary",
      "author",
      "branch",
      "target",
      "schema",
      "packet_path",
      "previous_packet_paths",
      "baseline_rom_path",
      "candidate_rom_path",
      "baseline_sha256",
      "candidate_sha256",
      "revision_sha256",
      "offered_at",
      "updated_at",
      "revision",
      "state",
  };
  return std::any_of(std::begin(kCoreKeys), std::end(kCoreKeys),
                     [&](std::string_view k) { return k == key; });
}

absl::StatusOr<json> ParseExtraObjectStrict(std::string_view raw) {
  if (raw.empty())
    return json::object();
  auto parsed = json::parse(raw, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    return absl::InvalidArgumentError(
        "Extension metadata must be a JSON object");
  }
  json cleaned = json::object();
  for (const auto& [key, val] : parsed.items()) {
    if (!IsCoreQueueKey(key))
      cleaned[key] = val;
  }
  return cleaned;
}

json ParseExtraObjectLenient(std::string_view raw) {
  auto parsed = ParseExtraObjectStrict(raw);
  return parsed.ok() ? std::move(*parsed) : json::object();
}

std::string MergeExtraJson(std::string_view base_raw,
                           std::string_view overlay_raw) {
  json merged = ParseExtraObjectLenient(base_raw);
  json overlay = ParseExtraObjectLenient(overlay_raw);
  for (const auto& [key, val] : overlay.items()) {
    merged[key] = val;
  }
  return merged.empty() ? std::string() : merged.dump();
}

std::string ExtractPacketExtensions(const json& doc) {
  static constexpr const char* kExtensionKeys[] = {
      "viewer_kind",      "variants",   "verification", "build",
      "live_base_sha256", "depends_on", "rejected",     "review_board_id",
      "playtest",         "story_beat", "landed",
  };
  json ext = json::object();
  for (const char* key : kExtensionKeys) {
    if (auto it = doc.find(key); it != doc.end() && !it->is_null())
      ext[key] = *it;
  }
  return ext.empty() ? std::string() : ext.dump();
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
  if (!metadata.extra_json.empty())
    row.extra_json = MergeExtraJson(row.extra_json, metadata.extra_json);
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
                              ProposalQueueEntry& out,
                              std::string* copy_digest) {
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
  if (copy_digest) {
    // A native Save receipt binds its absolute owner path. Keep it in the
    // revision inventory for offers by reference and historical verification.
    const auto receipt =
        workspace.project_file.filename().string() + ".native-save.json";
    if (inventory.contains(receipt)) {
      return absl::FailedPreconditionError(
          "Cannot copy a draft with a location-bound native Save receipt: " +
          (draft / receipt).string() +
          ". Make a private copy of the packet, move that copy's receipt "
          "from the draft into packet history, then offer the copy.");
    }
    *copy_digest = ContentRevision({packet_sha, inventory});
  }
  out.revision_sha256 =
      ContentRevision({PortablePath(out.source_anchor, out.packet_path),
                       packet_sha, inventory});
  return absl::OkStatus();
}

absl::StatusOr<ProposalQueueEntry> InspectPacket(
    const fs::path& input, const ProposalQueueMetadata& metadata,
    const fs::path& anchor, std::string* copy_digest = nullptr) {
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
  if (copy_digest)
    *copy_digest = sha;
  entry.revision_sha256 =
      ContentRevision({PortablePath(anchor, entry.packet_path), sha});
  if (entry.schema == "yaze.proposal-workbench.v1") {
    if (path.filename() != "proposal.json")
      return absl::InvalidArgumentError(
          "Expected the Workbench packet's proposal.json");
    RETURN_IF_ERROR(
        InspectWorkspace(path, requested_project, sha, entry, copy_digest));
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
  entry.extra_json = ExtractPacketExtensions(doc);
  ApplyMetadata(metadata, entry);
  return entry;
}

json Encode(const ProposalQueueEntry& e) {
  std::vector<std::string> prior;
  for (const auto& path : e.previous_packet_paths)
    prior.push_back(PortablePath(e.source_anchor, path));
  json obj = ParseExtraObjectLenient(e.extra_json);
  obj["kind"] = e.kind;
  obj["id"] = e.id;
  obj["title"] = e.title;
  obj["summary"] = e.summary;
  obj["author"] = e.author;
  obj["branch"] = e.branch;
  obj["target"] = e.target;
  obj["schema"] = e.schema;
  obj["packet_path"] = PortablePath(e.source_anchor, e.packet_path);
  obj["previous_packet_paths"] = prior;
  obj["baseline_rom_path"] = PortablePath(e.source_anchor, e.baseline_rom_path);
  obj["candidate_rom_path"] =
      PortablePath(e.source_anchor, e.candidate_rom_path);
  obj["baseline_sha256"] = e.baseline_sha256;
  obj["candidate_sha256"] = e.candidate_sha256;
  obj["revision_sha256"] = e.revision_sha256;
  obj["offered_at"] = e.offered_at;
  obj["updated_at"] = e.updated_at;
  obj["revision"] = e.revision;
  obj["state"] = ProposalQueueStateName(e.state);
  return obj;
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
  json extra = json::object();
  for (const auto& [key, val] : j.items()) {
    if (!IsCoreQueueKey(key))
      extra[key] = val;
  }
  e.extra_json = extra.empty() ? std::string() : extra.dump();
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
    const ProposalQueueMetadata& metadata,
    std::vector<ProposalQueueEntry> rows) {
  if (!ValidId(next.id))
    return absl::InvalidArgumentError("Invalid proposal ID: " + next.id);
  const auto file = ProposalQueueFile(dir);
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
    next.extra_json = MergeExtraJson(it->extra_json, next.extra_json);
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

absl::Status CopyPacketEntryNoSymlinks(const fs::path& src,
                                       const fs::path& dst) try {
  std::error_code ec;
  if (fs::is_symlink(src, ec))
    return absl::FailedPreconditionError("Packet source contains a symlink");
  if (ec)
    return absl::FailedPreconditionError(ec.message());
  if (fs::is_directory(src, ec)) {
    fs::create_directories(dst, ec);
    if (ec)
      return absl::FailedPreconditionError(ec.message());
    for (const auto& item : fs::recursive_directory_iterator(src)) {
      if (item.is_symlink())
        return absl::FailedPreconditionError(
            "Packet source contains a symlink");
      const auto rel = item.path().lexically_relative(src);
      const auto target = dst / rel;
      if (item.is_directory()) {
        fs::create_directories(target, ec);
        if (ec)
          return absl::FailedPreconditionError(ec.message());
      } else if (item.is_regular_file()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec)
          return absl::FailedPreconditionError(ec.message());
        fs::copy_file(item.path(), target, fs::copy_options::overwrite_existing,
                      ec);
        if (ec)
          return absl::FailedPreconditionError(ec.message());
      }
    }
    return absl::OkStatus();
  }
  if (!fs::is_regular_file(src, ec))
    return absl::FailedPreconditionError("Packet source is not a file or dir");
  fs::create_directories(dst.parent_path(), ec);
  if (ec)
    return absl::FailedPreconditionError(ec.message());
  fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
  if (ec)
    return absl::FailedPreconditionError(ec.message());
  return absl::OkStatus();
} catch (const fs::filesystem_error& e) {
  return absl::FailedPreconditionError(e.what());
}

// The queue hashes each published location as part of its revision. Compare
// content independently before choosing a new location for a copied retry.
std::string RomPairDigest(const ProposalQueueEntry& pair) {
  return ContentRevision({pair.baseline_sha256, pair.candidate_sha256});
}

fs::path PublishedRevisionDirectory(const ProposalQueueEntry& entry) {
  const fs::path packet(entry.packet_path);
  return entry.kind == "workbench" ? packet : packet.parent_path();
}

// Return the proposal's storage root for both the original layout and the
// kind-specific layout used when two proposal kinds share the same ID.
fs::path CopiedPacketRoot(const ProposalQueueEntry& entry,
                          const fs::path& packets) {
  const auto revision_dir = PublishedRevisionDirectory(entry);
  const auto name = revision_dir.filename().string();
  if (name.size() < 2 || name.front() != 'r' ||
      name.find_first_not_of("0123456789", 1) != std::string::npos)
    return {};
  auto root = revision_dir.parent_path();
  if (root.filename() == entry.kind &&
      root.parent_path().filename() == "by-kind")
    root = root.parent_path().parent_path();
  return root.parent_path() == packets ? root : fs::path{};
}

absl::StatusOr<ProposalQueueEntry> InspectCopy(
    const fs::path& revision_dir, const ProposalQueueEntry& source,
    const ProposalQueueMetadata& metadata, std::string* digest) {
  ProposalQueueMetadata bound = metadata;
  bound.id = source.id;
  if (source.kind == "private_rom") {
    ASSIGN_OR_RETURN(auto pair,
                     InspectPrivateRom(revision_dir / "baseline.sfc",
                                       revision_dir / "candidate.sfc", bound,
                                       source.source_anchor));
    *digest = RomPairDigest(pair);
    return pair;
  }
  const fs::path packet(source.packet_path);
  return InspectPacket(source.kind == "workbench"
                           ? revision_dir
                           : revision_dir / packet.filename(),
                       bound, source.source_anchor, digest);
}

absl::StatusOr<ProposalQueueEntry> StoreOffer(
    const fs::path& dir, ProposalQueueEntry source,
    const ProposalQueueMetadata& metadata, const std::string& digest) {
  ASSIGN_OR_RETURN(auto rows, LoadProposalQueue(dir));
  if (!metadata.copy_packet)
    return RecordOffer(dir, std::move(source), metadata, std::move(rows));
  if (!ValidId(source.id))
    return absl::InvalidArgumentError("Invalid proposal ID: " + source.id);
  ASSIGN_OR_RETURN(const auto queue_root, SourcePath(dir));
  const fs::path packets = queue_root / "packets";
  const fs::path id_root = packets / source.id;
  fs::path container = id_root;
  auto current = Find(rows, source.kind, source.id);
  if (current == rows.end() && metadata.id.empty()) {
    // Older writers regenerated fallback IDs from the staged pathname.
    // Keep that row's review history when the original source is offered again.
    current = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
      const auto root = CopiedPacketRoot(row, packets);
      return row.kind == source.kind && !root.empty() &&
             (root == id_root ||
              (row.packet_path == source.packet_path &&
               row.baseline_rom_path == source.baseline_rom_path));
    });
    if (current != rows.end())
      source.id = current->id;
  }
  int revision = 1;
  if (current != rows.end()) {
    const auto published = PublishedRevisionDirectory(*current);
    if (!CopiedPacketRoot(*current, packets).empty()) {
      container = published.parent_path();
      std::string prior_digest;
      // Inspect the published path itself, including the original filename:
      // a producer may re-offer an identical packet from a different folder.
      auto retained = InspectCopy(published, *current, metadata, &prior_digest);
      if (retained.ok() &&
          retained->revision_sha256 == current->revision_sha256 &&
          prior_digest == digest) {
        return RecordOffer(dir, std::move(*retained), metadata,
                           std::move(rows));
      }
    }
    if (current->revision == std::numeric_limits<int>::max())
      return absl::OutOfRangeError("Proposal revision exhausted");
    revision = current->revision + 1;
  }
  // Rows are keyed by (kind, id); preserve an earlier kind's packet directory.
  for (const auto& row : rows) {
    if (container == id_root && row.kind != source.kind &&
        PublishedRevisionDirectory(row).parent_path() == id_root) {
      container = id_root / "by-kind" / source.kind;
      break;
    }
  }
  const fs::path final = container / ("r" + std::to_string(revision));
  std::error_code ec;
  if (fs::weakly_canonical(container, ec) != container || ec)
    return absl::FailedPreconditionError("Invalid packet storage directory");
  if (source.kind == "workbench") {
    const auto relative = final.lexically_relative(source.packet_path);
    if (!relative.empty() && *relative.begin() != "..")
      return absl::FailedPreconditionError(
          "Packet storage is inside the offered workbench");
  }
  if (fs::exists(final, ec) || ec)
    return absl::AlreadyExistsError(
        "Proposal revision directory already exists: " + final.string());
  fs::create_directories(container, ec);
  if (ec)
    return absl::FailedPreconditionError(ec.message());
  const auto temp =
      container /
      (".staging-" + ComputeSourceArtifactSha256(Now()).substr(0, 16));
  if (!fs::create_directory(temp, ec))
    return absl::FailedPreconditionError("Cannot create staging directory: " +
                                         temp.string());
  // Only remove the directory created by this offer. Earlier reviewed copies
  // and pre-existing destinations are immutable, including on publication failure.
  fs::path owned = temp;
  absl::Cleanup rollback = [&] {
    std::error_code ignored;
    fs::remove_all(owned, ignored);
  };
  if (source.kind == "private_rom") {
    RETURN_IF_ERROR(CopyPacketEntryNoSymlinks(source.baseline_rom_path,
                                              temp / "baseline.sfc"));
    RETURN_IF_ERROR(CopyPacketEntryNoSymlinks(source.candidate_rom_path,
                                              temp / "candidate.sfc"));
  } else {
    const fs::path input(source.packet_path);
    RETURN_IF_ERROR(CopyPacketEntryNoSymlinks(
        input, source.kind == "workbench" ? temp : temp / input.filename()));
  }
  fs::rename(temp, final, ec);
  if (ec)
    return absl::FailedPreconditionError(ec.message());
  owned = final;
  std::string staged_digest;
  ASSIGN_OR_RETURN(auto staged,
                   InspectCopy(final, source, metadata, &staged_digest));
  if (staged_digest != digest)
    return absl::AbortedError(
        "Proposal changed while copying; retry the offer");
  ASSIGN_OR_RETURN(auto result, RecordOffer(dir, std::move(staged), metadata,
                                            std::move(rows)));
  std::move(rollback).Cancel();
  return result;
}
}  // namespace

absl::StatusOr<ProposalQueueEntry> FindQueuedProposal(
    const std::vector<ProposalQueueEntry>& entries, const std::string& id,
    const std::string& kind) {
  const ProposalQueueEntry* found = nullptr;
  for (const auto& entry : entries) {
    if (entry.id != id || (!kind.empty() && entry.kind != kind))
      continue;
    if (found) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Several queued proposals use the id %s. Choose a kind: %s or %s", id,
          found->kind, entry.kind));
    }
    found = &entry;
  }
  if (!found) {
    return absl::NotFoundError(
        kind.empty()
            ? absl::StrFormat("No queued proposal has the id %s", id)
            : absl::StrFormat("No queued %s proposal has the id %s", kind, id));
  }
  return *found;
}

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
  RETURN_IF_ERROR(ParseExtraObjectStrict(metadata.extra_json).status());
  ASSIGN_OR_RETURN(auto lock, LockQueue(ProposalQueueFile(dir)));
  const auto anchor = SourceAnchor(dir);
  std::string digest;
  ASSIGN_OR_RETURN(auto entry,
                   InspectPacket(packet, metadata, anchor,
                                 metadata.copy_packet ? &digest : nullptr));
  return StoreOffer(dir, std::move(entry), metadata, digest);
}

absl::StatusOr<ProposalQueueEntry> OfferPrivateRomToQueue(
    const fs::path& dir, const fs::path& baseline, const fs::path& candidate,
    const ProposalQueueMetadata& metadata) {
  RETURN_IF_ERROR(ParseExtraObjectStrict(metadata.extra_json).status());
  ASSIGN_OR_RETURN(auto lock, LockQueue(ProposalQueueFile(dir)));
  const auto anchor = SourceAnchor(dir);
  ASSIGN_OR_RETURN(auto entry,
                   InspectPrivateRom(baseline, candidate, metadata, anchor));
  const auto digest =
      metadata.copy_packet ? RomPairDigest(entry) : std::string();
  return StoreOffer(dir, std::move(entry), metadata, digest);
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
    const ProposalQueueEntry* expected, std::string_view extra_merge_json) {
  if (!*ProposalQueueStateName(state))
    return absl::InvalidArgumentError("Invalid proposal queue state");
  RETURN_IF_ERROR(ParseExtraObjectStrict(extra_merge_json).status());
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
  bool changed = (it->state != state);
  if (!extra_merge_json.empty()) {
    const std::string merged_extra =
        MergeExtraJson(it->extra_json, extra_merge_json);
    if (merged_extra != it->extra_json) {
      it->extra_json = merged_extra;
      changed = true;
    }
  }
  if (changed) {
    it->state = state;
    it->updated_at = Now();
    RETURN_IF_ERROR(Write(file, rows));
  }
  return *it;
}

}  // namespace

absl::StatusOr<ProposalQueueEntry> SetProposalQueueState(
    const fs::path& dir, std::string_view kind, std::string_view id,
    ProposalQueueState state, std::string_view expected_revision_sha256,
    std::string_view extra_merge_json) {
  return UpdateQueueState(dir, kind, id, state, expected_revision_sha256,
                          nullptr, extra_merge_json);
}

absl::StatusOr<ProposalQueueEntry> SetProposalQueueStateForRevision(
    const fs::path& dir, const ProposalQueueEntry& expected,
    ProposalQueueState next) {
  return UpdateQueueState(dir, expected.kind, expected.id, next,
                          expected.revision_sha256, &expected, {});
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

ProposalQueueEntryHealth InspectProposalQueueEntryHealth(
    const ProposalQueueEntry& entry, std::string_view active_rom_sha256) {
  ProposalQueueEntryHealth health;
  const auto resolve_path = [&](std::string_view raw) -> fs::path {
    if (raw.empty()) {
      return {};
    }
    fs::path p(raw);
    if (p.is_relative() && !entry.source_anchor.empty()) {
      p = entry.source_anchor / p;
    }
    return p;
  };

  std::error_code ec;
  if (entry.kind == "private_rom") {
    const fs::path base = resolve_path(entry.baseline_rom_path);
    const fs::path cand = resolve_path(entry.candidate_rom_path);
    const bool has_base = !base.empty() && fs::is_regular_file(base, ec) && !ec;
    ec.clear();
    const bool has_cand = !cand.empty() && fs::is_regular_file(cand, ec) && !ec;
    health.missing_packet = !has_base || !has_cand;
  } else if (entry.kind == "workbench") {
    const fs::path pkt = resolve_path(entry.packet_path);
    if (pkt.empty() || !fs::exists(pkt, ec) || ec) {
      health.missing_packet = true;
    } else {
      ec.clear();
      const bool is_dir = fs::is_directory(pkt, ec) && !ec;
      const fs::path manifest = is_dir ? (pkt / "proposal.json") : pkt;
      const fs::path root_dir = is_dir ? pkt : pkt.parent_path();
      ec.clear();
      const bool has_manifest = manifest.filename() == "proposal.json" &&
                                fs::is_regular_file(manifest, ec) && !ec;
      const fs::path cand = entry.candidate_rom_path.empty()
                                ? (root_dir / "Draft.yazeproj" / "rom")
                                : resolve_path(entry.candidate_rom_path);
      ec.clear();
      const bool has_cand =
          !cand.empty() && fs::is_regular_file(cand, ec) && !ec;
      health.missing_packet = !has_manifest || !has_cand;
    }
  } else {
    const fs::path pkt = resolve_path(entry.packet_path);
    const bool as_file = !pkt.empty() && fs::is_regular_file(pkt, ec) && !ec;
    ec.clear();
    const bool as_dir = !pkt.empty() && fs::is_directory(pkt, ec) && !ec &&
                        fs::is_regular_file(pkt / "proposal.json", ec) && !ec;
    health.missing_packet = !as_file && !as_dir;
  }

  const std::string active_sha = absl::AsciiStrToLower(active_rom_sha256);
  const std::string baseline_sha = absl::AsciiStrToLower(entry.baseline_sha256);
  if (!active_sha.empty() && !baseline_sha.empty() &&
      active_sha != baseline_sha) {
    health.stale = true;
  }

  if (health.missing_packet && health.stale) {
    health.detail =
        "Proposal packet or candidate ROM is missing on disk, and its "
        "baseline SHA-256 differs from the active ROM.";
  } else if (health.missing_packet) {
    health.detail =
        "Proposal packet, proposal.json, or candidate ROM is missing on disk.";
  } else if (health.stale) {
    health.detail =
        "Stale baseline: proposal baseline SHA-256 differs from the active "
        "ROM. Rebase before applying.";
  }
  return health;
}

namespace {

std::string JsonString(const json& object, const char* key) {
  if (!object.is_object())
    return {};
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>()
                                               : std::string();
}

bool JsonBool(const json& object, const char* key) {
  if (!object.is_object())
    return false;
  const auto it = object.find(key);
  return it != object.end() && it->is_boolean() && it->get<bool>();
}

int JsonInt(const json& object, const char* key) {
  if (!object.is_object())
    return 0;
  const auto it = object.find(key);
  return it != object.end() && it->is_number_integer() ? it->get<int>() : 0;
}

std::vector<std::string> JsonStrings(const json& object, const char* key) {
  std::vector<std::string> out;
  if (!object.is_object())
    return out;
  const auto it = object.find(key);
  if (it == object.end() || !it->is_array())
    return out;
  for (const auto& value : *it) {
    if (value.is_string())
      out.push_back(value.get<std::string>());
  }
  return out;
}

std::string TrimTrailingSlashes(std::string_view url) {
  while (!url.empty() && url.back() == '/')
    url.remove_suffix(1);
  return std::string(url);
}

std::string PercentEncode(std::string_view text) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char c : text) {
    if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0xF]);
    }
  }
  return out;
}

BoardReviewItem ParseBoardReviewItem(const json& raw) {
  BoardReviewItem item;
  item.id = JsonString(raw, "id");
  item.board_id = JsonString(raw, "board_id");
  item.title = JsonString(raw, "title");
  item.author = JsonString(raw, "author");
  item.group = JsonString(raw, "group");
  item.priority = JsonString(raw, "priority");
  item.state = JsonString(raw, "state");
  item.verdict_status = JsonString(raw, "verdict_status");
  item.tldr = JsonString(raw, "tldr");
  item.ask = JsonString(raw, "ask");
  item.updated_at = JsonString(raw, "updated_at");
  item.primary_proposal_id = JsonString(raw, "primary_proposal_id");
  item.changes = JsonStrings(raw, "changes");
  item.proposal_ids = JsonStrings(raw, "proposal_ids");
  item.waiting = JsonBool(raw, "waiting");
  item.needs_re_review = JsonBool(raw, "needs_re_review");
  const auto array_size = [&](const char* key) {
    const auto it = raw.find(key);
    return it != raw.end() && it->is_array() ? static_cast<int>(it->size()) : 0;
  };
  item.question_count = array_size("questions");
  item.story_beat_count = array_size("story_beats");
  if (const auto it = raw.find("tech_notes");
      it != raw.end() && it->is_object()) {
    item.board_sha256 = JsonString(*it, "board_sha256");
    item.board_revision = JsonInt(*it, "board_revision");
    item.proposal_revision = JsonInt(*it, "proposal_revision");
  }
  if (const auto it = raw.find("rom_diff"); it != raw.end()) {
    item.baseline_sha256 = JsonString(*it, "baseline_sha256");
    item.candidate_sha256 = JsonString(*it, "candidate_sha256");
    item.stale_vs_live = JsonBool(*it, "stale_vs_live");
  }
  return item;
}

std::string ReviewBoardIdOf(const ProposalQueueEntry& entry) {
  if (entry.extra_json.empty())
    return {};
  return JsonString(ParseExtraObjectLenient(entry.extra_json),
                    "review_board_id");
}

bool LocalIsHistory(ProposalQueueState state) {
  return state == ProposalQueueState::kApplied ||
         state == ProposalQueueState::kLanded ||
         state == ProposalQueueState::kDismissed;
}

ReviewGroup GroupForBoardItem(const BoardReviewItem& item) {
  if (item.waiting)
    return ReviewGroup::kWaiting;
  if (item.state == "later")
    return ReviewGroup::kLater;
  if (item.state == "applied" || item.state == "decided")
    return ReviewGroup::kLanded;
  if (item.state == "dismissed" || item.verdict_status == "needs_changes")
    return ReviewGroup::kSentBack;
  return ReviewGroup::kArchived;
}

ReviewGroup GroupForLocal(ProposalQueueState state) {
  switch (state) {
    case ProposalQueueState::kQueued:
    case ProposalQueueState::kInReview:
      return ReviewGroup::kWaiting;
    case ProposalQueueState::kLater:
      return ReviewGroup::kLater;
    case ProposalQueueState::kApplied:
    case ProposalQueueState::kLanded:
      return ReviewGroup::kLanded;
    case ProposalQueueState::kDismissed:
      return ReviewGroup::kSentBack;
  }
  return ReviewGroup::kWaiting;
}

}  // namespace

std::string PlanningBoardBaseUrl() {
  const char* raw = std::getenv("YAZE_PLANNING_BOARD_URL");
  std::string url =
      raw ? std::string(absl::StripAsciiWhitespace(raw)) : std::string();
  if (url.empty())
    return "http://127.0.0.1:55260";
  const std::string lowered = absl::AsciiStrToLower(url);
  if (lowered == "off" || lowered == "none" || lowered == "0")
    return {};
  return TrimTrailingSlashes(url);
}

absl::StatusOr<BoardReviewList> ParseBoardReviewList(std::string_view text) {
  const json doc = json::parse(text, nullptr, false);
  if (!doc.is_object())
    return absl::InvalidArgumentError("Review list is not a JSON object.");
  const auto items = doc.find("items");
  if (items == doc.end() || !items->is_array())
    return absl::InvalidArgumentError("Review list has no items array.");
  BoardReviewList list;
  list.items.reserve(items->size());
  for (const auto& raw : *items) {
    if (!raw.is_object())
      continue;
    auto item = ParseBoardReviewItem(raw);
    if (item.id.empty())
      continue;
    list.items.push_back(std::move(item));
  }
  list.waiting = JsonInt(doc, "waiting");
  list.deferred = JsonInt(doc, "deferred");
  list.live_rom_sha256 = JsonString(doc, "live_rom_sha256");
  return list;
}

absl::StatusOr<BoardReviewList> FetchBoardReviewList(
    const ReviewHttpTransport& http, std::string_view base_url) {
  if (!http || base_url.empty())
    return absl::UnavailableError("Planning board is not configured.");
  auto body =
      http("GET", TrimTrailingSlashes(base_url) + "/api/review-items", "");
  if (!body.ok())
    return body.status();
  return ParseBoardReviewList(*body);
}

const char* BoardDecisionName(BoardDecision decision) {
  switch (decision) {
    case BoardDecision::kApprove:
      return "approve";
    case BoardDecision::kNeedsChanges:
      return "needs_changes";
    case BoardDecision::kLater:
      return "later";
    case BoardDecision::kReopen:
      return "reopen";
  }
  return "approve";
}

std::string BuildBoardDecisionBody(
    BoardDecision decision, std::string_view comment,
    const BoardDecisionPrecondition& precondition) {
  json body = {{"decision", BoardDecisionName(decision)}};
  const std::string note(absl::StripAsciiWhitespace(comment));
  if (!note.empty())
    body["comment"] = note;
  if (!precondition.expected_updated_at.empty())
    body["expected_updated_at"] = precondition.expected_updated_at;
  if (!precondition.expected_board_sha256.empty())
    body["expected_board_sha256"] = precondition.expected_board_sha256;
  if (!precondition.expected_candidate_sha256.empty())
    body["expected_candidate_sha256"] = precondition.expected_candidate_sha256;
  if (precondition.require_explicit_answers)
    body["require_explicit_answers"] = true;
  return body.dump();
}

std::string BoardReviewUrl(std::string_view base_url,
                           std::string_view item_id) {
  return TrimTrailingSlashes(base_url) +
         "/reviews#item=" + PercentEncode(item_id);
}

std::string BoardDecisionUrl(std::string_view base_url,
                             std::string_view item_id) {
  return TrimTrailingSlashes(base_url) + "/api/review-items/" +
         PercentEncode(item_id) + "/decide";
}

absl::Status SubmitBoardDecision(
    const ReviewHttpTransport& http, std::string_view base_url,
    std::string_view item_id, BoardDecision decision, std::string_view comment,
    const BoardDecisionPrecondition& precondition) {
  if (!http || base_url.empty())
    return absl::UnavailableError("Planning board is not configured.");
  if (item_id.empty())
    return absl::InvalidArgumentError("Review item has no id.");
  if (decision == BoardDecision::kNeedsChanges &&
      absl::StripAsciiWhitespace(comment).empty()) {
    return absl::InvalidArgumentError(
        "Add a note to the agent before sending changes back.");
  }
  auto response = http("POST", BoardDecisionUrl(base_url, item_id),
                       BuildBoardDecisionBody(decision, comment, precondition));
  if (!response.ok())
    return response.status();
  const json doc = json::parse(*response, nullptr, false);
  if (doc.is_object()) {
    if (const auto error = doc.find("error");
        error != doc.end() && error->is_string()) {
      return absl::FailedPreconditionError(error->get<std::string>());
    }
    if (const auto ok = doc.find("ok");
        ok != doc.end() && ok->is_boolean() && !ok->get<bool>()) {
      return absl::FailedPreconditionError(
          "The planning board did not record the decision.");
    }
  }
  return absl::OkStatus();
}

const char* ReviewGroupName(ReviewGroup group) {
  switch (group) {
    case ReviewGroup::kWaiting:
      return "Waiting";
    case ReviewGroup::kLater:
      return "Later";
    case ReviewGroup::kLanded:
      return "Landed";
    case ReviewGroup::kSentBack:
      return "Sent back";
    case ReviewGroup::kArchived:
      return "Archived";
  }
  return "";
}

ReviewList ReconcileReviewList(const std::vector<ProposalQueueEntry>& local,
                               const BoardReviewList* board) {
  ReviewList out;
  out.board_connected = board != nullptr;
  std::unordered_map<std::string, size_t> item_for_key;
  std::vector<std::vector<size_t>> locals_for_item;
  if (board) {
    locals_for_item.resize(board->items.size());
    for (size_t i = 0; i < board->items.size(); ++i) {
      const auto& item = board->items[i];
      for (const auto* key :
           {&item.id, &item.board_id, &item.primary_proposal_id}) {
        if (!key->empty())
          item_for_key.emplace(*key, i);
      }
      for (const auto& pid : item.proposal_ids) {
        if (!pid.empty())
          item_for_key.emplace(pid, i);
      }
    }
  }
  std::vector<size_t> local_only;
  for (size_t j = 0; j < local.size(); ++j) {
    const auto& entry = local[j];
    auto found = item_for_key.find(entry.id);
    if (found == item_for_key.end()) {
      const std::string twin = ReviewBoardIdOf(entry);
      if (!twin.empty())
        found = item_for_key.find(twin);
    }
    if (found == item_for_key.end())
      local_only.push_back(j);
    else
      locals_for_item[found->second].push_back(j);
  }
  if (board) {
    for (size_t i = 0; i < board->items.size(); ++i) {
      const auto& item = board->items[i];
      ReviewRow row;
      row.board = item;
      const auto& linked = locals_for_item[i];
      row.linked_local = static_cast<int>(linked.size());
      for (size_t j : linked)
        row.local_keys.emplace_back(local[j].kind, local[j].id);
      const ProposalQueueEntry* primary = nullptr;
      for (size_t j : linked) {
        if (local[j].id == item.primary_proposal_id) {
          primary = &local[j];
          break;
        }
      }
      for (size_t j : linked) {
        if (primary)
          break;
        if (!LocalIsHistory(local[j].state))
          primary = &local[j];
      }
      if (!primary && !linked.empty())
        primary = &local[linked.front()];
      if (primary)
        row.local = *primary;
      row.group = GroupForBoardItem(item);
      row.waiting = item.waiting;
      if (row.waiting)
        ++out.waiting;
      out.rows.push_back(std::move(row));
    }
  }
  for (size_t j : local_only) {
    ReviewRow row;
    row.local = local[j];
    row.linked_local = 1;
    row.local_keys.emplace_back(local[j].kind, local[j].id);
    row.group = GroupForLocal(local[j].state);
    row.waiting = local[j].state == ProposalQueueState::kQueued ||
                  local[j].state == ProposalQueueState::kLater;
    if (row.waiting)
      ++out.waiting;
    out.rows.push_back(std::move(row));
  }
  return out;
}

}  // namespace yaze::core
