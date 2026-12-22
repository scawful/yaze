#include "cli/handlers/rom/review_proposal_commands.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "cli/handlers/rom/private_rom_preview.h"
#include "core/planning_ops_index.h"
#include "core/project.h"
#include "core/proposal_merge_decision.h"
#include "core/proposal_queue.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "util/platform_paths.h"

#if !defined(__EMSCRIPTEN__) && __has_include("httplib.h")
#define YAZE_REVIEW_PROPOSAL_HAS_HTTPLIB 1
#include "httplib.h"
#ifdef ERROR
#undef ERROR
#endif
#ifdef SendMessage
#undef SendMessage
#endif
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef ERROR
#undef ERROR
#endif
#ifdef SendMessage
#undef SendMessage
#endif
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace yaze::cli::handlers {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

absl::Status ValidateDirOrProject(const resources::ArgumentParser& parser,
                                  const char* command) {
  const auto dir = parser.GetString("dir");
  const auto project = parser.GetString("project");
  const bool has_dir = dir.has_value() && !dir->empty();
  const bool has_project = project.has_value() && !project->empty();
  if (has_dir == has_project) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s: pass exactly one of --dir or --project", command));
  }
  return absl::OkStatus();
}

absl::StatusOr<fs::path> ResolveReviewBoardsDir(
    const resources::ArgumentParser& parser) {
  if (auto dir = parser.GetString("dir"); dir.has_value() && !dir->empty()) {
    return fs::path(*dir);
  }
  project::YazeProject project;
  RETURN_IF_ERROR(project.Open(*parser.GetString("project")));
  const std::string resolved = project.ReviewBoardsDirectoryPath();
  if (resolved.empty()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Project %s has no [planning] review_boards_dir or [workspace] "
        "app_data_folder",
        project.filepath));
  }
  return fs::path(resolved);
}

absl::StatusOr<fs::path> QueueDirectory(const resources::ArgumentParser& parser,
                                        const char* directory_flag) {
  if (auto dir = parser.GetString(directory_flag); dir && !dir->empty()) {
    return fs::path(*dir);
  }
  const auto path = parser.GetString("project");
  if (!path || path->empty()) {
    return absl::InvalidArgumentError("Choose a project or proposal directory");
  }
  project::YazeProject project;
  RETURN_IF_ERROR(project.Open(*path));
  return core::ProposalQueueDirectory(project);
}

absl::StatusOr<std::string> ResolveMetaJsonArg(
    const resources::ArgumentParser& parser) {
  auto raw = parser.GetString("meta-json");
  if (!raw.has_value() || raw->empty())
    return std::string();
  std::string trimmed(*raw);
  const auto first = trimmed.find_first_not_of(" \t\r\n");
  if (first == std::string::npos)
    return std::string();
  if (trimmed[first] == '{')
    return trimmed;
  std::ifstream in(*raw, std::ios::binary);
  if (!in.is_open()) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open --meta-json file: %s", *raw));
  }
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

absl::Status EnqueueProposal(const resources::ArgumentParser& parser,
                             resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const auto dir, QueueDirectory(parser, "proposals-dir"));
  core::ProposalQueueMetadata metadata;
  metadata.id = parser.GetString("id").value_or("");
  metadata.title = parser.GetString("title").value_or("");
  metadata.summary = parser.GetString("summary").value_or("");
  metadata.author = parser.GetString("author").value_or("");
  metadata.branch = parser.GetString("branch").value_or("");
  metadata.copy_packet = parser.HasFlag("copy-packet");
  ASSIGN_OR_RETURN(metadata.extra_json, ResolveMetaJsonArg(parser));
  const auto private_rom = parser.GetString("private-rom");
  auto result = private_rom ? core::OfferPrivateRomToQueue(
                                  dir, *parser.GetString("base-rom"),
                                  *private_rom, metadata)
                            : core::OfferProposalToQueue(
                                  dir, *parser.GetString("packet"), metadata);
  RETURN_IF_ERROR(result.status());
  formatter.AddField("queued", true);
  formatter.AddField("live_offered", false);
  formatter.AddField("id", result->id);
  formatter.AddField("kind", result->kind);
  formatter.AddField("title", result->title);
  formatter.AddField("status",
                     std::string(core::ProposalQueueStateName(result->state)));
  formatter.AddField("revision", result->revision);
  formatter.AddField("sha256", result->revision_sha256);
  formatter.AddField("packet_path", result->packet_path);
  formatter.AddField("proposals_dir", dir.string());
  return absl::OkStatus();
}

absl::Status ListQueuedProposals(const resources::ArgumentParser& parser,
                                 resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const auto dir, QueueDirectory(parser, "dir"));
  ASSIGN_OR_RETURN(const auto entries, core::LoadProposalQueue(dir));
  ASSIGN_OR_RETURN(const auto decisions, core::LoadProposalMergeDecisions(dir));
  json proposals = json::array();
  std::string text;
  int pending = 0;
  for (const auto& entry : entries) {
    const bool archived = entry.state == core::ProposalQueueState::kDismissed ||
                          entry.state == core::ProposalQueueState::kApplied ||
                          entry.state == core::ProposalQueueState::kLanded;
    if (!archived)
      ++pending;
    if (archived && parser.HasFlag("waiting-only"))
      continue;
    const std::string state(core::ProposalQueueStateName(entry.state));
    json row = json::object();
    if (!entry.extra_json.empty()) {
      auto parsed_extra = json::parse(entry.extra_json, nullptr, false);
      if (parsed_extra.is_object())
        row = std::move(parsed_extra);
    }
    row["id"] = entry.id;
    row["kind"] = entry.kind;
    row["title"] = entry.title;
    row["summary"] = entry.summary;
    row["author"] = entry.author;
    row["branch"] = entry.branch;
    row["target"] = entry.target;
    row["status"] = state;
    row["offered_at"] = entry.offered_at;
    row["updated_at"] = entry.updated_at;
    row["revision"] = entry.revision;
    row["sha256"] = entry.revision_sha256;
    row["packet_path"] = entry.packet_path;
    row["baseline_rom_path"] = entry.baseline_rom_path;
    row["candidate_rom_path"] = entry.candidate_rom_path;
    row["baseline_sha256"] = entry.baseline_sha256;
    row["candidate_sha256"] = entry.candidate_sha256;
    proposals.push_back(std::move(row));
    const auto* decision = core::FindProposalMergeDecision(decisions, entry);
    auto& field = proposals.back()["merge_decision"];
    if (decision) {
      field = {
          {"status", decision->approved ? "approved_for_merge" : "withdrawn"},
          {"revision", entry.revision},
          {"sha256", entry.revision_sha256},
          {"decided_at", decision->decided_at}};
    }
    text += absl::StrFormat(
        "  [%s] %s  %s  %s%s\n", state, entry.kind, entry.title, entry.target,
        decision ? (decision->approved ? "  [approved for merge]"
                                       : "  [approval withdrawn]")
                 : "");
  }
  formatter.AddField("proposals_dir", dir.string());
  formatter.AddField("total_count", static_cast<int>(entries.size()));
  formatter.AddField("waiting_count", pending);
  formatter.AddField("returned_count", static_cast<int>(proposals.size()));
  formatter.AddRawJsonField("proposals", proposals.dump());
  if (!text.empty())
    formatter.AddRawText(text);
  return absl::OkStatus();
}

absl::StatusOr<std::string> ReadBinaryFileBytes(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot read regular file: %s", path.string()));
  }
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot open file: %s", path.string()));
  }
  std::string bytes((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
  if (in.bad()) {
    return absl::DataLossError(
        absl::StrFormat("Failed reading file: %s", path.string()));
  }
  return bytes;
}

bool MatchesReviewStatusFilter(const core::ReviewBoardSummary& board,
                               std::string_view filter) {
  if (filter == "waiting") {
    return board.waiting_on_user;
  }
  if (filter == "current") {
    return board.status == "current";
  }
  if (filter == "superseded") {
    return board.status == "superseded";
  }
  if (filter == "stale") {
    return absl::StartsWith(board.status, "stale");
  }
  return true;  // "all"
}

json SummaryToJson(const core::ReviewBoardSummary& b) {
  return {
      {"id", b.id},
      {"title", b.title},
      {"ask", b.ask},
      {"priority", b.priority},
      {"author", b.author},
      {"group", b.group},
      {"status", b.status},
      {"created_at", b.created_at},
      {"subject_kind", b.subject_kind},
      {"subject_id", b.subject_id},
      {"question_count", b.question_count},
      {"media_count", b.media_count},
      {"latest_decision", b.latest_decision},
      {"latest_feedback_at", b.latest_feedback_at},
      {"waiting_on_user", b.waiting_on_user},
      {"folder", b.folder},
      {"feedback_path", b.feedback_path},
  };
}

absl::Status StagePacketAtomically(
    const fs::path& source_packet, const std::string& bytes,
    const core::ValidatedProposalPacket& validated,
    const fs::path& proposals_dir, fs::path* staged_path) {
  const fs::path target_dir = proposals_dir / validated.id;
  std::error_code ec;
  fs::create_directories(target_dir, ec);
  if (ec) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot create proposal directory %s: %s",
                        target_dir.string(), ec.message()));
  }

  const fs::path dest = target_dir / validated.default_filename;
  RETURN_IF_ERROR(project::WriteProjectFileAtomically(
      dest.string(), bytes, /*replace_existing=*/true));

  // Copy any relative sibling attachments for live proposals when staging to a
  // different directory so the staged packet remains self-contained.
  const fs::path src_dir = source_packet.parent_path();
  const fs::path canon_src = fs::weakly_canonical(src_dir, ec);
  const fs::path canon_dst = fs::weakly_canonical(target_dir, ec);
  if (!validated.attachment_paths.empty() && canon_src != canon_dst) {
    for (const auto& rel_att : validated.attachment_paths) {
      const fs::path src_att = src_dir / rel_att;
      std::error_code att_ec;
      if (!fs::is_regular_file(src_att, att_ec) ||
          fs::is_symlink(src_att, att_ec) || att_ec) {
        continue;
      }
      auto att_bytes = ReadBinaryFileBytes(src_att);
      if (!att_bytes.ok()) {
        return att_bytes.status();
      }
      const fs::path dst_att = target_dir / rel_att;
      if (dst_att.has_parent_path()) {
        fs::create_directories(dst_att.parent_path(), att_ec);
      }
      RETURN_IF_ERROR(project::WriteProjectFileAtomically(
          dst_att.string(), *att_bytes, /*replace_existing=*/true));
    }
  }

  const fs::path final_path = fs::weakly_canonical(dest, ec);
  *staged_path = ec ? dest : final_path;
  return absl::OkStatus();
}

// The editor control "status" reply nests identity under "state"
// ({"status":"ok","state":{pid,session_id,...}}). Older/other shapes put it
// under "editor" or at the top level, so try each in that order per key.
json BuildExpectedFromStatus(const json& status_doc) {
  json expected = json::object();
  std::vector<const json*> sources;
  for (const char* container : {"state", "editor"}) {
    if (status_doc.contains(container) &&
        status_doc.at(container).is_object()) {
      sources.push_back(&status_doc.at(container));
    }
  }
  sources.push_back(&status_doc);
  for (const char* key :
       {"pid", "session_id", "project_path", "rom_path", "rom_sha256"}) {
    for (const json* src : sources) {
      if (src->contains(key) && !src->at(key).is_null()) {
        expected[key] = src->at(key);
        break;
      }
    }
  }
  return expected;
}

#if defined(YAZE_REVIEW_PROPOSAL_HAS_HTTPLIB)
struct LiveOfferOutcome {
  bool offered = false;
  int http_status = 0;
  std::string error;
  std::string response_body;
};

LiveOfferOutcome OfferLiveProposalOverHttp(int port,
                                           const fs::path& packet_path,
                                           const std::string& sha256) {
  LiveOfferOutcome outcome;
  httplib::Client client("127.0.0.1", port);
  client.set_connection_timeout(2, 0);
  client.set_read_timeout(5, 0);
  client.set_write_timeout(5, 0);

  const httplib::Headers headers = {{"X-Yaze-Control", "1"}};
  auto status_res = client.Post("/api/v1/editor/control", headers,
                                R"({"command":"status"})", "application/json");
  if (!status_res) {
    outcome.error = absl::StrFormat(
        "Failed to connect to editor control at 127.0.0.1:%d (%s)", port,
        httplib::to_string(status_res.error()));
    return outcome;
  }
  outcome.http_status = status_res->status;
  outcome.response_body = status_res->body;
  if (status_res->status != 200) {
    outcome.error =
        absl::StrFormat("Editor control status returned HTTP %d: %s",
                        status_res->status, status_res->body);
    return outcome;
  }

  const json status_doc =
      json::parse(status_res->body, nullptr, /*allow_exceptions=*/false);
  if (status_doc.is_discarded() || !status_doc.is_object()) {
    outcome.error = "Editor control status returned invalid JSON";
    return outcome;
  }

  // Extract expected session identity from the status response if present.
  const json expected = BuildExpectedFromStatus(status_doc);

  std::error_code ec;
  const fs::path abs_packet = fs::weakly_canonical(packet_path, ec);
  const json offer_body = {
      {"command", "proposal.offer"},
      {"path", (ec ? fs::absolute(packet_path) : abs_packet).string()},
      {"proposal_sha256", sha256},
      {"expected", expected},
  };

  auto offer_res = client.Post("/api/v1/editor/control", headers,
                               offer_body.dump(), "application/json");
  if (!offer_res) {
    outcome.error =
        absl::StrFormat("proposal.offer request failed at 127.0.0.1:%d (%s)",
                        port, httplib::to_string(offer_res.error()));
    return outcome;
  }
  outcome.http_status = offer_res->status;
  outcome.response_body = offer_res->body;
  if (offer_res->status >= 200 && offer_res->status < 300) {
    outcome.offered = true;
  } else {
    outcome.error = absl::StrFormat("proposal.offer rejected with HTTP %d: %s",
                                    offer_res->status, offer_res->body);
  }
  return outcome;
}
#endif  // YAZE_REVIEW_PROPOSAL_HAS_HTTPLIB

}  // namespace

// ============================================================================
// review-list
// ============================================================================

resources::CommandHandler::Descriptor ReviewListCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Review List";
  desc.summary =
      "List review board summaries (v1/v2) filtered by review status.";
  desc.entries = {
      {"--project", "Path to a .yaze project descriptor", ""},
      {"--dir", "Path to a review_boards directory", ""},
      {"--status",
       "Filter: waiting | current | superseded | stale | all (default: all)",
       ""},
  };
  return desc;
}

absl::Status ReviewListCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidateDirOrProject(parser, "review-list"));
  if (auto st = parser.GetString("status"); st.has_value() && !st->empty()) {
    const std::string lower = absl::AsciiStrToLower(*st);
    if (lower != "waiting" && lower != "current" && lower != "superseded" &&
        lower != "stale" && lower != "all") {
      return absl::InvalidArgumentError(
          absl::StrFormat("review-list: invalid --status '%s' (expected "
                          "waiting|current|superseded|stale|all)",
                          *st));
    }
  }
  return absl::OkStatus();
}

absl::Status ReviewListCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const fs::path dir, ResolveReviewBoardsDir(parser));
  const core::ReviewBoardSummaryScan scan = core::ScanReviewBoardSummaries(dir);
  const std::string status_filter =
      absl::AsciiStrToLower(parser.GetString("status").value_or("all"));

  int waiting_count = 0;
  std::vector<const core::ReviewBoardSummary*> selected;
  for (const auto& b : scan.boards) {
    if (b.waiting_on_user) {
      ++waiting_count;
    }
    if (MatchesReviewStatusFilter(b, status_filter)) {
      selected.push_back(&b);
    }
  }

  formatter.AddField("dir", dir.string());
  formatter.AddField("status_filter", status_filter);
  formatter.AddField("total_count", static_cast<int>(scan.boards.size()));
  formatter.AddField("waiting_count", waiting_count);
  formatter.AddField("returned_count", static_cast<int>(selected.size()));

  json boards_json = json::array();
  std::string text_lines;
  for (const auto* b : selected) {
    boards_json.push_back(SummaryToJson(*b));
    text_lines += absl::StrFormat(
        "  %-24s [%-7s %-10s] %s%s\n", b->id,
        b->waiting_on_user ? "WAITING" : "DONE", b->priority, b->title,
        b->latest_decision.empty()
            ? ""
            : absl::StrFormat(" (%s)", b->latest_decision));
  }
  formatter.AddRawJsonField("boards", boards_json.dump());
  if (!text_lines.empty()) {
    formatter.AddRawText("  boards:\n" + text_lines);
  }

  formatter.BeginArray("errors");
  for (const auto& err : scan.errors) {
    formatter.AddArrayItem(err);
  }
  formatter.EndArray();
  return absl::OkStatus();
}

// ============================================================================
// review-show
// ============================================================================

resources::CommandHandler::Descriptor ReviewShowCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Review Show";
  desc.summary =
      "Show full metadata, questions, media, and feedback history for one "
      "review board.";
  desc.entries = {
      {"--project", "Path to a .yaze project descriptor", ""},
      {"--dir", "Path to a review_boards directory", ""},
      {"--id", "Review board ID (required)", ""},
  };
  return desc;
}

absl::Status ReviewShowCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidateDirOrProject(parser, "review-show"));
  const auto id = parser.GetString("id");
  if (!id.has_value() || id->empty()) {
    return absl::InvalidArgumentError("review-show: --id is required");
  }
  return absl::OkStatus();
}

absl::Status ReviewShowCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const fs::path dir, ResolveReviewBoardsDir(parser));
  ASSIGN_OR_RETURN(const core::ReviewBoardDetail detail,
                   core::LoadReviewBoardDetail(dir, *parser.GetString("id")));

  const auto& s = detail.summary;
  formatter.AddField("id", s.id);
  formatter.AddField("schema", detail.schema);
  formatter.AddField("title", s.title);
  formatter.AddField("ask", s.ask);
  formatter.AddField("why", detail.why);
  formatter.AddField("priority", s.priority);
  formatter.AddField("author", s.author);
  formatter.AddField("group", s.group);
  formatter.AddField("status", s.status);
  formatter.AddField("status_reason", detail.status_reason);
  formatter.AddField("created_at", s.created_at);
  formatter.AddField("subject_kind", s.subject_kind);
  formatter.AddField("subject_id", s.subject_id);
  formatter.AddField("subject_label", detail.subject_label);
  formatter.AddField("question_count", s.question_count);
  formatter.AddField("media_count", s.media_count);
  formatter.AddField("waiting_on_user", s.waiting_on_user);
  formatter.AddField("latest_decision", s.latest_decision);
  formatter.AddField("latest_feedback_at", s.latest_feedback_at);
  formatter.AddField("folder", s.folder);
  formatter.AddField("feedback_path", s.feedback_path);
  formatter.AddField("has_feedback", detail.has_feedback);
  if (!detail.feedback_error.empty()) {
    formatter.AddField("feedback_error", detail.feedback_error);
  }

  const json questions = detail.board_json.contains("questions") &&
                                 detail.board_json.at("questions").is_array()
                             ? detail.board_json.at("questions")
                             : json::array();
  const json media = detail.board_json.contains("media") &&
                             detail.board_json.at("media").is_array()
                         ? detail.board_json.at("media")
                         : json::array();
  const json details = detail.board_json.contains("details") &&
                               detail.board_json.at("details").is_array()
                           ? detail.board_json.at("details")
                           : json::array();
  const json history = detail.has_feedback &&
                               detail.feedback_json.contains("history") &&
                               detail.feedback_json.at("history").is_array()
                           ? detail.feedback_json.at("history")
                           : json::array();
  const json answers = detail.has_feedback &&
                               detail.feedback_json.contains("answers") &&
                               detail.feedback_json.at("answers").is_object()
                           ? detail.feedback_json.at("answers")
                           : json::object();

  formatter.AddRawJsonField("questions", questions.dump());
  formatter.AddRawJsonField("media", media.dump());
  formatter.AddRawJsonField("details", details.dump());
  formatter.AddRawJsonField("latest_answers", answers.dump());
  formatter.AddRawJsonField("feedback_history", history.dump());

  if (formatter.IsText()) {
    std::string text;
    if (!questions.empty()) {
      text += "  questions:\n";
      for (const auto& q : questions) {
        text += absl::StrFormat("    - [%s] %s (%s)\n", q.value("id", ""),
                                q.value("prompt", ""), q.value("kind", ""));
      }
    }
    if (!history.empty()) {
      text += "  feedback_history:\n";
      for (const auto& h : history) {
        text +=
            absl::StrFormat("    - %s %s: %s\n", h.value("at", ""),
                            h.value("decision", ""), h.value("comment", ""));
      }
    }
    if (!text.empty()) {
      formatter.AddRawText(text);
    }
  }
  return absl::OkStatus();
}

// ============================================================================
// review-collect
// ============================================================================

resources::CommandHandler::Descriptor ReviewCollectCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Review Collect";
  desc.summary =
      "Collect submitted review board feedback entries newer than a timestamp "
      "or watermark file, optionally advancing the watermark atomically.";
  desc.entries = {
      {"--project", "Path to a .yaze project descriptor", ""},
      {"--dir", "Path to a review_boards directory", ""},
      {"--since", "ISO-8601 UTC cutoff timestamp (overrides --state-file)", ""},
      {"--state-file", "Watermark JSON file path", ""},
      {"--mark-seen", "Advance --state-file watermark atomically after reading",
       ""},
  };
  return desc;
}

absl::Status ReviewCollectCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidateDirOrProject(parser, "review-collect"));
  if (parser.HasFlag("mark-seen")) {
    const auto state_file = parser.GetString("state-file");
    if (!state_file.has_value() || state_file->empty()) {
      return absl::InvalidArgumentError(
          "review-collect: --mark-seen requires --state-file");
    }
  }
  return absl::OkStatus();
}

absl::Status ReviewCollectCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const fs::path dir, ResolveReviewBoardsDir(parser));
  const std::string state_file_str =
      parser.GetString("state-file").value_or("");
  std::string effective_since = parser.GetString("since").value_or("");
  if (effective_since.empty() && !state_file_str.empty()) {
    ASSIGN_OR_RETURN(effective_since,
                     core::ReadReviewFeedbackWatermark(state_file_str));
  }

  ASSIGN_OR_RETURN(const core::ReviewBoardFeedbackCollection collection,
                   core::CollectReviewBoardFeedback(dir, effective_since));

  const bool mark_seen = parser.HasFlag("mark-seen");
  std::string watermark_written;
  if (mark_seen) {
    watermark_written = !collection.newest_at.empty()
                            ? collection.newest_at
                            : core::CurrentUtcTimestampIso();
    RETURN_IF_ERROR(core::WriteReviewFeedbackWatermark(
        state_file_str, watermark_written,
        static_cast<int>(collection.records.size())));
  }

  formatter.AddField("dir", dir.string());
  formatter.AddField("since", effective_since);
  formatter.AddField("newest_at", collection.newest_at);
  formatter.AddField("state_file", state_file_str);
  formatter.AddField("marked_seen", mark_seen);
  if (mark_seen) {
    formatter.AddField("watermark_written", watermark_written);
  }
  formatter.AddField("count", static_cast<int>(collection.records.size()));

  json records_json = json::array();
  std::string text_lines;
  for (const auto& rec : collection.records) {
    const json answers_obj = json::parse(rec.latest_answers_json, nullptr,
                                         /*allow_exceptions=*/false);
    records_json.push_back({
        {"id", rec.id},
        {"status", rec.status},
        {"decision", rec.latest_decision},
        {"answers", answers_obj.is_discarded() ? json::object() : answers_obj},
        {"comment", rec.latest_comment},
        {"at", rec.latest_at},
        {"new_entry_count", rec.new_entry_count},
        {"feedback_path", rec.feedback_path},
    });
    text_lines +=
        absl::StrFormat("  %s\tdecision=%s\tanswers=%s\tcomment=%s\n", rec.id,
                        rec.latest_decision, rec.latest_answers_json,
                        json(rec.latest_comment).dump());
  }
  formatter.AddRawJsonField("records", records_json.dump());
  if (!text_lines.empty()) {
    formatter.AddRawText("  records:\n" + text_lines);
  }

  formatter.BeginArray("warnings");
  for (const auto& w : collection.warnings) {
    formatter.AddArrayItem(w);
  }
  formatter.EndArray();
  return absl::OkStatus();
}

// ============================================================================
// proposal-list
// ============================================================================

resources::CommandHandler::Descriptor ProposalListCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Proposal List";
  desc.summary =
      "Scan review boards and proposal packets (live overworld, landing "
      "requests, plan agent updates) into one unified sorted list.";
  desc.entries = {
      {"--project", "Path to a .yaze project descriptor", ""},
      {"--dir", "Path to proposals directory (overrides project)", ""},
      {"--review-dir", "Path to review_boards directory (overrides project)",
       ""},
      {"--waiting-only", "Return only items currently waiting on the user", ""},
      {"--queue", "List the persistent project proposal inbox", ""},
  };
  return desc;
}

absl::Status ProposalListCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const bool has_project = parser.GetString("project").has_value() &&
                           !parser.GetString("project")->empty();
  const bool has_dir =
      parser.GetString("dir").has_value() && !parser.GetString("dir")->empty();
  const bool has_review_dir = parser.GetString("review-dir").has_value() &&
                              !parser.GetString("review-dir")->empty();
  if (parser.HasFlag("queue") && (has_review_dir || has_project == has_dir)) {
    return absl::InvalidArgumentError(
        "proposal-list --queue takes exactly one of --project or --dir");
  }
  if (!has_project && !has_dir && !has_review_dir) {
    return absl::InvalidArgumentError(
        "proposal-list: pass at least one of --project, --dir, or "
        "--review-dir");
  }
  return absl::OkStatus();
}

absl::Status ProposalListCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (parser.HasFlag("queue"))
    return ListQueuedProposals(parser, formatter);
  fs::path review_dir;
  fs::path proposals_dir;
  if (auto project_path = parser.GetString("project");
      project_path.has_value() && !project_path->empty()) {
    project::YazeProject project;
    RETURN_IF_ERROR(project.Open(*project_path));
    if (const std::string r = project.ReviewBoardsDirectoryPath(); !r.empty()) {
      review_dir = r;
    }
    if (const std::string p = project.ProposalsDirectoryPath(); !p.empty()) {
      proposals_dir = p;
    }
  }
  if (auto explicit_dir = parser.GetString("dir");
      explicit_dir.has_value() && !explicit_dir->empty()) {
    proposals_dir = *explicit_dir;
  }
  if (auto explicit_review = parser.GetString("review-dir");
      explicit_review.has_value() && !explicit_review->empty()) {
    review_dir = *explicit_review;
  }

  const core::UnifiedProposalScan scan =
      core::ScanUnifiedProposals(review_dir, proposals_dir);
  const bool waiting_only = parser.HasFlag("waiting-only");

  int waiting_count = 0;
  std::vector<const core::UnifiedProposalEntry*> selected;
  for (const auto& entry : scan.proposals) {
    if (entry.waiting_on_user) {
      ++waiting_count;
    }
    if (!waiting_only || entry.waiting_on_user) {
      selected.push_back(&entry);
    }
  }

  formatter.AddField("review_dir", review_dir.string());
  formatter.AddField("proposals_dir", proposals_dir.string());
  formatter.AddField("waiting_only", waiting_only);
  formatter.AddField("total_count", static_cast<int>(scan.proposals.size()));
  formatter.AddField("waiting_count", waiting_count);
  formatter.AddField("returned_count", static_cast<int>(selected.size()));

  json proposals_json = json::array();
  std::string text_lines;
  for (const auto* e : selected) {
    const char* kind_name = core::UnifiedProposalKindName(e->kind);
    proposals_json.push_back({
        {"kind", kind_name},
        {"id", e->id},
        {"title", e->title},
        {"author", e->author},
        {"summary", e->summary},
        {"status", e->status},
        {"priority", e->priority},
        {"created_at", e->created_at},
        {"target", e->target},
        {"packet_path", e->packet_path},
        {"feedback_path", e->feedback_path},
        {"waiting_on_user", e->waiting_on_user},
    });
    text_lines += absl::StrFormat("  [%-7s] %-18s %-22s %s (%s)\n",
                                  e->waiting_on_user ? "WAITING" : "DONE",
                                  kind_name, e->id, e->title, e->status);
  }
  formatter.AddRawJsonField("proposals", proposals_json.dump());
  if (!text_lines.empty()) {
    formatter.AddRawText("  proposals:\n" + text_lines);
  }

  formatter.BeginArray("errors");
  for (const auto& err : scan.errors) {
    formatter.AddArrayItem(err);
  }
  formatter.EndArray();
  return absl::OkStatus();
}

// ============================================================================
// proposal-offer
// ============================================================================

resources::CommandHandler::Descriptor ProposalOfferCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Proposal Offer";
  desc.summary =
      "Validate a proposal packet (overworld live proposal, landing request, "
      "or plan agent update), stage it atomically into a proposals folder, "
      "and optionally offer live proposals to a running editor over HTTP.";
  desc.entries = {
      {"--packet", "Path to a proposal packet or prepared Workbench directory",
       ""},
      {"--queue", "Add to the project inbox without contacting an editor", ""},
      {"--private-rom", "Queue a private ROM for three-way comparison", ""},
      {"--base-rom", "Original ROM from which the private copy was made", ""},
      {"--id", "Queue ID for a packet without its own ID", ""},
      {"--title", "Title to display in the inbox", ""},
      {"--summary", "Short description for the reviewer", ""},
      {"--author", "Author or agent that prepared the proposal", ""},
      {"--branch", "Source branch for the proposal", ""},
      {"--copy-packet",
       "Copy offered packet into <proposals_dir>/packets/<id>/r<N>/", ""},
      {"--meta-json",
       "Extension metadata JSON object or file path to store on the queue row",
       ""},
      {"--project", "Path to a .yaze project; uses its proposals directory",
       ""},
      {"--proposals-dir", "Target directory to stage the packet into", ""},
      {"--port", "Loopback editor control HTTP port for live offers", ""},
      {"--stage-only", "Validate and stage on disk without calling HTTP", ""},
  };
  return desc;
}

absl::Status ProposalOfferCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto packet = parser.GetString("packet");
  const bool queue = parser.HasFlag("queue");
  const bool private_rom = parser.GetString("private-rom").has_value();
  const bool base_rom = parser.GetString("base-rom").has_value();
  if (private_rom || base_rom) {
    if (!queue || packet || !private_rom || !base_rom) {
      return absl::InvalidArgumentError(
          "Queue a private ROM with --queue --base-rom PATH --private-rom "
          "PATH");
    }
  } else if (!packet.has_value() || packet->empty()) {
    return absl::InvalidArgumentError("proposal-offer: --packet is required");
  }
  const bool has_project = parser.GetString("project").has_value() &&
                           !parser.GetString("project")->empty();
  const bool has_dir = parser.GetString("proposals-dir").has_value() &&
                       !parser.GetString("proposals-dir")->empty();
  const bool has_port = parser.GetString("port").has_value() &&
                        !parser.GetString("port")->empty();
  if (queue && (has_port || (!has_project && !has_dir) ||
                parser.HasFlag("stage-only"))) {
    return absl::InvalidArgumentError(
        "--queue takes --project or --proposals-dir and runs offline");
  }
  if (has_project && has_dir) {
    return absl::InvalidArgumentError(
        "proposal-offer: pass at most one of --project or --proposals-dir");
  }
  if (!has_project && !has_dir && !has_port) {
    return absl::InvalidArgumentError(
        "proposal-offer: specify --project, --proposals-dir, or --port");
  }
  if (has_port) {
    ASSIGN_OR_RETURN(const int port, parser.GetInt("port"));
    if (port < 1 || port > 65535) {
      return absl::InvalidArgumentError(
          "proposal-offer: --port must be in 1..65535");
    }
  }
  return absl::OkStatus();
}

absl::Status ProposalOfferCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (parser.HasFlag("queue"))
    return EnqueueProposal(parser, formatter);
  const fs::path source_packet(*parser.GetString("packet"));
  ASSIGN_OR_RETURN(const std::string bytes, ReadBinaryFileBytes(source_packet));
  ASSIGN_OR_RETURN(
      const core::ValidatedProposalPacket validated,
      core::ValidateProposalPacket(bytes, source_packet.stem().string()));

  const bool stage_only = parser.HasFlag("stage-only");
  fs::path proposals_dir;
  if (auto dir = parser.GetString("proposals-dir");
      dir.has_value() && !dir->empty()) {
    proposals_dir = *dir;
  } else if (auto proj = parser.GetString("project");
             proj.has_value() && !proj->empty()) {
    project::YazeProject project;
    RETURN_IF_ERROR(project.Open(*proj));
    const std::string resolved = project.ProposalsDirectoryPath();
    if (resolved.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Project %s has no [planning] proposals_dir or [workspace] "
          "proposal_folder",
          project.filepath));
    }
    proposals_dir = resolved;
  }

  bool staged = false;
  fs::path effective_packet_path = source_packet;
  if (!proposals_dir.empty()) {
    RETURN_IF_ERROR(StagePacketAtomically(source_packet, bytes, validated,
                                          proposals_dir,
                                          &effective_packet_path));
    staged = true;
  }

  formatter.AddField("kind", core::UnifiedProposalKindName(validated.kind));
  formatter.AddField("schema", validated.schema);
  formatter.AddField("id", validated.id);
  formatter.AddField("title", validated.title);
  formatter.AddField("sha256", validated.sha256);
  formatter.AddField("staged", staged);
  formatter.AddField("staged_path",
                     staged ? effective_packet_path.string() : "");
  formatter.AddField("stage_only", stage_only);

  const bool has_port = parser.GetString("port").has_value() &&
                        !parser.GetString("port")->empty();
  if (!has_port || stage_only) {
    formatter.AddField("live_offered", false);
    return absl::OkStatus();
  }

  ASSIGN_OR_RETURN(const int port, parser.GetInt("port"));
  formatter.AddField("port", port);

  if (validated.kind != core::UnifiedProposalKind::kLiveOverworld &&
      validated.kind != core::UnifiedProposalKind::kActor) {
    formatter.AddField("live_offered", false);
    formatter.AddField("live_offer_skipped", true);
    formatter.AddField("live_offer_reason",
                       "HTTP editor control offer only applies to "
                       "overworld and character proposals");
    return absl::OkStatus();
  }

#if defined(YAZE_REVIEW_PROPOSAL_HAS_HTTPLIB)
  const LiveOfferOutcome outcome =
      OfferLiveProposalOverHttp(port, effective_packet_path, validated.sha256);
  formatter.AddField("live_offered", outcome.offered);
  formatter.AddField("live_http_status", outcome.http_status);
  if (!outcome.error.empty()) {
    formatter.AddField("live_error", outcome.error);
    return absl::UnavailableError(outcome.error);
  }
  return absl::OkStatus();
#else
  formatter.AddField("live_offered", false);
  return absl::UnimplementedError(
      "Live HTTP proposal offer is not available in this build");
#endif
}

// ============================================================================
// proposal-state
// ============================================================================

resources::CommandHandler::Descriptor ProposalStateCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Proposal State";
  desc.summary =
      "Transition a queued proposal state (queued, in_review, later, "
      "applied, landed, dismissed) with optional landed commit metadata.";
  desc.entries = {
      {"--project", "Path to a .yaze project descriptor", ""},
      {"--proposals-dir", "Path to proposals directory (overrides project)",
       ""},
      {"--kind",
       "Proposal kind (workbench, dungeon, overworld, actor, private_rom)", ""},
      {"--id", "Proposal ID", ""},
      {"--state",
       "Target state (queued, in_review, later, applied, landed, dismissed)",
       ""},
      {"--expected-sha256", "Expected revision SHA-256 guard", ""},
      {"--commit", "Optional landed commit SHA to attach under landed.commit",
       ""},
      {"--note", "Optional transition note", ""},
  };
  return desc;
}

absl::Status ProposalStateCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const bool has_project = parser.GetString("project").has_value() &&
                           !parser.GetString("project")->empty();
  const bool has_dir = parser.GetString("proposals-dir").has_value() &&
                       !parser.GetString("proposals-dir")->empty();
  if (has_project == has_dir) {
    return absl::InvalidArgumentError(
        "proposal-state: pass exactly one of --project or --proposals-dir");
  }
  if (!parser.GetString("kind").has_value() ||
      parser.GetString("kind")->empty()) {
    return absl::InvalidArgumentError("proposal-state: --kind is required");
  }
  if (!parser.GetString("id").has_value() || parser.GetString("id")->empty()) {
    return absl::InvalidArgumentError("proposal-state: --id is required");
  }
  const auto state = parser.GetString("state");
  if (!state.has_value() || state->empty()) {
    return absl::InvalidArgumentError("proposal-state: --state is required");
  }
  return core::ParseProposalQueueState(*state).status();
}

absl::Status ProposalStateCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const auto dir, QueueDirectory(parser, "proposals-dir"));
  const std::string kind = *parser.GetString("kind");
  const std::string id = *parser.GetString("id");
  ASSIGN_OR_RETURN(const auto next_state,
                   core::ParseProposalQueueState(*parser.GetString("state")));
  const std::string expected_sha =
      parser.GetString("expected-sha256").value_or("");
  const std::string commit = parser.GetString("commit").value_or("");
  const std::string note = parser.GetString("note").value_or("");

  std::string extra_merge_json;
  if (next_state == core::ProposalQueueState::kLanded || !commit.empty() ||
      !note.empty()) {
    json merge = json::object();
    if (next_state == core::ProposalQueueState::kLanded || !commit.empty()) {
      json landed = {
          {"at", absl::FormatTime(absl::RFC3339_full, absl::Now(),
                                  absl::UTCTimeZone())},
      };
      if (!commit.empty())
        landed["commit"] = commit;
      if (!note.empty())
        landed["note"] = note;
      merge["landed"] = std::move(landed);
    } else if (!note.empty()) {
      merge["state_note"] = note;
    }
    extra_merge_json = merge.dump();
  }

  ASSIGN_OR_RETURN(const auto updated,
                   core::SetProposalQueueState(dir, kind, id, next_state,
                                               expected_sha, extra_merge_json));
  formatter.AddField("id", updated.id);
  formatter.AddField("kind", updated.kind);
  formatter.AddField("status",
                     std::string(core::ProposalQueueStateName(updated.state)));
  formatter.AddField("revision", updated.revision);
  formatter.AddField("sha256", updated.revision_sha256);
  formatter.AddField("proposals_dir", dir.string());
  if (!updated.extra_json.empty()) {
    auto ext = json::parse(updated.extra_json, nullptr, false);
    if (ext.is_object() && ext.contains("landed")) {
      formatter.AddRawJsonField("landed", ext["landed"].dump());
    }
  }
  return absl::OkStatus();
}

// ============================================================================
// proposal-open
// ============================================================================

namespace {

std::string ResolveProposalOpenPacketArg(
    const resources::ArgumentParser& parser) {
  if (auto p = parser.GetString("packet"); p.has_value() && !p->empty()) {
    return *p;
  }
  if (auto p = parser.GetString("proposal"); p.has_value() && !p->empty()) {
    return *p;
  }
  const auto positional = parser.GetPositional();
  if (!positional.empty() && !positional[0].empty()) {
    return positional[0];
  }
  return "";
}

std::string DetectProposalControlCommand(const fs::path& abs_packet,
                                         std::string* out_sha256) {
  std::error_code ec;
  fs::path inspect_file = abs_packet;
  if (fs::is_directory(abs_packet, ec)) {
    const fs::path manifest = abs_packet / "proposal.json";
    if (fs::is_regular_file(manifest, ec)) {
      inspect_file = manifest;
    } else {
      return "proposal.open_draft";
    }
  }
  if (!fs::is_regular_file(inspect_file, ec)) {
    return "proposal.open_draft";
  }
  std::ifstream in(inspect_file, std::ios::binary);
  if (!in.is_open()) {
    return "proposal.open_draft";
  }
  std::string content((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
  if (out_sha256) {
    *out_sha256 = core::ComputeSourceArtifactSha256(content);
  }
  const json doc = json::parse(content, nullptr, /*allow_exceptions=*/false);
  if (!doc.is_object()) {
    return "proposal.open_draft";
  }
  const std::string schema = doc.value("schema", "");
  const std::string format = doc.value("format", "");
  if (schema == "yaze-dungeon-proposal-overlay" ||
      format == "yaze-dungeon-proposal-overlay") {
    return "proposal.load";
  }
  if (schema == "yaze.overworld_live_proposal.v1" ||
      schema == "yaze.overworld_live_proposal.v2" ||
      schema == "yaze.actor_proposal.v1") {
    return "proposal.offer";
  }
  return "proposal.open_draft";
}

std::optional<int> ParseProposalIntOrHex(const json& value) {
  if (value.is_number_integer()) {
    return value.get<int>();
  }
  if (!value.is_string()) {
    return std::nullopt;
  }
  std::string raw =
      std::string(absl::StripAsciiWhitespace(value.get<std::string>()));
  if (raw.empty()) {
    return std::nullopt;
  }
  int base = 10;
  if (raw[0] == '$') {
    raw.erase(raw.begin());
    base = 16;
  } else if (absl::StartsWithIgnoreCase(raw, "0x")) {
    raw.erase(0, 2);
    base = 16;
  }
  try {
    size_t consumed = 0;
    const int parsed = std::stoi(raw, &consumed, base);
    if (consumed == raw.size()) {
      return parsed;
    }
  } catch (...) {}
  return std::nullopt;
}

std::vector<std::string> BuildColdFallbackAppArgs(
    const std::string& packet_path, const std::string& project_path,
    std::string* out_fallback_mode) {
  auto set_mode = [&](const char* mode) {
    if (out_fallback_mode) {
      *out_fallback_mode = mode;
    }
  };
  std::error_code ec;
  fs::path inspect_file(packet_path);
  if (fs::is_directory(inspect_file, ec)) {
    const fs::path manifest = inspect_file / "proposal.json";
    if (fs::is_regular_file(manifest, ec)) {
      inspect_file = manifest;
    }
  }
  std::optional<json> doc;
  if (fs::is_regular_file(inspect_file, ec)) {
    std::ifstream in(inspect_file, std::ios::binary);
    if (in.is_open()) {
      std::string content((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
      const json parsed =
          json::parse(content, nullptr, /*allow_exceptions=*/false);
      if (parsed.is_object()) {
        doc = parsed;
      }
    }
  }

  const std::string schema =
      doc ? doc->value("schema", std::string()) : std::string();
  const std::string format =
      doc ? doc->value("format", std::string()) : std::string();

  // Only `yaze.proposal-workbench.v1` is valid for yaze's `--proposal=` flag.
  // Passing non-workbench packets to `--proposal=` or passing `--project=`
  // (unknown flag; yaze uses `--rom_file=`) aborts cold launch.
  if (schema == "yaze.proposal-workbench.v1") {
    set_mode("proposal_workbench");
    return {"--proposal=" + packet_path};
  }

  std::vector<std::string> args;
  if (!project_path.empty()) {
    args.push_back("--rom_file=" + project_path);
  }

  if (schema == "yaze-dungeon-proposal-overlay" ||
      format == "yaze-dungeon-proposal-overlay") {
    set_mode("scene_overlay_fallback");
    args.push_back("--editor=Dungeon");
    std::vector<int> rooms;
    if (doc && doc->contains("rooms") && (*doc)["rooms"].is_array()) {
      for (const auto& entry : (*doc)["rooms"]) {
        std::optional<int> room_id;
        if (entry.is_object() && entry.contains("room")) {
          room_id = ParseProposalIntOrHex(entry["room"]);
        } else {
          room_id = ParseProposalIntOrHex(entry);
        }
        if (room_id.has_value() && *room_id >= 0 && *room_id < 0x150 &&
            std::find(rooms.begin(), rooms.end(), *room_id) == rooms.end()) {
          rooms.push_back(*room_id);
          if (rooms.size() == 4) {
            break;
          }
        }
      }
    }
    if (rooms.size() == 1) {
      args.push_back("--room=" + std::to_string(rooms[0]));
    } else if (rooms.size() > 1) {
      std::string joined;
      for (size_t i = 0; i < rooms.size(); ++i) {
        if (i > 0)
          joined += ',';
        joined += std::to_string(rooms[i]);
      }
      args.push_back("--rooms=" + joined);
    }
    args.push_back("--open_panels=dungeon.workbench");
    return args;
  }

  if (schema == "yaze.overworld_live_proposal.v1" ||
      schema == "yaze.overworld_live_proposal.v2") {
    set_mode("scene_live_overworld_fallback");
    args.push_back("--editor=Overworld");
    if (doc && doc->contains("map_id")) {
      if (const auto map_id = ParseProposalIntOrHex((*doc)["map_id"]);
          map_id.has_value() && *map_id >= 0) {
        args.push_back("--map=" + std::to_string(*map_id));
      }
    }
    args.push_back("--open_panels=overworld.proposals");
    return args;
  }

  if (schema == "yaze.actor_proposal.v1") {
    set_mode("scene_actor_fallback");
    const std::string domain = doc->value("domain", std::string());
    const auto target = doc->contains("target")
                            ? ParseProposalIntOrHex((*doc)["target"])
                            : std::nullopt;
    if (domain == "overworld") {
      args.push_back("--editor=Overworld");
      if (target.has_value() && *target >= 0) {
        args.push_back("--map=" + std::to_string(*target));
      }
    } else {
      args.push_back("--editor=Dungeon");
      if (target.has_value() && *target >= 0) {
        args.push_back("--room=" + std::to_string(*target));
      }
    }
    args.push_back("--open_panels=proposal.workbench");
    return args;
  }

  set_mode("project_fallback");
  return args;
}

std::string ResolveDefaultYazeAppTarget() {
  std::error_code ec;
  const auto exe_path_or = ::yaze::util::PlatformPaths::GetExecutablePath();
  const fs::path exe_dir =
      exe_path_or.ok() ? exe_path_or->parent_path() : fs::path{};
#if defined(__APPLE__)
  std::vector<fs::path> candidates;
  if (!exe_dir.empty()) {
    candidates.push_back(exe_dir / "yaze.app");
    candidates.push_back(exe_dir / "Yaze.app");
    candidates.push_back(exe_dir.parent_path() / "yaze.app");
    candidates.push_back(exe_dir.parent_path() / "Yaze.app");
  }
  const fs::path home = ::yaze::util::PlatformPaths::GetHomeDirectory();
  if (!home.empty()) {
    candidates.push_back(home / "Applications" / "yaze" / "builds" /
                         "mac-main" / "latest" / "yaze.app");
    candidates.push_back(home / "Applications" / "yaze.app");
    candidates.push_back(home / "Applications" / "Yaze.app");
  }
  candidates.push_back("/Applications/yaze.app");
  candidates.push_back("/Applications/Yaze.app");
  for (const auto& candidate : candidates) {
    if (fs::exists(candidate, ec)) {
      return candidate.string();
    }
  }
  return "yaze";
#elif defined(_WIN32)
  if (!exe_dir.empty()) {
    const fs::path candidate = exe_dir / "yaze.exe";
    if (fs::is_regular_file(candidate, ec)) {
      return candidate.string();
    }
  }
  return "yaze.exe";
#else
  if (!exe_dir.empty()) {
    const fs::path candidate = exe_dir / "yaze";
    if (fs::is_regular_file(candidate, ec)) {
      return candidate.string();
    }
  }
  return "yaze";
#endif
}

absl::StatusOr<std::string> DefaultHttpPost(
    int port, const std::string& path, const std::string& json_body,
    const std::vector<std::pair<std::string, std::string>>& headers,
    bool opening_workbench = false) {
#if defined(YAZE_REVIEW_PROPOSAL_HAS_HTTPLIB)
  httplib::Client client("127.0.0.1", port);
  client.set_connection_timeout(2, 0);
  // Opening a portable draft validates the complete baseline before replying.
  client.set_read_timeout(opening_workbench ? 45 : 5, 0);
  client.set_write_timeout(5, 0);

  httplib::Headers req_headers;
  for (const auto& [k, v] : headers) {
    req_headers.emplace(k, v);
  }
  auto res = client.Post(path, req_headers, json_body, "application/json");
  // Startup can occupy the first editor frame past its five-second queue
  // deadline. Retry once only when the editor confirms it cancelled the
  // queued open. A read timeout can mean the open already executed.
  if (opening_workbench && res && res->status == 504) {
    const auto body = json::parse(res->body, nullptr, false);
    if (body.is_object() &&
        body.value("protocol", json()) == "yaze-editor-control/v1" &&
        body.value("status", json()) == "error" &&
        body.value("error", json()) ==
            "Editor did not process the command; cancelled without execution") {
      res = client.Post(path, req_headers, json_body, "application/json");
    }
  }
  if (!res) {
    if (opening_workbench && res.error() == httplib::Error::Read) {
      return absl::DeadlineExceededError(
          "The editor did not reply to the proposal open request");
    }
    return absl::UnavailableError(
        absl::StrFormat("Editor control unreachable at 127.0.0.1:%d (%s)", port,
                        httplib::to_string(res.error())));
  }
  if (res->status >= 200 && res->status < 300) {
    return res->body;
  }
  const std::string detail =
      absl::StrFormat("Editor control HTTP %d: %s", res->status, res->body);
  if (res->status == 409) {
    return absl::AbortedError(detail);
  }
  if (res->status == 400) {
    return absl::InvalidArgumentError(detail);
  }
  return absl::FailedPreconditionError(detail);
#else
  (void)port;
  (void)path;
  (void)json_body;
  (void)headers;
  (void)opening_workbench;
  return absl::UnimplementedError("HTTP support is not built into z3ed");
#endif
}

bool DefaultIsYazeRunning(const std::string& app_path) {
#ifdef _WIN32
  (void)app_path;
  HANDLE mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\YazeSingleInstance");
  if (mutex != nullptr) {
    CloseHandle(mutex);
    return true;
  }
  return false;
#else
  std::string proc_name = "yaze";
  if (!app_path.empty()) {
    std::string stem = fs::path(app_path).stem().string();
    if (!stem.empty() && stem != "open") {
      proc_name = stem;
    }
  }
  const pid_t pid = fork();
  if (pid < 0) {
    return false;
  }
  if (pid == 0) {
    const int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      dup2(devnull, STDERR_FILENO);
      if (devnull > STDERR_FILENO) {
        close(devnull);
      }
    }
    const char* argv[] = {"pgrep", "-x", proc_name.c_str(), nullptr};
    execvp("pgrep", const_cast<char* const*>(argv));
    _exit(127);
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0) {
    return false;
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

ProposalOpenLaunchResult DefaultLaunchBackground(
    const ProposalOpenLaunchSpec& spec) {
  ProposalOpenLaunchResult result;
#ifdef _WIN32
  auto to_wide = [](const std::string& utf8) -> std::wstring {
    if (utf8.empty()) {
      return {};
    }
    const int needed =
        MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (needed <= 0) {
      return {};
    }
    std::wstring wide(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), needed);
    return wide;
  };
  auto quote_arg = [&](const std::string& arg) -> std::wstring {
    std::wstring w = to_wide(arg);
    std::wstring out = L"\"";
    for (wchar_t ch : w) {
      if (ch == L'"') {
        out += L"\\\"";
      } else {
        out.push_back(ch);
      }
    }
    out += L"\"";
    return out;
  };
  std::wstring cmdline = quote_arg(spec.executable);
  for (const auto& arg : spec.args) {
    cmdline += L" ";
    cmdline += quote_arg(arg);
  }
  STARTUPINFOW si{};
  si.cb = sizeof(si);
#ifdef SW_SHOWNOACTIVATE
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_SHOWNOACTIVATE;
#endif
  PROCESS_INFORMATION pi{};
  const DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP;
  if (!CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, FALSE, flags,
                      nullptr, nullptr, &si, &pi)) {
    result.error = "CreateProcessW failed to launch yaze";
    return result;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  result.launched = true;
  result.method = "detached_create_process";
  return result;
#else
  std::vector<std::string> argv_storage;
  argv_storage.push_back(spec.executable);
  argv_storage.insert(argv_storage.end(), spec.args.begin(), spec.args.end());
  std::vector<char*> argv;
  argv.reserve(argv_storage.size() + 1);
  for (auto& s : argv_storage) {
    argv.push_back(s.data());
  }
  argv.push_back(nullptr);

  const bool is_macos_open =
      (spec.executable == "/usr/bin/open" || spec.executable == "open");
  if (is_macos_open) {
    const pid_t pid = fork();
    if (pid < 0) {
      result.error = "fork() failed while invoking open -g -a";
      return result;
    }
    if (pid == 0) {
      const int devnull = open("/dev/null", O_RDWR);
      if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) {
          close(devnull);
        }
      }
      execvp(spec.executable.c_str(), argv.data());
      _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0) {
      result.error = "open -g -a exited with failure";
      return result;
    }
    result.launched = true;
    result.method = "open -g -a";
    return result;
  }

  // Double-fork so detached process is reparented cleanly without blocking or
  // leaving a zombie in z3ed.
  const pid_t first = fork();
  if (first < 0) {
    result.error = "fork() failed while launching detached yaze";
    return result;
  }
  if (first == 0) {
    (void)setsid();
    const pid_t second = fork();
    if (second < 0) {
      _exit(127);
    }
    if (second > 0) {
      _exit(0);
    }
    const int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      dup2(devnull, STDERR_FILENO);
      if (devnull > STDERR_FILENO) {
        close(devnull);
      }
    }
    for (const auto& [k, v] : spec.env) {
      setenv(k.c_str(), v.c_str(), 1);
    }
    execvp(spec.executable.c_str(), argv.data());
    _exit(127);
  }
  int status = 0;
  if (waitpid(first, &status, 0) < 0 || !WIFEXITED(status) ||
      WEXITSTATUS(status) != 0) {
    result.error = "Detached child spawn failed";
    return result;
  }
  result.launched = true;
  result.method = "detached";
  return result;
#endif
}

}  // namespace

ProposalOpenLaunchSpec ProposalOpenCommandHandler::BuildBackgroundLaunchSpec(
    const std::string& app_path, const std::string& packet_path,
    const std::string& project_path) {
  ProposalOpenLaunchSpec spec;
  spec.background = true;
  spec.single_instance = true;
  const std::string target =
      app_path.empty() ? ResolveDefaultYazeAppTarget() : app_path;
  const std::vector<std::string> app_args =
      BuildColdFallbackAppArgs(packet_path, project_path, nullptr);

#if defined(__APPLE__)
  const bool target_is_bundle_or_name =
      absl::EndsWith(target, ".app") || (target.find('/') == std::string::npos);
  if (target_is_bundle_or_name) {
    spec.executable = "/usr/bin/open";
    spec.args = {"-g", "-a", target, "--env", "SDL_MAC_BACKGROUND_APP=1"};
    if (!app_args.empty()) {
      spec.args.push_back("--args");
      spec.args.insert(spec.args.end(), app_args.begin(), app_args.end());
    }
    return spec;
  }
#endif

  spec.executable = target;
  spec.args = app_args;
  spec.env = {{"SDL_MAC_BACKGROUND_APP", "1"},
              {"SDL_VIDEO_MINIMIZE_ON_FOCUS_LOSS", "0"}};
  return spec;
}

resources::CommandHandler::Descriptor ProposalOpenCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Proposal Open";
  desc.summary =
      "Open a proposal packet or workbench draft in a running yaze editor over "
      "HTTP editor control, or launch yaze in the background without stealing "
      "focus when unreachable. With --id it opens a queued entry of any kind, "
      "including private_rom, and never launches yaze.";
  desc.entries = {
      {"--id", "Queued proposal id; needs --project and a running editor", ""},
      {"--kind", "Proposal kind, needed only when two kinds share the id", ""},
      {"--packet", "Path to a proposal packet file or directory", ""},
      {"--proposal", "Alias for --packet", ""},
      {"--port", "Loopback editor control HTTP port (default 8080)", ""},
      {"--project", "Optional .yaze project path for background launch", ""},
      {"--app-path", "Optional yaze app bundle or executable override", ""},
      {"--no-launch",
       "Fail instead of spawning background yaze when editor control is "
       "unreachable",
       ""},
  };
  return desc;
}

absl::Status ProposalOpenCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const bool has_packet = !ResolveProposalOpenPacketArg(parser).empty();
  if (const auto id = parser.GetString("id")) {
    if (id->empty())
      return absl::InvalidArgumentError("proposal-open: --id is empty");
    if (has_packet) {
      return absl::InvalidArgumentError(
          "proposal-open: use --id or a packet path, not both");
    }
    if (parser.GetString("project").value_or("").empty()) {
      return absl::InvalidArgumentError("proposal-open: --id needs --project");
    }
  } else if (!has_packet) {
    return absl::InvalidArgumentError(
        "proposal-open: --id or --packet (or positional path) is required");
  }
  if (auto port_arg = parser.GetString("port");
      port_arg.has_value() && !port_arg->empty()) {
    ASSIGN_OR_RETURN(const int port, parser.GetInt("port"));
    if (port <= 0 || port > 65535) {
      return absl::InvalidArgumentError(
          "proposal-open: --port must be in 1..65535");
    }
  }
  return absl::OkStatus();
}

absl::Status ProposalOpenCommandHandler::OpenQueued(
    const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  project::YazeProject project;
  RETURN_IF_ERROR(project.Open(*parser.GetString("project")));
  ASSIGN_OR_RETURN(
      const auto queue,
      core::LoadProposalQueue(core::ProposalQueueDirectory(project)));
  ASSIGN_OR_RETURN(
      const auto entry,
      core::FindQueuedProposal(queue, *parser.GetString("id"),
                               parser.GetString("kind").value_or("")));
  if (entry.kind == "private_rom")
    RETURN_IF_ERROR(CheckPrivateRomFiles(entry));
  int port = 8080;
  if (!parser.GetString("port").value_or("").empty()) {
    ASSIGN_OR_RETURN(port, parser.GetInt("port"));
  }
  std::error_code ec;
  const auto project_path = fs::absolute(project.filepath, ec);
  const json body = {
      {"command", "proposal.open_queued"},
      {"id", entry.id},
      {"kind", entry.kind},
      {"project", (ec ? fs::path(project.filepath) : project_path).string()},
  };
  const std::vector<std::pair<std::string, std::string>> headers = {
      {"X-Yaze-Control", "1"},
  };
  const std::string path = "/api/v1/editor/control";
  const auto response = http_post_
                            ? http_post_(port, path, body.dump(), headers)
                            : DefaultHttpPost(port, path, body.dump(), headers,
                                              /*opening_workbench=*/true);
  if (absl::IsUnavailable(response.status())) {
    return absl::UnavailableError(absl::StrFormat(
        "%s. Open the project in yaze first%s", response.status().message(),
        entry.kind == "private_rom"
            ? ", or use proposal-preview to get pictures without it"
            : ""));
  }
  RETURN_IF_ERROR(response.status());
  formatter.AddField("opened", true);
  formatter.AddField("transport", "http_control");
  formatter.AddField("command", "proposal.open_queued");
  formatter.AddField("id", entry.id);
  formatter.AddField("kind", entry.kind);
  formatter.AddField("title", entry.title);
  formatter.AddField("port", port);
  formatter.AddField("launched", false);
  const json parsed = json::parse(*response, nullptr, false);
  if (!parsed.is_discarded())
    formatter.AddRawJsonField("response", parsed.dump());
  else if (!response->empty())
    formatter.AddField("response_body", *response);
  return absl::OkStatus();
}

absl::Status ProposalOpenCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (parser.GetString("id"))
    return OpenQueued(parser, formatter);
  const std::string raw_packet = ResolveProposalOpenPacketArg(parser);
  std::error_code ec;
  fs::path packet_path(raw_packet);
  if (!fs::exists(packet_path, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("Proposal packet not found: %s", raw_packet));
  }
  const fs::path canonical_packet = fs::weakly_canonical(packet_path, ec);
  const std::string abs_packet =
      (ec ? fs::absolute(packet_path) : canonical_packet).string();

  std::string abs_project;
  if (auto project_arg = parser.GetString("project");
      project_arg.has_value() && !project_arg->empty()) {
    fs::path p(*project_arg);
    const fs::path canonical_proj = fs::weakly_canonical(p, ec);
    abs_project = (ec ? fs::absolute(p) : canonical_proj).string();
  }

  int port = 8080;
  if (auto port_arg = parser.GetString("port");
      port_arg.has_value() && !port_arg->empty()) {
    ASSIGN_OR_RETURN(port, parser.GetInt("port"));
  }
  const std::string app_path = parser.GetString("app-path").value_or("");
  const bool no_launch = parser.HasFlag("no-launch");

  std::string packet_sha256;
  const std::string command =
      DetectProposalControlCommand(abs_packet, &packet_sha256);

  HttpPostFn http_post = http_post_;
  if (!http_post) {
    http_post = [opening_workbench = command == "proposal.open_draft"](
                    int port, const std::string& path, const std::string& body,
                    const auto& headers) {
      return DefaultHttpPost(port, path, body, headers, opening_workbench);
    };
  }
  const std::vector<std::pair<std::string, std::string>> headers = {
      {"X-Yaze-Control", "1"},
  };

  absl::StatusOr<std::string> http_result;
  if (command == "proposal.offer") {
    auto status_res = http_post(port, "/api/v1/editor/control",
                                R"({"command":"status"})", headers);
    if (!status_res.ok()) {
      http_result = status_res.status();
    } else {
      const json status_doc =
          json::parse(*status_res, nullptr, /*allow_exceptions=*/false);
      if (status_doc.is_discarded() || !status_doc.is_object()) {
        return absl::InternalError(
            "Editor control status returned invalid JSON");
      }
      const json offer_body = {
          {"command", "proposal.offer"},
          {"path", abs_packet},
          {"proposal_sha256", packet_sha256},
          {"expected", BuildExpectedFromStatus(status_doc)},
      };
      http_result =
          http_post(port, "/api/v1/editor/control", offer_body.dump(), headers);
    }
  } else {
    const json control_body = {
        {"command", command},
        {"path", abs_packet},
    };
    http_result =
        http_post(port, "/api/v1/editor/control", control_body.dump(), headers);
  }

  if (http_result.ok()) {
    formatter.AddField("opened", true);
    formatter.AddField("transport", "http_control");
    formatter.AddField("command", command);
    formatter.AddField("packet", abs_packet);
    formatter.AddField("port", port);
    formatter.AddField("launched", false);
    const json parsed =
        json::parse(*http_result, nullptr, /*allow_exceptions=*/false);
    if (!parsed.is_discarded()) {
      formatter.AddRawJsonField("response", parsed.dump());
    } else if (!http_result->empty()) {
      formatter.AddField("response_body", *http_result);
    }
    return absl::OkStatus();
  }

  if (!absl::IsUnavailable(http_result.status())) {
    return http_result.status();
  }
  if (no_launch) {
    return http_result.status();
  }

  std::string cold_fallback_mode;
  BuildColdFallbackAppArgs(abs_packet, abs_project, &cold_fallback_mode);
  const ProposalOpenLaunchSpec spec =
      BuildBackgroundLaunchSpec(app_path, abs_packet, abs_project);
  const auto is_running = is_running_ ? is_running_ : DefaultIsYazeRunning;
  const bool uses_macos_open =
      (spec.executable == "/usr/bin/open" || spec.executable == "open");
  if (!uses_macos_open && is_running(app_path)) {
    formatter.AddField("opened", false);
    formatter.AddField("transport", "single_instance_guard");
    formatter.AddField("command", command);
    formatter.AddField("cold_fallback", cold_fallback_mode);
    formatter.AddField("packet", abs_packet);
    formatter.AddField("port", port);
    formatter.AddField("launched", false);
    formatter.AddField("reused_running_instance", true);
    formatter.AddField("method", "single_instance_guard");
    return absl::OkStatus();
  }

  const auto launch = launch_ ? launch_ : DefaultLaunchBackground;
  const ProposalOpenLaunchResult launch_result = launch(spec);
  if (!launch_result.launched && !launch_result.reused_running_instance) {
    return absl::InternalError(launch_result.error.empty()
                                   ? "Failed to launch yaze in background"
                                   : launch_result.error);
  }

  formatter.AddField("opened", launch_result.launched);
  formatter.AddField("transport", "background_launch");
  formatter.AddField("command", command);
  formatter.AddField("cold_fallback", cold_fallback_mode);
  formatter.AddField("packet", abs_packet);
  formatter.AddField("port", port);
  formatter.AddField("launched", launch_result.launched);
  formatter.AddField("reused_running_instance",
                     launch_result.reused_running_instance);
  formatter.AddField("executable", spec.executable);
  formatter.AddField("method", launch_result.method);
  return absl::OkStatus();
}

absl::Status EditorRoomReadCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const int port, parser.GetInt("port"));
  ASSIGN_OR_RETURN(const int room, parser.GetHex("room"));
  if (port < 1 || port > 65535 || room < 0) {
    return absl::InvalidArgumentError("Invalid editor port or room");
  }
  const json request = {{"command", "dungeon.room.read"}, {"room_id", room}};
  ASSIGN_OR_RETURN(const auto body,
                   DefaultHttpPost(port, "/api/v1/editor/control",
                                   request.dump(), {{"X-Yaze-Control", "1"}}));
  const auto response = json::parse(body, nullptr, false);
  if (!response.is_object() || response.value("status", "") != "ok" ||
      !response.contains("room_document") ||
      !response["room_document"].is_object() || !response.contains("state") ||
      !response["state"].is_object()) {
    return absl::DataLossError("Editor did not return a live room document");
  }
  formatter.BeginObject();
  formatter.AddRawJsonField("session", response["state"].dump());
  formatter.AddRawJsonField("room_document", response["room_document"].dump());
  formatter.AddRawText(response["room_document"].dump(2));
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
