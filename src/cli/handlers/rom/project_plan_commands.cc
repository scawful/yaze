#include "cli/handlers/rom/project_plan_commands.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "core/canvas_annotation.h"
#include "core/plan_work_snapshot.h"
#include "core/planning_ops_index.h"
#include "core/project.h"
#include "core/project_plan.h"
#include "core/project_plan_agent.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"

namespace yaze::cli::handlers {
namespace {

using nlohmann::json;

absl::Status ValidatePlanSource(const resources::ArgumentParser& parser,
                                const char* command) {
  const auto plan = parser.GetString("plan");
  const auto project = parser.GetString("project");
  const bool has_plan = plan.has_value() && !plan->empty();
  const bool has_project = project.has_value() && !project->empty();
  if (has_plan == has_project) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s: pass exactly one of --plan or --project", command));
  }
  return absl::OkStatus();
}

// The plan named by --plan, or by the --project file's [planning] section.
absl::StatusOr<std::string> ResolvePlanPath(
    const resources::ArgumentParser& parser,
    std::string* saved_sha1 = nullptr) {
  if (auto plan = parser.GetString("plan");
      plan.has_value() && !plan->empty()) {
    return *plan;
  }
  project::YazeProject project;
  RETURN_IF_ERROR(project.Open(*parser.GetString("project")));
  const std::string path = project.PlanningFilePath();
  if (project.planning.file.empty() || path.empty()) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Project %s has no [planning] file", project.filepath));
  }
  if (saved_sha1)
    *saved_sha1 = core::ComputeProjectRomSha1(project);
  return path;
}

// The same bounded, read-only work report as Project work in Yaze. This path
// does not need the proposal files, a ROM session, or a checkout per agent.
absl::Status ReportWork(const resources::ArgumentParser& parser,
                        resources::OutputFormatter& formatter,
                        const std::string& query) {
  if (absl::StripAsciiWhitespace(query).empty()) {
    return absl::InvalidArgumentError("Pass --work=all or a search term");
  }
  std::string saved;
  ASSIGN_OR_RETURN(const std::string plan, ResolvePlanPath(parser, &saved));
  ASSIGN_OR_RETURN(auto report, core::PlanWorkSnapshot::Load(plan));
  const bool index = absl::EqualsIgnoreCase(query, "all");
  const std::string freshness = saved.empty()               ? "unknown"
                                : report.MatchesSave(saved) ? "current"
                                                            : "stale";
  formatter.AddField("as_of", report.as_of);
  formatter.AddField("report_saved_sha1", report.saved_sha1);
  formatter.AddField("saved_sha1", saved);
  formatter.AddField("save_match", freshness);
  formatter.AddField("total", static_cast<int>(report.items.size()));
  int matches = 0;
  formatter.BeginArray("items");
  for (const auto& item : report.items) {
    if (!index && !item.Matches(query))
      continue;
    ++matches;
    formatter.BeginObject();
    formatter.AddField("id", item.id);
    formatter.AddField("title", item.title);
    formatter.AddField("owner", item.owner);
    formatter.AddField("state", item.state);
    formatter.BeginArray("targets");
    for (const auto& target : item.targets)
      formatter.AddArrayItem(target);
    formatter.EndArray();
    formatter.AddField("next", item.next);
    if (!index) {
      formatter.AddField("change", item.change);
      formatter.AddField("edit", item.edit);
      formatter.AddField("proof", item.proof);
      formatter.AddField("check", item.check);
      formatter.AddField("cleanup", item.cleanup);
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.AddField("matched", matches);
  return absl::OkStatus();
}

absl::StatusOr<std::string> ReadText(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) {
    return absl::NotFoundError(absl::StrFormat("Cannot read %s", path));
  }
  return std::string(std::istreambuf_iterator<char>(file), {});
}

template <typename Entry>
void AddIds(resources::OutputFormatter& formatter, const char* key,
            const std::vector<Entry>& entries) {
  formatter.BeginArray(key);
  for (const auto& entry : entries) {
    formatter.AddArrayItem(entry.id);
  }
  formatter.EndArray();
}

std::map<std::string, int> CountQueueStatuses(
    const std::vector<core::PlanningQueueItem>& items) {
  std::map<std::string, int> counts = {
      {"open", 0},    {"in_progress", 0}, {"ready", 0}, {"held", 0},
      {"blocked", 0}, {"done", 0},        {"other", 0},
  };
  for (const auto& item : items) {
    auto it = counts.find(item.normalized_status);
    if (it != counts.end()) {
      ++it->second;
    } else {
      ++counts["other"];
    }
  }
  return counts;
}

bool MatchesQueueStatusFilter(const core::PlanningQueueItem& item,
                              std::string_view filter) {
  const std::string lower_filter =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(filter));
  if (lower_filter.empty() || lower_filter == "all") {
    return true;
  }
  for (std::string_view part : absl::StrSplit(lower_filter, ',')) {
    const std::string token = std::string(absl::StripAsciiWhitespace(part));
    if (token.empty()) {
      continue;
    }
    if (token == "all" || item.normalized_status == token ||
        absl::StrContainsIgnoreCase(item.status, token)) {
      return true;
    }
  }
  return false;
}

}  // namespace

// ============================================================================
// plan-read
// ============================================================================

resources::CommandHandler::Descriptor PlanReadCommandHandler::Describe() const {
  Descriptor desc;
  desc.display_name = "Plan Read";
  desc.summary =
      "Print a yaze.plan/1 file's SHA-256, entry IDs and agent status. Agents "
      "copy sha256 into an agent update's base_sha256.";
  desc.entries = {
      {"--plan", "Path to the yaze.plan/1 JSON file", ""},
      {"--project", "Path to a .yaze project; uses its [planning] file", ""},
  };
  return desc;
}

absl::Status PlanReadCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ValidatePlanSource(parser, "plan-read");
}

absl::Status PlanReadCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const std::string path, ResolvePlanPath(parser));
  std::string source;
  ASSIGN_OR_RETURN(const core::ProjectPlan plan,
                   core::ProjectPlan::LoadFromFile(path, &source));
  formatter.AddField("path", path);
  formatter.AddField("schema", std::string(core::kProjectPlanSchema));
  formatter.AddField("sha256", core::ComputeSourceArtifactSha256(source));
  formatter.AddField("title", plan.title);
  AddIds(formatter, "milestones", plan.milestones);
  AddIds(formatter, "steps", plan.route_steps);
  AddIds(formatter, "items", plan.route_items);
  AddIds(formatter, "decisions", plan.decisions);

  const core::PlanJson* section = core::FindPlanAgentStatus(plan);
  formatter.BeginObject("agent_status");
  formatter.AddField("present", section != nullptr);
  formatter.BeginArray("observations");
  if (section != nullptr) {
    if (auto it = section->find("observations");
        it != section->end() && it->is_object()) {
      for (auto obs = it->begin(); obs != it->end(); ++obs) {
        formatter.AddArrayItem(obs.key());
      }
    }
  }
  formatter.EndArray();
  formatter.BeginArray("orphaned");
  for (const auto& key : core::OrphanedPlanAgentObservations(plan)) {
    formatter.AddArrayItem(key);
  }
  formatter.EndArray();
  formatter.EndObject();
  return absl::OkStatus();
}

// ============================================================================
// plan-agent-apply
// ============================================================================

resources::CommandHandler::Descriptor PlanAgentApplyCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Plan Agent Apply";
  desc.summary =
      "Check, diff and apply a yaze.plan.agent_update/1 document to a plan's "
      "agent_status section. Human notes, answers, titles, route order and "
      "unknown sections are never written. A stale base_sha256 is refused "
      "before writing; an unchanged update does not write.";
  desc.entries = {
      {"--plan", "Path to the yaze.plan/1 JSON file", ""},
      {"--project", "Path to a .yaze project; uses its [planning] file", ""},
      {"--update", "Path to the agent update JSON (required)", ""},
      {"--dry-run", "Validate and print the diff without writing", ""},
  };
  return desc;
}

absl::Status PlanAgentApplyCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidatePlanSource(parser, "plan-agent-apply"));
  const auto update = parser.GetString("update");
  if (!update.has_value() || update->empty()) {
    return absl::InvalidArgumentError("plan-agent-apply: --update is required");
  }
  return absl::OkStatus();
}

absl::Status PlanAgentApplyCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const std::string path, ResolvePlanPath(parser));
  ASSIGN_OR_RETURN(const std::string text,
                   ReadText(*parser.GetString("update")));
  ASSIGN_OR_RETURN(const core::PlanAgentUpdate update,
                   core::PlanAgentUpdate::Parse(text));
  const bool dry_run = parser.HasFlag("dry-run");
  ASSIGN_OR_RETURN(const core::PlanAgentFileResult result,
                   core::ApplyPlanAgentUpdateToFile(path, update, dry_run));
  formatter.AddField("path", path);
  formatter.AddField("dry_run", dry_run);
  formatter.AddField("before_sha256", result.before_sha256);
  formatter.AddField("after_sha256", result.after_sha256);
  formatter.AddField("changed", result.diff.HasChanges());
  formatter.AddField("written", result.written);
  formatter.AddField("sources_changed", result.diff.sources_changed);
  formatter.BeginArray("changes");
  for (const auto& change : result.diff.changes) {
    formatter.AddArrayItem(absl::StrFormat(
        "%s %s", core::PlanAgentChangeKindName(change.kind), change.key));
  }
  formatter.EndArray();
  return absl::OkStatus();
}

// ============================================================================
// plan-status
// ============================================================================

resources::CommandHandler::Descriptor PlanStatusCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Plan Status";
  desc.summary =
      "Report a complete operational planning snapshot: goal, active "
      "milestone, step/item/decision counts, queue breakdown, active locks, "
      "waiting review boards, pending proposals, and validation status. "
      "Use --work to search the editor's Project work report instead.";
  desc.entries = {
      {"--project", "Path to a .yaze project descriptor", ""},
      {"--plan", "Path to a standalone yaze.plan/1 JSON file", ""},
      {"--work",
       "Show a compact index with all, or search by owner, ID or editor target",
       ""},
  };
  return desc;
}

absl::Status PlanStatusCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ValidatePlanSource(parser, "plan-status");
}

absl::Status PlanStatusCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (auto query = parser.GetString("work")) {
    return ReportWork(parser, formatter, *query);
  }
  if (parser.HasFlag("work")) {
    return absl::InvalidArgumentError("Pass --work=all or a search term");
  }
  core::PlanningOpsSnapshot snap;
  if (auto project_path = parser.GetString("project");
      project_path.has_value() && !project_path->empty()) {
    project::YazeProject project;
    RETURN_IF_ERROR(project.Open(*project_path));
    ASSIGN_OR_RETURN(snap, core::LoadPlanningOpsSnapshot(project));
  } else {
    const std::string plan_path = *parser.GetString("plan");
    std::string source;
    ASSIGN_OR_RETURN(core::ProjectPlan plan,
                     core::ProjectPlan::LoadFromFile(plan_path, &source));
    snap.plan_path = plan_path;
    snap.has_plan = true;
    snap.plan_sha256 = core::ComputeSourceArtifactSha256(source);
    snap.validation = core::ValidateProjectPlan(plan);
    snap.plan = std::move(plan);
  }

  int decisions_open = 0;
  int decisions_decided = 0;
  int decisions_dropped = 0;
  if (snap.has_plan) {
    for (const auto& d : snap.plan.decisions) {
      if (d.status == "decided") {
        ++decisions_decided;
      } else if (d.status == "dropped") {
        ++decisions_dropped;
      } else {
        ++decisions_open;
      }
    }
  }

  int blocking_locks = 0;
  for (const auto& lock : snap.locks) {
    if (lock.is_blocking) {
      ++blocking_locks;
    }
  }
  int waiting_boards = 0;
  for (const auto& b : snap.review_boards) {
    if (b.waiting_on_user) {
      ++waiting_boards;
    }
  }
  int waiting_proposals = 0;
  for (const auto& p : snap.proposals) {
    if (p.waiting_on_user) {
      ++waiting_proposals;
    }
  }

  const auto queue_counts = CountQueueStatuses(snap.queue_items);
  const std::string today = core::CurrentUtcTimestampIso().substr(0, 10);
  const core::PlanMilestone* active_ms =
      snap.has_plan ? snap.plan.CurrentMilestone(today) : nullptr;

  formatter.AddField("project_path", snap.project_path);
  formatter.AddField("plan_path", snap.plan_path);
  formatter.AddField("has_plan", snap.has_plan);
  formatter.AddField("title", snap.has_plan ? snap.plan.title : "");
  formatter.AddField("plan_sha256", snap.plan_sha256);

  formatter.BeginObject("goal");
  formatter.AddField("title", snap.has_plan ? snap.plan.goal.title : "");
  formatter.AddField("detail", snap.has_plan ? snap.plan.goal.detail : "");
  formatter.AddField("due", snap.has_plan ? snap.plan.goal.due : "");
  formatter.EndObject();

  formatter.BeginObject("active_milestone");
  formatter.AddField("present", active_ms != nullptr);
  formatter.AddField("id", active_ms != nullptr ? active_ms->id : "");
  formatter.AddField("title", active_ms != nullptr ? active_ms->title : "");
  formatter.AddField("status", active_ms != nullptr ? active_ms->status : "");
  formatter.AddField("start", active_ms != nullptr ? active_ms->start : "");
  formatter.AddField("end", active_ms != nullptr ? active_ms->end : "");
  formatter.EndObject();

  formatter.BeginObject("counts");
  formatter.AddField(
      "milestones",
      snap.has_plan ? static_cast<int>(snap.plan.milestones.size()) : 0);
  formatter.AddField(
      "steps",
      snap.has_plan ? static_cast<int>(snap.plan.route_steps.size()) : 0);
  formatter.AddField(
      "items",
      snap.has_plan ? static_cast<int>(snap.plan.route_items.size()) : 0);
  formatter.AddField(
      "decisions_total",
      snap.has_plan ? static_cast<int>(snap.plan.decisions.size()) : 0);
  formatter.AddField("decisions_open", decisions_open);
  formatter.AddField("decisions_decided", decisions_decided);
  formatter.AddField("decisions_dropped", decisions_dropped);
  formatter.AddField(
      "references",
      snap.has_plan ? static_cast<int>(snap.plan.references.size()) : 0);
  formatter.AddField("queue_total", static_cast<int>(snap.queue_items.size()));
  formatter.AddField("locks_total", static_cast<int>(snap.locks.size()));
  formatter.AddField("locks_blocking", blocking_locks);
  formatter.AddField("review_boards_total",
                     static_cast<int>(snap.review_boards.size()));
  formatter.AddField("review_boards_waiting", waiting_boards);
  formatter.AddField("proposals_total",
                     static_cast<int>(snap.proposals.size()));
  formatter.AddField("proposals_waiting", waiting_proposals);
  formatter.AddField("checkpoints", snap.checkpoints_count);
  formatter.AddField("expectations", snap.expectations_count);
  formatter.EndObject();

  formatter.BeginObject("queue_by_status");
  for (const auto& [bucket, count] : queue_counts) {
    formatter.AddField(bucket, count);
  }
  formatter.EndObject();

  formatter.BeginObject("editor_lock");
  formatter.AddField("configured", snap.editor_lock.has_value());
  formatter.AddField("exists",
                     snap.editor_lock.has_value() && snap.editor_lock->exists);
  formatter.AddField("is_live",
                     snap.editor_lock.has_value() && snap.editor_lock->is_live);
  formatter.AddField(
      "owner", snap.editor_lock.has_value() ? snap.editor_lock->owner : "");
  formatter.AddField("pid", snap.editor_lock.has_value()
                                ? static_cast<int>(snap.editor_lock->pid)
                                : 0);
  formatter.AddField("description", snap.editor_lock.has_value()
                                        ? snap.editor_lock->description
                                        : "");
  formatter.EndObject();

  formatter.BeginObject("validation");
  formatter.AddField("ok", snap.validation.ok());
  formatter.AddField("errors", snap.validation.error_count);
  formatter.AddField("warnings", snap.validation.warning_count);
  formatter.EndObject();

  formatter.BeginArray("warnings");
  for (const auto& w : snap.load_warnings) {
    formatter.AddArrayItem(w);
  }
  formatter.EndArray();

  return absl::OkStatus();
}

// ============================================================================
// plan-queue
// ============================================================================

resources::CommandHandler::Descriptor PlanQueueCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Plan Queue";
  desc.summary =
      "Parse and filter rows from a project's Markdown task/queue ledger.";
  desc.entries = {
      {"--project", "Path to a .yaze project; uses [planning] queue_file", ""},
      {"--queue", "Path to a Markdown queue ledger file", ""},
      {"--status",
       "Filter by normalized status (open|in_progress|ready|held|blocked|done|"
       "other|all, comma-separated)",
       ""},
      {"--owner", "Case-insensitive owner substring filter", ""},
      {"--limit", "Maximum number of matched rows to return (0 = unlimited)",
       ""},
  };
  return desc;
}

absl::Status PlanQueueCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto queue = parser.GetString("queue");
  const auto project = parser.GetString("project");
  const bool has_queue = queue.has_value() && !queue->empty();
  const bool has_project = project.has_value() && !project->empty();
  if (has_queue == has_project) {
    return absl::InvalidArgumentError(
        "plan-queue: pass exactly one of --queue or --project");
  }
  if (parser.GetString("limit").has_value()) {
    ASSIGN_OR_RETURN(const int limit, parser.GetInt("limit"));
    if (limit < 0) {
      return absl::InvalidArgumentError("plan-queue: --limit must be >= 0");
    }
  }
  return absl::OkStatus();
}

absl::Status PlanQueueCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  std::string path;
  if (auto queue = parser.GetString("queue");
      queue.has_value() && !queue->empty()) {
    path = *queue;
  } else {
    project::YazeProject project;
    RETURN_IF_ERROR(project.Open(*parser.GetString("project")));
    path = project.PlanningQueueFilePath();
    if (project.planning.queue_file.empty() || path.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Project %s has no [planning] queue_file", project.filepath));
    }
  }

  ASSIGN_OR_RETURN(const std::string markdown, ReadText(path));
  const std::vector<core::PlanningQueueItem> all_items =
      core::ParsePlanningQueueMarkdown(markdown);
  const auto counts = CountQueueStatuses(all_items);

  const std::string status_filter = parser.GetString("status").value_or("all");
  const std::string owner_filter = parser.GetString("owner").value_or("");
  int limit = 0;
  if (parser.GetString("limit").has_value()) {
    ASSIGN_OR_RETURN(limit, parser.GetInt("limit"));
  }

  std::vector<const core::PlanningQueueItem*> matched;
  for (const auto& item : all_items) {
    if (!MatchesQueueStatusFilter(item, status_filter)) {
      continue;
    }
    if (!owner_filter.empty() &&
        !absl::StrContainsIgnoreCase(item.owner, owner_filter)) {
      continue;
    }
    matched.push_back(&item);
  }

  const int matched_count = static_cast<int>(matched.size());
  if (limit > 0 && static_cast<int>(matched.size()) > limit) {
    matched.resize(static_cast<size_t>(limit));
  }

  formatter.AddField("path", path);
  formatter.AddField("status_filter", status_filter);
  formatter.AddField("owner_filter", owner_filter);
  formatter.AddField("total_count", static_cast<int>(all_items.size()));
  formatter.AddField("matched_count", matched_count);
  formatter.AddField("returned_count", static_cast<int>(matched.size()));

  formatter.BeginObject("counts_by_status");
  for (const auto& [bucket, count] : counts) {
    formatter.AddField(bucket, count);
  }
  formatter.EndObject();

  json items_json = json::array();
  std::string text_lines;
  for (const auto* item : matched) {
    items_json.push_back({
        {"id", item->id},
        {"title", item->title},
        {"owner", item->owner},
        {"status", item->status},
        {"normalized_status", item->normalized_status},
        {"source", item->source},
        {"decision", item->decision},
        {"priority", item->priority},
        {"targets", item->targets},
        {"line_number", item->line_number},
    });
    text_lines += absl::StrFormat(
        "  #%-4s [%-11s] %-16s %s\n", item->id.empty() ? "-" : item->id,
        item->normalized_status, item->owner.empty() ? "-" : item->owner,
        item->title);
  }
  formatter.AddRawJsonField("items", items_json.dump());
  if (!text_lines.empty()) {
    formatter.AddRawText("  items:\n" + text_lines);
  }
  return absl::OkStatus();
}

// ============================================================================
// plan-decisions
// ============================================================================

resources::CommandHandler::Descriptor PlanDecisionsCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Plan Decisions";
  desc.summary =
      "List project plan design decisions filtered by status (open, decided, "
      "dropped, or all).";
  desc.entries = {
      {"--project", "Path to a .yaze project; uses its [planning] file", ""},
      {"--plan", "Path to the yaze.plan/1 JSON file", ""},
      {"--status", "Filter: open | decided | dropped | all (default: all)", ""},
  };
  return desc;
}

absl::Status PlanDecisionsCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(ValidatePlanSource(parser, "plan-decisions"));
  if (auto st = parser.GetString("status"); st.has_value() && !st->empty()) {
    const std::string lower = absl::AsciiStrToLower(*st);
    if (lower != "open" && lower != "decided" && lower != "dropped" &&
        lower != "all") {
      return absl::InvalidArgumentError(absl::StrFormat(
          "plan-decisions: invalid --status '%s' (expected open|decided|"
          "dropped|all)",
          *st));
    }
  }
  return absl::OkStatus();
}

absl::Status PlanDecisionsCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const std::string path, ResolvePlanPath(parser));
  ASSIGN_OR_RETURN(const core::ProjectPlan plan,
                   core::ProjectPlan::LoadFromFile(path));

  const std::string filter =
      absl::AsciiStrToLower(parser.GetString("status").value_or("all"));
  std::vector<const core::PlanDecision*> selected;
  for (const auto& d : plan.decisions) {
    const std::string st = d.status.empty() ? "open" : d.status;
    if (filter == "all" || st == filter) {
      selected.push_back(&d);
    }
  }
  if (filter == "open") {
    std::stable_sort(
        selected.begin(), selected.end(),
        [](const core::PlanDecision* a, const core::PlanDecision* b) {
          const int pa = a->priority > 0 ? a->priority : 999999;
          const int pb = b->priority > 0 ? b->priority : 999999;
          return pa < pb;
        });
  }

  formatter.AddField("path", path);
  formatter.AddField("status_filter", filter);
  formatter.AddField("total_count", static_cast<int>(plan.decisions.size()));
  formatter.AddField("returned_count", static_cast<int>(selected.size()));

  json list = json::array();
  std::string text_lines;
  for (const auto* d : selected) {
    const std::string st = d->status.empty() ? "open" : d->status;
    list.push_back({
        {"id", d->id},
        {"title", d->title},
        {"status", st},
        {"priority", d->priority},
        {"recommendation", d->recommendation},
        {"answer", d->answer},
        {"targets", d->targets},
        {"refs", d->refs},
    });
    text_lines += absl::StrFormat("  [%-7s p=%d] %-20s %s\n", st, d->priority,
                                  d->id, d->title);
  }
  formatter.AddRawJsonField("decisions", list.dump());
  if (!text_lines.empty()) {
    formatter.AddRawText("  decisions:\n" + text_lines);
  }
  return absl::OkStatus();
}

// ============================================================================
// plan-route
// ============================================================================

resources::CommandHandler::Descriptor PlanRouteCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Plan Route";
  desc.summary =
      "List play-route steps filtered by group or kind, including acquired "
      "items and attached agent_status observations.";
  desc.entries = {
      {"--project", "Path to a .yaze project; uses its [planning] file", ""},
      {"--plan", "Path to the yaze.plan/1 JSON file", ""},
      {"--group", "Filter by step group name (case-insensitive)", ""},
      {"--kind", "Filter by step kind (story|errand|dungeon|shrine|...)", ""},
  };
  return desc;
}

absl::Status PlanRouteCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ValidatePlanSource(parser, "plan-route");
}

absl::Status PlanRouteCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const std::string path, ResolvePlanPath(parser));
  ASSIGN_OR_RETURN(const core::ProjectPlan plan,
                   core::ProjectPlan::LoadFromFile(path));

  const std::string group_filter = parser.GetString("group").value_or("");
  const std::string kind_filter = parser.GetString("kind").value_or("");

  json steps_json = json::array();
  std::string text_lines;
  int returned = 0;

  for (const auto& step : plan.route_steps) {
    if (!group_filter.empty() &&
        !absl::EqualsIgnoreCase(step.group, group_filter)) {
      continue;
    }
    if (!kind_filter.empty() &&
        !absl::EqualsIgnoreCase(step.kind, kind_filter)) {
      continue;
    }
    ++returned;

    json items_arr = json::array();
    for (const auto* item : plan.ItemsAtStep(step.id)) {
      items_arr.push_back({
          {"id", item->id},
          {"name", item->name},
          {"category", item->category},
          {"required", item->required},
          {"status", item->status},
      });
    }

    const core::PlanJson* obs =
        core::FindPlanAgentObservation(plan, "step:" + step.id);
    json obs_json = nullptr;
    std::string obs_state;
    if (obs != nullptr) {
      obs_json = json::parse(obs->dump(), nullptr, /*allow_exceptions=*/false);
      if (obs_json.is_object() && obs_json.contains("state") &&
          obs_json.at("state").is_string()) {
        obs_state = obs_json.at("state").get<std::string>();
      }
    }

    steps_json.push_back({
        {"id", step.id},
        {"code", step.code},
        {"title", step.title},
        {"group", step.group},
        {"kind", step.kind},
        {"note", step.note},
        {"targets", step.targets},
        {"items", items_arr},
        {"agent_status", obs_json},
    });
    text_lines += absl::StrFormat(
        "  %-12s [%-8s] %-10s %s%s\n", step.id,
        step.kind.empty() ? "-" : step.kind,
        step.group.empty() ? "-" : step.group, step.title,
        obs_state.empty() ? "" : absl::StrFormat(" (agent: %s)", obs_state));
  }

  formatter.AddField("path", path);
  formatter.AddField("group_filter", group_filter);
  formatter.AddField("kind_filter", kind_filter);
  formatter.AddField("total_steps", static_cast<int>(plan.route_steps.size()));
  formatter.AddField("returned_steps", returned);
  formatter.AddRawJsonField("steps", steps_json.dump());
  if (!text_lines.empty()) {
    formatter.AddRawText("  steps:\n" + text_lines);
  }
  return absl::OkStatus();
}

// ============================================================================
// plan-validate
// ============================================================================

resources::CommandHandler::Descriptor PlanValidateCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Plan Validate";
  desc.summary =
      "Validate plan IDs, agent_status observations, room/map target bounds, "
      "titles, and configured optional project planning files.";
  desc.entries = {
      {"--project", "Path to a .yaze project; validates plan and sidecar paths",
       ""},
      {"--plan", "Path to the yaze.plan/1 JSON file", ""},
      {"--strict", "Treat warnings as validation failures", ""},
  };
  return desc;
}

absl::Status PlanValidateCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ValidatePlanSource(parser, "plan-validate");
}

absl::Status PlanValidateCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  std::string path;
  core::PlanningValidationContext ctx;
  if (auto plan = parser.GetString("plan");
      plan.has_value() && !plan->empty()) {
    path = *plan;
  } else {
    project::YazeProject project;
    RETURN_IF_ERROR(project.Open(*parser.GetString("project")));
    path = project.PlanningFilePath();
    if (project.planning.file.empty() || path.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Project %s has no [planning] file", project.filepath));
    }
    ctx.queue_file = project.PlanningQueueFilePath();
    ctx.locks_file = project.PlanningLocksFilePath();
    ctx.checkpoints_file = project.PlanningCheckpointsFilePath();
    ctx.expectations_file = project.PlanningExpectationsFilePath();
  }

  ASSIGN_OR_RETURN(const core::ProjectPlan plan,
                   core::ProjectPlan::LoadFromFile(path));
  const core::PlanningValidationResult result =
      core::ValidateProjectPlan(plan, ctx);
  const bool strict = parser.HasFlag("strict");
  const bool passed =
      (result.error_count == 0) && (!strict || result.warning_count == 0);

  formatter.AddField("path", path);
  formatter.AddField("ok", passed);
  formatter.AddField("strict", strict);
  formatter.AddField("error_count", result.error_count);
  formatter.AddField("warning_count", result.warning_count);

  json issues_json = json::array();
  std::string text_lines;
  for (const auto& issue : result.issues) {
    issues_json.push_back({
        {"severity", issue.severity},
        {"code", issue.code},
        {"target", issue.target},
        {"message", issue.message},
    });
    text_lines += absl::StrFormat("  [%-7s] %-22s (%s) %s\n", issue.severity,
                                  issue.code, issue.target, issue.message);
  }
  formatter.AddRawJsonField("issues", issues_json.dump());
  if (!text_lines.empty()) {
    formatter.AddRawText("  issues:\n" + text_lines);
  }

  if (!passed) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Plan validation failed with %d error(s) and %d warning(s)",
        result.error_count, result.warning_count));
  }
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
