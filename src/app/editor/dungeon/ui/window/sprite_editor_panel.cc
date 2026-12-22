#include "app/editor/dungeon/ui/window/sprite_editor_panel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <set>
#include <thread>
#include <utility>
#include "cli/service/ai/subprocess_runner.h"
#include "util/macro.h"
#include "util/platform_paths.h"

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_rendering_helpers.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/inspectors/dungeon_entity_inspector.h"
#include "app/editor/dungeon/inspectors/dungeon_sprite_variant_picker.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "zelda3/dungeon/dungeon_limits.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_export.h"

namespace yaze {
namespace editor {

namespace {
// Keep the close-up off the selected entry. On a narrow viewport let ImGui
// choose its normal clamped position near the pointer.
void PositionSheetTooltip() {
  const auto min = ImGui::GetItemRectMin();
  const auto max = ImGui::GetItemRectMax();
  const auto* viewport = ImGui::GetWindowViewport();
  const float left = min.x - viewport->WorkPos.x;
  const float right = viewport->WorkPos.x + viewport->WorkSize.x - max.x;
  if (std::max(left, right) < 22 * ImGui::GetFontSize())
    return;
  const float gap = ImGui::GetStyle().ItemSpacing.x;
  const bool up = min.y > viewport->GetWorkCenter().y;
  const float y = std::clamp(up ? max.y : min.y, viewport->WorkPos.y,
                             viewport->WorkPos.y + viewport->WorkSize.y);
  ImGui::SetNextWindowPos({right >= left ? max.x + gap : min.x - gap, y},
                          ImGuiCond_Always,
                          {right >= left ? 0.0f : 1.0f, up ? 1.0f : 0.0f});
}

using ArtworkConflict = sprite_roster::ArtConflict;
using ArtworkResult = sprite_roster::CheckResult;
using BatchResult =
    absl::StatusOr<std::map<std::string, std::vector<ArtworkConflict>>>;

// Throws nlohmann::json::exception on a malformed row.
absl::StatusOr<std::vector<ArtworkConflict>> ParseConflictRows(
    const nlohmann::json& rows) {
  if (!rows.is_array())
    return absl::DataLossError("Expected a list of artwork conflicts");
  std::vector<ArtworkConflict> conflicts;
  for (const auto& row : rows) {
    ArtworkConflict c{row.at("writer"),      row.at("reader"),
                      row.at("slot"),        row.at("writer_name"),
                      row.at("reader_name"), {}};
    if (c.writer < 0 || c.writer > 255 || c.reader < 0 || c.reader > 255 ||
        c.slot < 0 || c.slot > 3)
      return absl::DataLossError("Invalid actor or graphics slot");
    for (int tile : row.at("tiles").get<std::vector<int>>()) {
      if (!c.tiles.empty())
        c.tiles += " ";
      c.tiles += absl::StrFormat("$%02X", tile);
    }
    conflicts.push_back(std::move(c));
  }
  return conflicts;
}

absl::StatusOr<std::string> RunCheckerScript(const nlohmann::json& request,
                                             std::chrono::seconds timeout) {
  ASSIGN_OR_RETURN(auto script, util::PlatformPaths::FindAsset(
                                    "scripts/check_room_sprite_art.py"));
  cli::SubprocessOptions process;
#ifdef _WIN32
  ASSIGN_OR_RETURN(process.executable, cli::ResolveCliBinary("python"));
#else
  ASSIGN_OR_RETURN(process.executable, cli::ResolveCliBinary("python3"));
#endif
  process.args = {"-I", "-B", script.string()};
  process.stdin_data = request.dump();
  process.timeout = timeout;
  ASSIGN_OR_RETURN(auto result, cli::RunSubprocess(process));
  if (result.exit_code || result.output_truncated)
    return absl::FailedPreconditionError(result.stderr_output.empty()
                                             ? "Project checker failed"
                                             : result.stderr_output);
  return result.stdout_output;
}

// std::async futures block in their destructor; this one does not, so closing
// the panel never waits on a checker. The thread owns its inputs and ends
// within the subprocess timeout.
template <typename R>
std::future<R> LaunchDetached(R (*fn)(const nlohmann::json&),
                              nlohmann::json request) {
  auto promise = std::make_shared<std::promise<R>>();
  auto future = promise->get_future();
  std::thread([promise, fn, request = std::move(request)]() {
    try {
      promise->set_value(fn(request));
    } catch (const std::exception& e) {
      promise->set_value(R(absl::InternalError(e.what())));
    }
  }).detach();
  return future;
}

ArtworkResult RunArtworkCheck(const nlohmann::json& request) {
  ASSIGN_OR_RETURN(auto output,
                   RunCheckerScript(request, std::chrono::seconds(8)));
  try {
    return ParseConflictRows(nlohmann::json::parse(output));
  } catch (const nlohmann::json::exception& e) {
    return absl::DataLossError(e.what());
  }
}

// request["rosters"] maps ActorSetKey -> actor list; the reply maps the same
// keys to conflict rows.
BatchResult RunBatchCheck(const nlohmann::json& request) {
  ASSIGN_OR_RETURN(auto output,
                   RunCheckerScript(request, std::chrono::seconds(30)));
  try {
    const auto replies = nlohmann::json::parse(output);
    if (!replies.is_object())
      return absl::DataLossError("Expected a map of artwork conflicts");
    std::map<std::string, std::vector<ArtworkConflict>> out;
    for (const auto& [key, rows] : replies.items()) {
      ASSIGN_OR_RETURN(out[key], ParseConflictRows(rows));
    }
    return out;
  } catch (const nlohmann::json::exception& e) {
    return absl::DataLossError(e.what());
  }
}

std::string FitReason(const sprite_roster::FitResult& fit,
                      const std::function<std::string(int)>& name) {
  if (fit.fit == sprite_roster::Fit::kUnknown)
    return fit.reason.empty() ? "Compatibility not checked." : fit.reason;
  if (fit.fit == sprite_roster::Fit::kCompatible)
    return "No artwork overlap with this room.";
  std::string out;
  for (const auto& c : fit.candidate_conflicts) {
    if (!out.empty())
      out += "\n";
    const auto writer = c.writer_name.empty() ? name(c.writer) : c.writer_name;
    const auto reader = c.reader_name.empty() ? name(c.reader) : c.reader_name;
    out +=
        absl::StrFormat("%s would overwrite %s (slot %d%s%s)", writer, reader,
                        c.slot, c.tiles.empty() ? "" : ", CHR ", c.tiles);
  }
  return out;
}
}  // namespace

namespace sprite_roster {

std::vector<int> ProspectiveRoster(const std::vector<int>& roster,
                                   std::optional<size_t> outgoing_index,
                                   int candidate) {
  std::vector<int> out;
  out.reserve(roster.size() + 1);
  for (size_t i = 0; i < roster.size(); ++i) {
    if (outgoing_index && *outgoing_index == i)
      continue;
    out.push_back(roster[i]);
  }
  out.push_back(candidate);
  return out;
}

std::set<int> ActorSet(const std::vector<int>& roster) {
  std::set<int> actors;
  for (int id : roster)
    if (id != kNoActor)
      actors.insert(id);
  return actors;
}

std::string ActorSetKey(const std::set<int>& actors) {
  std::string key;
  for (int id : actors) {
    if (!key.empty())
      key += ",";
    key += absl::StrFormat("%02x", id);
  }
  return key;
}

FitResult EvaluateFit(const std::vector<int>& roster,
                      std::optional<size_t> outgoing_index, int candidate,
                      const Checker& checker) {
  FitResult out;
  const auto result =
      checker(ActorSet(ProspectiveRoster(roster, outgoing_index, candidate)));
  if (!result.ok()) {
    out.reason = std::string(result.status().message());
    return out;  // Unknown
  }
  out.room_conflicts = *result;
  for (const auto& c : *result)
    if (c.writer == candidate || c.reader == candidate)
      out.candidate_conflicts.push_back(c);
  out.fit =
      out.candidate_conflicts.empty() ? Fit::kCompatible : Fit::kIncompatible;
  return out;
}

ReplacementParams CarryReplacementParams(int old_x, int old_y, int old_layer,
                                         int old_subtype, int old_key_drop,
                                         bool old_is_overlord, int new_id) {
  ReplacementParams p{old_x, old_y, old_layer, old_subtype, old_key_drop};
  // The picker offers ordinary sprites. An overlord's subtype is its own
  // marker, and subtype bits 0-2 == 7 would turn a low id into an overlord.
  const bool would_be_overlord =
      (old_subtype & 0x07) == 0x07 && new_id > 0 && new_id <= 0x1A;
  if (old_is_overlord || would_be_overlord) {
    p.subtype_lost = old_subtype != 0;
    p.subtype = 0;
  }
  return p;
}

std::optional<GuardConfirmation> GuardConfirmationFor(
    int room, std::span<const castle_guard::Actor> roster, size_t index,
    const castle_guard::Actor* next) {
  const auto changes =
      next ? castle_guard::ReplacementDelta(room, roster, index, *next)
           : castle_guard::DeletionDelta(room, roster, index);
  if (changes.empty())
    return std::nullopt;
  GuardConfirmation out;
  out.basis.assign(roster.begin(), roster.end());
  out.index = index;
  out.new_id = next ? next->type : -1;
  out.room = room;
  for (const auto& change : changes)
    out.lines.push_back(castle_guard::DescribeChange(change));
  return out;
}

bool GuardConfirmationStale(const GuardConfirmation& pending, int room,
                            std::span<const castle_guard::Actor> current) {
  return pending.room != room || pending.index >= current.size() ||
         !std::equal(pending.basis.begin(), pending.basis.end(),
                     current.begin(), current.end());
}

}  // namespace sprite_roster

struct SpriteEditorPanel::ArtworkCheck {
  std::string project_file;
  std::string source;
  bool available = false;
  bool enabled = false;
  std::future<ArtworkResult> pending;
  nlohmann::json submitted;
  std::optional<ArtworkResult> result;
};

struct SpriteEditorPanel::FitState {
  std::string project_file;
  std::string source;
  bool available = false;
  std::string unavailable_reason;
  // Inputs the current evaluation is for.
  // Checker answers depend on project, room and graphics header, not on the
  // roster, so they survive edits. A reply for another context is discarded.
  std::string context;
  std::map<std::string, std::vector<ArtworkConflict>> answers;
  std::optional<absl::Status> failure;  // for `context`; no automatic retry
  // One checker run at a time; it only asks for answers still missing.
  std::future<BatchResult> pending;
  std::string pending_context;
  std::set<std::string> pending_keys;
  uint64_t version = 0;
  std::string fits_key;
  // Appending each sprite, and replacing the selected placement with it.
  std::array<sprite_roster::FitResult, 256> fits;
  std::array<sprite_roster::FitResult, 256> replace_fits;
  bool has_replace = false;
  std::vector<size_t> incompatible_placed;
  std::unordered_map<size_t, std::string> placed_notes;
};

struct SpriteEditorPanel::GuardHold {
  sprite_roster::GuardConfirmation proposal;
};

SpriteEditorPanel::~SpriteEditorPanel() = default;

std::vector<castle_guard::Actor> SpriteEditorPanel::RosterActors() const {
  std::vector<castle_guard::Actor> out;
  if (!rooms_ || !current_room_id_)
    return out;
  for (const auto& s : (*rooms_)[*current_room_id_].GetSprites())
    out.push_back({s.id(), s.subtype(), s.x(), s.y(), s.layer()});
  return out;
}

void SpriteEditorPanel::RequestDeletePlacedSprite(size_t index) {
  if (!canvas_viewer_ || !current_room_id_)
    return;
  if (index >= RosterActors().size())
    return;
  // Deletes share one guard preflight in the coordinator. A job-changing
  // delete is held there and confirmed on the canvas, so this path and the
  // Delete key, canvas menu and inspector behave identically.
  canvas_viewer_->object_interaction().SelectEntity(EntityType::Sprite, index);
  (void)canvas_viewer_->object_interaction().HandleDeleteSelected();
}

// In-place banner (no dialog) for guard-changing replacements. Confirm
// re-checks the roster; a stale proposal is dropped, never applied. Cancel only
// discards the proposal. Deletes are confirmed on the canvas instead.
void SpriteEditorPanel::DrawGuardConfirmation() {
  if (!guard_confirm_)
    return;
  const auto roster = RosterActors();
  const auto& p = guard_confirm_->proposal;
  // Recheck the Castle contract on every frame, so a project rebind or
  // external refresh while the banner waits cannot confirm a stale warning.
  const bool guard_editing =
      canvas_viewer_ && canvas_viewer_->object_interaction()
                            .entity_coordinator()
                            .sprite_handler()
                            .guard_editing();
  if (!guard_editing || !current_room_id_ ||
      sprite_roster::GuardConfirmationStale(p, *current_room_id_, roster)) {
    guard_confirm_.reset();
    replace_error_ =
        "The room changed while the guard change was waiting. Nothing was "
        "edited; pick again.";
    return;
  }
  const bool deleting = p.new_id < 0;
  ImGui::TextWrapped(ICON_MD_WARNING " %s changes Castle guard jobs:",
                     deleting ? "Deleting this sprite" : "This replacement");
  // Wrap each line: BulletText never wraps, so a long job change was clipped
  // at the panel edge ("Upper patrol -> No patrol" lost its last word).
  for (const auto& line : p.lines) {
    ImGui::Bullet();
    ImGui::TextWrapped("%s", line.c_str());
  }
  const bool can_commit = canvas_viewer_ &&
                          canvas_viewer_->IsObjectInteractionEnabled() &&
                          !canvas_viewer_->header_read_only();
  {
    gui::DisabledScope disabled(!can_commit);
    if (ImGui::SmallButton(deleting ? "Delete anyway##ConfirmGuardChange"
                                    : "Replace anyway##ConfirmGuardChange")) {
      const size_t index = p.index;
      const int new_id = p.new_id;
      guard_confirm_.reset();  // p is invalid after this line
      if (new_id >= 0) {       // deletes never reach this banner
        ReplacePlacedSprite(index, new_id, /*confirmed=*/true);
      }
      return;
    }
  }
  gui::AutoRegisterLastItem("button", "confirm_guard_change");
  ImGui::SameLine();
  if (ImGui::SmallButton("Cancel##CancelGuardChange"))
    guard_confirm_.reset();
  gui::AutoRegisterLastItem("button", "cancel_guard_change");
}

const sprite_roster::FitResult& SpriteEditorPanel::FitFor(
    int sprite_id, bool replacing) const {
  static const sprite_roster::FitResult unknown;
  if (!fit_state_ || sprite_id < 0 || sprite_id > 255)
    return unknown;
  return replacing && fit_state_->has_replace
             ? fit_state_->replace_fits[sprite_id]
             : fit_state_->fits[sprite_id];
}

std::vector<size_t> SpriteEditorPanel::IncompatiblePlacedSprites() const {
  return fit_state_ ? fit_state_->incompatible_placed : std::vector<size_t>{};
}

std::unordered_map<size_t, std::string> SpriteEditorPanel::PlacedConflictNotes()
    const {
  return fit_state_ ? fit_state_->placed_notes
                    : std::unordered_map<size_t, std::string>{};
}

void SpriteEditorPanel::UpdateFit(const zelda3::Room& room,
                                  std::optional<size_t> outgoing) {
  auto& state = *fit_state_;
  auto set_all_unknown = [&](const std::string& reason) {
    for (auto* group : {&state.fits, &state.replace_fits}) {
      for (auto& fit : *group) {
        fit = {};
        fit.reason = reason;
      }
    }
    state.has_replace = false;
    state.incompatible_placed.clear();
    state.placed_notes.clear();
    state.fits_key.clear();
  };
  if (!canvas_viewer_ ||
      canvas_viewer_->current_room_id() != *current_room_id_) {
    set_all_unknown("Open this room to check sprite compatibility.");
    return;
  }
  const auto* project = canvas_viewer_->project();
  const auto* data = canvas_viewer_->game_data();
  if (!project || !data || project->code_folder.empty()) {
    set_all_unknown("This project has no sprite artwork checker.");
    return;
  }
  const auto source = project->GetAbsolutePath(project->code_folder);
  if (state.project_file != project->filepath || state.source != source) {
    state.project_file = project->filepath;
    state.source = source;
    std::error_code ec;
    state.available = std::filesystem::is_regular_file(
        std::filesystem::path(source) /
            "Scripts/Build/check_sprite_sheet_compat.py",
        ec);
  }
  if (!state.available) {
    set_all_unknown("This project has no sprite artwork checker.");
    return;
  }

  std::vector<int> roster;
  for (const auto& sprite : room.GetSprites())
    roster.push_back(sprite.IsOverlord() ? sprite_roster::kNoActor
                                         : static_cast<int>(sprite.id()));
  if (outgoing && *outgoing >= roster.size())
    outgoing.reset();
  auto entry = [&](size_t index) -> nlohmann::json {
    if (index >= data->spriteset_ids.size())
      return nullptr;
    return data->spriteset_ids[index];
  };
  const nlohmann::json raw = entry(room.spriteset());
  const nlohmann::json underworld = entry(room.spriteset() + 0x40);
  const std::string context = absl::StrFormat(
      "%s|%s|%d|%d|%s|%s", project->filepath, source, *current_room_id_,
      room.spriteset(), raw.dump(), underworld.dump());
  if (context != state.context) {
    state.context = context;
    state.answers.clear();
    state.failure.reset();
    ++state.version;
  }

  // Collect a finished run; a reply for another room or project is stale.
  if (state.pending.valid() && state.pending.wait_for(std::chrono::seconds(
                                   0)) == std::future_status::ready) {
    auto reply = state.pending.get();
    if (state.pending_context == state.context) {
      if (reply.ok()) {
        for (const auto& key : state.pending_keys) {
          const auto it = reply->find(key);
          if (it == reply->end())
            state.failure = absl::NotFoundError("This roster was not checked.");
          else
            state.answers[key] = std::move(it->second);
        }
      } else {
        state.failure = reply.status();
      }
      ++state.version;
    }
    state.pending_context.clear();
    state.pending_keys.clear();
  }

  // Every roster the picker can show: appending each sprite, and replacing
  // the selected placement with it (removes only that occurrence, so a
  // duplicate elsewhere stays in the roster).
  std::map<std::string, std::set<int>> needed;
  auto need = [&](const std::set<int>& actors) {
    needed.emplace(sprite_roster::ActorSetKey(actors), actors);
  };
  need(sprite_roster::ActorSet(roster));
  for (int id = 0; id < 256; ++id) {
    need(sprite_roster::ActorSet(
        sprite_roster::ProspectiveRoster(roster, std::nullopt, id)));
    if (outgoing)
      need(sprite_roster::ActorSet(
          sprite_roster::ProspectiveRoster(roster, outgoing, id)));
  }
  if (!state.pending.valid() && !state.failure) {
    nlohmann::json rosters = nlohmann::json::object();
    std::set<std::string> keys;
    for (const auto& [key, actors] : needed) {
      if (state.answers.count(key))
        continue;
      rosters[key] = actors;
      keys.insert(key);
    }
    if (!keys.empty()) {
      nlohmann::json request = {
          {"source", source},           {"room", *current_room_id_},
          {"header", room.spriteset()}, {"raw", raw},
          {"underworld", underworld},   {"rosters", std::move(rosters)}};
      state.pending_context = state.context;
      state.pending_keys = std::move(keys);
      state.pending =
          LaunchDetached<BatchResult>(RunBatchCheck, std::move(request));
    }
  }

  std::string fits_key = absl::StrFormat(
      "%s|%d|%d", state.context, static_cast<int>(state.version),
      outgoing ? static_cast<int>(*outgoing) : -1);
  for (int id : roster)
    absl::StrAppend(&fits_key, ",", id);
  if (fits_key == state.fits_key)
    return;

  state.fits_key = fits_key;
  state.incompatible_placed.clear();
  state.placed_notes.clear();
  const sprite_roster::Checker checker =
      [&](const std::set<int>& actors) -> sprite_roster::CheckResult {
    if (state.failure)
      return absl::UnavailableError(absl::StrCat(
          "Sprite artwork check unavailable: ", state.failure->message()));
    const auto it = state.answers.find(sprite_roster::ActorSetKey(actors));
    if (it == state.answers.end())
      return absl::UnavailableError("Checking sprite artwork...");
    return it->second;
  };
  for (int id = 0; id < 256; ++id) {
    state.fits[id] =
        sprite_roster::EvaluateFit(roster, std::nullopt, id, checker);
    state.replace_fits[id] =
        outgoing ? sprite_roster::EvaluateFit(roster, outgoing, id, checker)
                 : sprite_roster::FitResult{};
  }
  state.has_replace = outgoing.has_value();
  const auto here = state.answers.find(
      sprite_roster::ActorSetKey(sprite_roster::ActorSet(roster)));
  if (here == state.answers.end())
    return;
  for (size_t i = 0; i < roster.size(); ++i) {
    const int id = roster[i];
    if (id == sprite_roster::kNoActor)
      continue;
    for (const auto& c : here->second) {
      if (c.writer != id && c.reader != id)
        continue;
      if (state.placed_notes.count(i) == 0)
        state.incompatible_placed.push_back(i);
      auto& note = state.placed_notes[i];
      if (!note.empty())
        note += "\n";
      const auto writer =
          c.writer_name.empty() ? SpriteName(c.writer) : c.writer_name;
      const auto reader =
          c.reader_name.empty() ? SpriteName(c.reader) : c.reader_name;
      note += absl::StrFormat("%s overwrites %s's artwork (slot %d)", writer,
                              reader, c.slot);
    }
  }
}

std::optional<size_t> SpriteEditorPanel::SelectedPlacedSprite() const {
  if (!canvas_viewer_ || !current_room_id_ ||
      canvas_viewer_->current_room_id() != *current_room_id_)
    return std::nullopt;
  const auto& selected = canvas_viewer_->object_interaction()
                             .entity_coordinator()
                             .GetSelectedEntities();
  if (selected.size() != 1 || selected.front().type != EntityType::Sprite)
    return std::nullopt;
  return selected.front().index;
}

bool SpriteEditorPanel::ReplacePlacedSprite(size_t index, int new_id,
                                            bool confirmed) {
  if (!canvas_viewer_ || !rooms_ || new_id < 0 || new_id > 255)
    return false;
  auto& sprites = (*rooms_)[*current_room_id_].GetSprites();
  if (index >= sprites.size())
    return false;
  const auto& old = sprites[index];
  const auto keep = sprite_roster::CarryReplacementParams(
      old.x(), old.y(), old.layer(), old.subtype(), old.key_drop(),
      old.IsOverlord(), new_id);
  if (keep.subtype_lost) {
    replace_error_ = absl::StrFormat(
        "Not replaced: %s's subtype %d has no meaning for %s. Change the "
        "subtype first or place a new sprite.",
        SpriteName(old.id()), old.subtype(), SpriteName(new_id));
    return false;
  }
  replace_error_.clear();
  // Castle jobs apply only when the project's guard contract is tagged; a room
  // that merely shares id $64 or $14A replaces without a Castle warning.
  const bool guard_editing = canvas_viewer_->object_interaction()
                                 .entity_coordinator()
                                 .sprite_handler()
                                 .guard_editing();
  if (!confirmed && guard_editing) {
    // Show the Castle job/facing delta first; nothing is written until the
    // user confirms in place. Ordinary rooms and same-job swaps skip this.
    const castle_guard::Actor next{new_id, keep.subtype, keep.x, keep.y,
                                   keep.layer};
    if (auto hold = sprite_roster::GuardConfirmationFor(
            *current_room_id_, RosterActors(), index, &next)) {
      guard_confirm_ = std::make_unique<GuardHold>(GuardHold{std::move(*hold)});
      return false;
    }
  }
  // The sprite handler owns validation, preflight and undo for the edit.
  return canvas_viewer_->object_interaction()
      .entity_coordinator()
      .sprite_handler()
      .UpdateSprite(index, static_cast<uint8_t>(new_id), keep.x, keep.y,
                    keep.subtype, keep.layer, keep.key_drop);
}

void SpriteEditorPanel::DrawArtworkCheck(const zelda3::Room& room) {
  if (!canvas_viewer_ || canvas_viewer_->current_room_id() != *current_room_id_)
    return;
  const auto* project = canvas_viewer_->project();
  const auto* data = canvas_viewer_->game_data();
  if (!project || !data || project->code_folder.empty())
    return;
  auto& check = *artwork_check_;
  const auto source = project->GetAbsolutePath(project->code_folder);
  if (check.project_file != project->filepath || check.source != source) {
    check.project_file = project->filepath;
    check.source = source;
    check.enabled = false;
    check.result.reset();
    check.submitted = nullptr;
    std::error_code ec;
    check.available = std::filesystem::is_regular_file(
        std::filesystem::path(source) /
            "Scripts/Build/check_sprite_sheet_compat.py",
        ec);
  }
  if (!check.available)
    return;
  if (!check.enabled) {
    check.enabled = ImGui::SmallButton("Check sprite artwork");
    gui::AutoRegisterLastItem("button", "check_sprite_artwork");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Run this project's sprite-sheet checker on current and proposed "
          "placements.");
    if (!check.enabled)
      return;
  }

  auto& interaction = canvas_viewer_->object_interaction();
  const auto& sprites = room.GetSprites();
  std::set<int> actors;
  for (const auto& sprite : sprites)
    if (!sprite.IsOverlord())
      actors.insert(sprite.id());
  int candidate = -1;
  bool prospective = false;
  if (interaction.IsSpritePlacementActive()) {
    candidate = interaction.entity_coordinator().sprite_handler().GetSpriteId();
    prospective = actors.insert(candidate).second;
  }
  auto entry = [&](size_t index) -> nlohmann::json {
    if (index >= data->spriteset_ids.size())
      return nullptr;
    return data->spriteset_ids[index];
  };
  nlohmann::json request = {{"source", source},
                            {"room", *current_room_id_},
                            {"header", room.spriteset()},
                            {"actors", actors},
                            {"raw", entry(room.spriteset())},
                            {"underworld", entry(room.spriteset() + 0x40)}};
  if (check.pending.valid() && check.pending.wait_for(std::chrono::seconds(
                                   0)) == std::future_status::ready)
    check.result = check.pending.get();
  if (request != check.submitted && !check.pending.valid()) {
    check.result.reset();
    check.submitted = request;
    check.pending = LaunchDetached<ArtworkResult>(RunArtworkCheck, request);
  }
  if (request != check.submitted || !check.result) {
    ImGui::TextDisabled("Checking sprite artwork...");
    return;
  }
  if (!check.result->ok()) {
    ImGui::TextWrapped("Sprite artwork check unavailable.");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", check.result->status().ToString().c_str());
    if (ImGui::SmallButton("Retry checker"))
      check.submitted = nullptr;
    return;
  }
  const auto& conflicts = check.result->value();
  if (conflicts.empty()) {
    ImGui::TextWrapped("No known sprite artwork overlaps.");
    return;
  }
  // Leave room for the sprite library when a room has many conflicts.
  const float height = std::min(ImGui::GetTextLineHeightWithSpacing() * 8,
                                ImGui::GetContentRegionAvail().y * 0.47f);
  if (ImGui::BeginChild("Artwork conflicts",
                        ImVec2(0, std::max(1.0f, height)))) {
    for (const auto& c : conflicts) {
      gui::IdScope pair_scope((c.writer << 12) | (c.reader << 4) | c.slot);
      const bool proposed =
          prospective && (c.writer == candidate || c.reader == candidate);
      const auto writer =
          c.writer_name.empty() ? SpriteName(c.writer) : c.writer_name;
      ImGui::TextWrapped("%s ($%02X) %s %s ($%02X)", writer.c_str(), c.writer,
                         proposed ? "would overwrite" : "overwrites",
                         c.reader_name.c_str(), c.reader);
      if (c.tiles.empty())
        ImGui::Text("Slot %d", c.slot);
      else
        ImGui::TextWrapped("Slot %d   CHR %s", c.slot, c.tiles.c_str());
      // For a proposed reader, show the writer already on the canvas too.
      for (size_t i = 0; i < sprites.size(); ++i) {
        const auto& sprite = sprites[i];
        if (sprite.IsOverlord() ||
            (sprite.id() != c.reader &&
             !(candidate == c.reader && sprite.id() == c.writer)))
          continue;
        gui::IdScope placement_scope(static_cast<int>(i));
        auto label = absl::StrFormat("Inspect $%02X (%d,%d)", sprite.id(),
                                     sprite.x(), sprite.y());
        bool inspect = ImGui::SmallButton(label.c_str());
        gui::AutoRegisterLastItem("button",
                                  absl::StrFormat("inspect_art_%zu", i));
        if (inspect) {
          SelectRoomSpriteForEditing(i, /*open_inspector=*/true);
        }
      }
    }
  }
  ImGui::EndChild();
}

SpriteEditorPanel::SpriteEditorPanel(int* current_room_id,
                                     DungeonRoomStore* rooms,
                                     DungeonCanvasViewer* canvas_viewer)
    : artwork_check_(std::make_unique<ArtworkCheck>()),
      fit_state_(std::make_unique<FitState>()),
      current_room_id_(current_room_id),
      rooms_(rooms),
      canvas_viewer_(canvas_viewer) {}

std::string SpriteEditorPanel::GetId() const {
  return "dungeon.sprite_editor";
}

std::string SpriteEditorPanel::GetDisplayName() const {
  return "Sprite Editor";
}

std::string SpriteEditorPanel::GetIcon() const {
  return ICON_MD_PERSON;
}

std::string SpriteEditorPanel::GetEditorCategory() const {
  return "Dungeon";
}

int SpriteEditorPanel::GetPriority() const {
  return 65;
}

std::string SpriteEditorPanel::GetWorkflowGroup() const {
  return "Editors";
}

void SpriteEditorPanel::Draw(bool* /*p_open*/) {
  DrawContent(true);
}

void SpriteEditorPanel::DrawInWorkbench() {
  gui::AutoWidgetScope scope("Dungeon/SpriteEditor");
  if (!current_room_id_ || !rooms_ || *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size()))
    return;
  if (canvas_viewer_ &&
      canvas_viewer_->object_interaction().IsSpritePlacementActive())
    DrawPlacementControls();
  DrawArtworkCheck((*rooms_)[*current_room_id_]);
  if (canvas_viewer_ && !canvas_viewer_->sprite_directory_problem().empty()) {
    ImGui::TextColored(gui::GetWarningVec4(), ICON_MD_WARNING " %s",
                       canvas_viewer_->sprite_directory_problem().c_str());
  }
  constexpr const char* categories[] = {"All sprites", "Here",
                                        "Custom / Project", "Placeable"};
  workbench::DrawDungeonBrowserControls(browser_state_, categories);
  auto& room = (*rooms_)[*current_room_id_];
  const bool can_place =
      canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_ &&
      canvas_viewer_->IsObjectInteractionEnabled() &&
      !canvas_viewer_->header_read_only();

  // Replace mode: the selected placement is swapped for the picked sprite,
  // keeping its position, layer, key drop and compatible subtype.
  const auto selected_placed = SelectedPlacedSprite();
  if (!selected_placed || !can_place)
    replace_armed_ = false;
  if (selected_placed && can_place) {
    const auto& placed = room.GetSprites()[*selected_placed];
    if (replace_armed_) {
      ImGui::TextWrapped("Replacing %s - pick the new sprite.",
                         SpriteName(placed.id()).c_str());
      if (ImGui::SmallButton("Cancel##CancelSpriteReplace"))
        replace_armed_ = false;
    } else if (ImGui::SmallButton("Replace selected##ArmSpriteReplace")) {
      replace_armed_ = true;
      canvas_viewer_->object_interaction().CancelPlacement();
    }
    gui::AutoRegisterLastItem("button", "replace_selected_sprite");
  }
  UpdateFit(room, can_place ? selected_placed : std::nullopt);
  const bool replacing = replace_armed_ && selected_placed && can_place;
  if (canvas_viewer_ && canvas_viewer_->current_room_id() == *current_room_id_)
    canvas_viewer_->SetSpriteConflicts(*current_room_id_,
                                       PlacedConflictNotes());
  DrawGuardConfirmation();
  if (!replace_error_.empty()) {
    ImGui::TextWrapped(ICON_MD_WARNING " %s", replace_error_.c_str());
    if (ImGui::SmallButton("Dismiss##DismissReplaceError"))
      replace_error_.clear();
  }
  // Conflicts: placements that clash with another sprite here; click to find.
  if (const auto notes = PlacedConflictNotes(); !notes.empty()) {
    ImGui::TextDisabled(ICON_MD_WARNING " %d placed sprite(s) conflict",
                        static_cast<int>(notes.size()));
    for (const size_t i : IncompatiblePlacedSprites()) {
      if (i >= room.GetSprites().size() || notes.count(i) == 0)
        continue;
      gui::IdScope conflict_scope(static_cast<int>(i));
      const bool picked =
          ImGui::Selectable(SpriteName(room.GetSprites()[i].id()).c_str(),
                            selected_placed && *selected_placed == i);
      ImGui::SetItemTooltip("%s\nClick to find it in the room.",
                            notes.at(i).c_str());
      if (picked && can_place) {
        replace_armed_ = false;
        canvas_viewer_->object_interaction().CancelPlacement();
        canvas_viewer_->object_interaction().SelectEntity(EntityType::Sprite,
                                                          i);
      }
    }
  }

  std::array<int, 256> here_count{};
  for (const auto& sprite : room.GetSprites())
    if (!sprite.IsOverlord())
      ++here_count[sprite.id()];

  struct Entry {
    int id;
    std::string name;
    bool unknown;
    bool incompatible;
  };
  std::vector<Entry> entries;
  std::vector<Entry> unknown_entries;
  int hidden_incompatible = 0;
  for (int id = 0; id < 256; ++id) {
    const auto& fit = FitFor(id, replacing);
    const bool placeable_view = browser_state_.category == kCategoryPlaceable;
    if (browser_state_.category == 1 && here_count[id] == 0)
      continue;
    auto info = ResolveSpriteInfo(id, &room);
    if (browser_state_.category == kCategoryProjectCustom && !info.is_custom)
      continue;
    auto name = info.display_name;
    if (!workbench::DungeonBrowserMatches(browser_state_.search, id, name) &&
        !MatchesQuery(browser_state_.search, info))
      continue;
    Entry entry{id, std::move(name), fit.fit == sprite_roster::Fit::kUnknown,
                fit.fit == sprite_roster::Fit::kIncompatible};
    if (placeable_view && entry.incompatible) {
      ++hidden_incompatible;
      continue;
    }
    // Unknown stays apart from verified entries in the Placeable view.
    (placeable_view && entry.unknown ? unknown_entries : entries)
        .push_back(std::move(entry));
  }
  if (browser_state_.sort == 1) {
    auto by_name = [](const auto& a, const auto& b) {
      return workbench::DungeonBrowserFold(a.name) <
             workbench::DungeonBrowserFold(b.name);
    };
    std::stable_sort(entries.begin(), entries.end(), by_name);
    std::stable_sort(unknown_entries.begin(), unknown_entries.end(), by_name);
  }
  const auto colors = zelda3::BuildDungeonSpriteRenderPalette(
      room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);
  if (ImGui::BeginChild("##SpriteLibrary", ImVec2(0, 0),
                        ImGuiChildFlags_None)) {
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float min_icon_w =
        std::max(ImGui::GetFrameHeight() * 2.4f, ImGui::GetFontSize() * 4.2f);
    const int cols = std::max(
        1, static_cast<int>((avail_w + spacing) / (min_icon_w + spacing)));
    const float icon_w = std::max(
        1.0f, (avail_w - (cols - 1) * spacing) / static_cast<float>(cols));
    int col = 0;
    const auto name_of = [this](int id) {
      return SpriteName(id);
    };
    // Locate: select the next placement of this sprite (cycling), so a click
    // on a "Here" entry jumps to it on the canvas.
    auto locate = [&](int id) {
      const auto& sprites = room.GetSprites();
      const size_t start = selected_placed ? *selected_placed + 1 : 0;
      for (size_t step = 0; step < sprites.size(); ++step) {
        const size_t i = (start + step) % sprites.size();
        if (!sprites[i].IsOverlord() && sprites[i].id() == id) {
          auto& interaction = canvas_viewer_->object_interaction();
          interaction.CancelPlacement();
          interaction.SelectEntity(EntityType::Sprite, i);
          return;
        }
      }
    };
    auto draw_entry = [&](const Entry& entry) {
      const int id = entry.id;
      gui::IdScope sprite_scope(id);
      auto draw_preview = [&, id](ImVec2 pos, ImVec2 size) {
        const auto& preview = GetOrCreateSpritePreview(id, room);
        return preview.Draw(ImGui::GetWindowDrawList(), pos,
                            ImVec2(pos.x + size.x, pos.y + size.y), colors);
      };
      // Count when it is in the room, a warning mark when it would clash.
      // Raw IDs stay out of the default view (search and tooltips have them).
      std::string badge = here_count[id] > 0
                              ? absl::StrFormat("x%d", here_count[id])
                              : std::string(" ");
      std::string label = entry.name;
      if (entry.incompatible)
        label = ICON_MD_WARNING " " + label;
      if (col > 0 &&
          browser_state_.view == workbench::DungeonBrowserView::kIcons)
        ImGui::SameLine(0.0f, spacing);
      bool picked = false;
      if (browser_state_.view == workbench::DungeonBrowserView::kIcons) {
        picked = workbench::DrawDungeonBrowserIcon(
            id, label, selected_sprite_id_ == id, icon_w, draw_preview, badge,
            false);
        col = (col + 1) % cols;
      } else {
        picked = workbench::DrawDungeonBrowserRow(
            id, label, selected_sprite_id_ == id, draw_preview, badge, false);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        const auto& fit = FitFor(id, replacing);
        std::string note;
        if (fit.fit != sprite_roster::Fit::kCompatible)
          note = FitReason(fit, name_of);
        if (replace_armed_ && selected_placed)
          absl::StrAppend(&note, note.empty() ? "" : "\n",
                          "Click to replace the selected sprite.");
        else if (browser_state_.category == 1)
          absl::StrAppend(&note, note.empty() ? "" : "\n",
                          "Click to find it in the room.");
        const auto& preview = GetOrCreateSpritePreview(id, room);
        if (preview.HasStaticPreviewSurface())
          preview.DrawSheetTooltip(entry.name, id, colors,
                                   note.empty() ? nullptr : note.c_str());
        else
          ImGui::SetTooltip("%s ($%03X)%s%s", entry.name.c_str(), id,
                            note.empty() ? "" : "\n", note.c_str());
      }
      gui::AutoRegisterLastItem("selectable",
                                absl::StrFormat("place_sprite_%02X", id));
      if (ImGui::BeginPopupContextItem("##SpriteLibCtx")) {
        if (ImGui::MenuItem("Place Sprite", nullptr, false, can_place)) {
          selected_sprite_id_ = id;
          replace_armed_ = false;
          canvas_viewer_->object_interaction().SetSpritePlacementMode(true, id);
        }
        const bool can_replace = can_place && selected_placed.has_value();
        if (ImGui::MenuItem("Replace selected", nullptr, false, can_replace)) {
          selected_sprite_id_ = id;
          replace_armed_ = false;
          ReplacePlacedSprite(*selected_placed, id);
        }
        // Immediate replacement is judged against the roster without only the
        // selected occurrence, not against appending a new sprite.
        if (can_replace) {
          const auto& fit = FitFor(id, true);
          if (fit.fit != sprite_roster::Fit::kCompatible)
            ImGui::SetItemTooltip("%s", FitReason(fit, name_of).c_str());
        }
        if (ImGui::MenuItem("Copy Sprite ID")) {
          const std::string hex = absl::StrFormat("0x%02X", id);
          ImGui::SetClipboardText(hex.c_str());
        }
        ImGui::EndPopup();
      }
      if (picked && can_place) {
        selected_sprite_id_ = id;
        if (replace_armed_ && selected_placed) {
          replace_armed_ = false;
          ReplacePlacedSprite(*selected_placed, id);
        } else if (browser_state_.category == 1) {
          locate(id);
        } else {
          canvas_viewer_->object_interaction().SetSpritePlacementMode(true, id);
        }
      }
    };
    {
      gui::DisabledScope disabled_place(!can_place);
      for (const auto& entry : entries)
        draw_entry(entry);
      if (!unknown_entries.empty()) {
        col = 0;
        ImGui::Spacing();
        ImGui::TextDisabled("Unknown");
        ImGui::SetItemTooltip(
            "%s",
            FitReason(FitFor(unknown_entries.front().id, replacing), name_of)
                .c_str());
        for (const auto& entry : unknown_entries)
          draw_entry(entry);
      }
    }
    if (hidden_incompatible > 0) {
      ImGui::Spacing();
      ImGui::TextDisabled("%d hidden: would overwrite artwork here.",
                          hidden_incompatible);
      ImGui::SetItemTooltip("%s", "Switch to All sprites to see why.");
    }
    if (entries.empty() && unknown_entries.empty()) {
      const bool has_filter =
          browser_state_.search[0] != '\0' || browser_state_.category != 0;
      ImGui::Spacing();
      if (browser_state_.search[0] != '\0') {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No sprites match \"%s\"",
                            browser_state_.search);
      } else if (browser_state_.category == 1) {
        ImGui::TextDisabled(ICON_MD_INFO " No sprites used in this room");
      } else {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No matching sprites");
      }
      if (has_filter) {
        if (ImGui::SmallButton(ICON_MD_CLEAR
                               " Clear filter##ClearWbSpriteFilter")) {
          browser_state_.search[0] = '\0';
          browser_state_.category = 0;
        }
        gui::AutoRegisterLastItem("button", "clear_sprite_filter",
                                  "Clear active sprite filter");
      }
    }
  }
  ImGui::EndChild();
}

void SpriteEditorPanel::DrawContent(bool show_room_sprites) {
  gui::AutoWidgetScope automation_scope("Dungeon/SpriteEditor");
  if (!current_room_id_ || !rooms_ || *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size())) {
    ImGui::TextDisabled("No room selected");
    return;
  }
  DrawPlacementControls();
  if (canvas_viewer_ && !canvas_viewer_->sprite_directory_problem().empty()) {
    ImGui::TextColored(gui::GetWarningVec4(), ICON_MD_WARNING " %s",
                       canvas_viewer_->sprite_directory_problem().c_str());
  }
  DrawGuardConfirmation();
  // Standalone selection stays above the library and room list. Both hosts
  // share these fields and their validation; Workbench owns its inspector.
  if (show_room_sprites && canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_) {
    const auto& selected = canvas_viewer_->object_interaction()
                               .entity_coordinator()
                               .GetSelectedEntities();
    if (selected.size() == 1 && selected.front().type == EntityType::Sprite) {
      DrawDungeonEntityInspector(*canvas_viewer_);
    }
  }
  DrawSpriteSelector(show_room_sprites);
  if (show_room_sprites) {
    ImGui::Separator();
    DrawRoomSprites();
  }
}

void SpriteEditorPanel::SetCanvasViewer(DungeonCanvasViewer* viewer) {
  if (canvas_viewer_ != viewer) {
    canvas_viewer_ = viewer;
    sprite_preview_cache_.clear();
    cached_room_id_ = -1;
    cached_game_data_ = nullptr;
    edit_feedback_error_.clear();
  }
}

void SpriteEditorPanel::SetSpritePlacedCallback(
    std::function<void(const zelda3::Sprite&)> callback) {
  sprite_placed_callback_ = std::move(callback);
}

void SpriteEditorPanel::SetOpenSelectionInspectorCallback(
    std::function<void()> callback) {
  open_selection_inspector_callback_ = std::move(callback);
}

bool SpriteEditorPanel::StartPlacingSprite(uint8_t sprite_id) {
  if (!canvas_viewer_ || !current_room_id_ || !rooms_ ||
      *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size()) ||
      canvas_viewer_->current_room_id() != *current_room_id_ ||
      !canvas_viewer_->IsObjectInteractionEnabled() ||
      canvas_viewer_->header_read_only()) {
    return false;
  }
  selected_sprite_id_ = sprite_id;
  edit_feedback_error_.clear();
  canvas_viewer_->object_interaction().SetSpritePlacementMode(true, sprite_id);
  return true;
}

bool SpriteEditorPanel::SelectRoomSpriteForEditing(size_t sprite_index,
                                                   bool open_inspector) {
  if (!canvas_viewer_ || !current_room_id_ || !rooms_ ||
      *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size()) ||
      canvas_viewer_->current_room_id() != *current_room_id_) {
    return false;
  }
  const auto& sprites = (*rooms_)[*current_room_id_].GetSprites();
  if (sprite_index >= sprites.size()) {
    return false;
  }
  edit_feedback_error_.clear();
  auto& interaction = canvas_viewer_->object_interaction();
  interaction.CancelPlacement();
  interaction.SelectEntity(EntityType::Sprite, sprite_index);
  selected_sprite_id_ = sprites[sprite_index].id();
  if (open_inspector && open_selection_inspector_callback_) {
    open_selection_inspector_callback_();
  }
  return true;
}

bool SpriteEditorPanel::ReplaceSelectedSpriteType(uint8_t new_sprite_id) {
  if (!canvas_viewer_ || !current_room_id_ || !rooms_ ||
      *current_room_id_ < 0 ||
      *current_room_id_ >= static_cast<int>(rooms_->size()) ||
      canvas_viewer_->current_room_id() != *current_room_id_ ||
      !canvas_viewer_->IsObjectInteractionEnabled() ||
      canvas_viewer_->header_read_only()) {
    return false;
  }
  auto& interaction = canvas_viewer_->object_interaction();
  const auto& selected = interaction.entity_coordinator().GetSelectedEntities();
  if (selected.size() != 1 || selected.front().type != EntityType::Sprite) {
    return false;
  }
  const size_t index = selected.front().index;
  const auto& sprites = (*rooms_)[*current_room_id_].GetSprites();
  if (index >= sprites.size()) {
    return false;
  }
  // The workbench and standalone browser share subtype and Castle job guards.
  if (!ReplacePlacedSprite(index, new_sprite_id)) {
    edit_feedback_error_ = replace_error_;
    return false;
  }
  edit_feedback_error_.clear();
  selected_sprite_id_ = new_sprite_id;
  return true;
}

void SpriteEditorPanel::DrawPlacementControls() {
  const bool placing =
      canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_ &&
      canvas_viewer_->object_interaction().IsSpritePlacementActive();
  if (placing) {
    auto& sprite_handler = canvas_viewer_->object_interaction()
                               .entity_coordinator()
                               .sprite_handler();
    const uint8_t brush_id = sprite_handler.GetSpriteId();
    const auto* room =
        rooms_ ? rooms_->GetIfLoaded(*current_room_id_) : nullptr;
    if (!room)
      return;
    const auto info = ResolveSpriteInfo(brush_id, room);
    const std::string header =
        info.is_custom
            ? absl::StrFormat("Placing %02X %s (Custom)", brush_id,
                              info.display_name)
            : absl::StrFormat("Placing %02X %s", brush_id, info.display_name);
    const float button_w = ImGui::CalcTextSize("Done (Esc)").x +
                           ImGui::GetStyle().FramePadding.x * 2.0f +
                           ImGui::GetStyle().ItemSpacing.x;
    const float label_max_w =
        std::max(1.0f, ImGui::GetContentRegionAvail().x - button_w);
    const std::string display_header =
        workbench::DungeonBrowserEllipsize(header, label_max_w);
    {
      gui::ScopedTabularFont tabular_font;
      ImGui::TextUnformatted(display_header.c_str());
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s ($%02X)%s", info.display_name.c_str(), brush_id,
                        info.is_custom ? "\nProject custom sprite" : "");
    }
    ImGui::SameLine();
    const bool done = ImGui::SmallButton("Done (Esc)");
    gui::AutoRegisterLastItem("button", "finish_sprite_placement");
    if (done) {
      canvas_viewer_->object_interaction().CancelPlacement();
      return;
    }

    int subtype = sprite_handler.GetPlacementSubtype();
    const DungeonSpriteVariants variants(
        canvas_viewer_->ProjectSpriteEntry(brush_id));
    if (variants.DrawPicker(subtype, *current_room_id_)) {
      sprite_handler.SetSpriteId(brush_id, subtype,
                                 sprite_handler.GetPlacementLayer());
    }

    const size_t sprite_count = room->GetSprites().size();
    if (sprite_count >= zelda3::kMaxTotalSprites) {
      ImGui::TextColored(gui::GetWarningVec4(),
                         ICON_MD_WARNING " Room at %zu/%zu sprite limit.",
                         sprite_count, zelda3::kMaxTotalSprites);
    } else if (sprite_count >= 16) {
      ImGui::TextColored(gui::GetWarningVec4(),
                         ICON_MD_WARNING " Room has %zu/16 vanilla sprites.",
                         sprite_count);
    }
    if (const auto load_eval = sprite_handler.EvaluateRoomSpriteLoad(brush_id);
        load_eval.has_value() &&
        load_eval->status == zelda3::SpriteLoadStatus::kMissingSheet) {
      if (load_eval->expected_primary.has_value() &&
          !load_eval->expected_primary->allowed_sheets.empty()) {
        ImGui::TextColored(
            gui::GetWarningVec4(),
            ICON_MD_WARNING " Sheet $%02X not loaded in slot %u (has $%02X).",
            load_eval->expected_primary->allowed_sheets.front(),
            load_eval->expected_primary->slot, load_eval->actual_primary_sheet);
      } else {
        ImGui::TextColored(gui::GetWarningVec4(), ICON_MD_WARNING
                           " Required sprite sheet not loaded in this room.");
      }
    }
    if (sprite_handler.was_placement_blocked()) {
      const auto& status = sprite_handler.mutation_status();
      if (!status.ok()) {
        ImGui::TextColored(gui::GetWarningVec4(), ICON_MD_ERROR_OUTLINE " %s",
                           std::string(status.message()).c_str());
      } else if (sprite_handler.placement_block_reason() ==
                 SpriteInteractionHandler::PlacementBlockReason::kSpriteLimit) {
        ImGui::TextColored(gui::GetWarningVec4(), ICON_MD_ERROR_OUTLINE
                           " Placement blocked: room sprite limit.");
      }
    }
  } else {
    ImGui::TextDisabled("Click a sprite, then the canvas.");
  }
}

bool SpriteEditorPanel::CachedSpritePreview::Draw(
    ImDrawList* draw_list, ImVec2 min, ImVec2 max,
    const std::array<SDL_Color, 256>& colors) const {
  if (HasStaticPreviewSurface() && !warning.empty()) {
    const auto size = ImGui::CalcTextSize(ICON_MD_WARNING);
    draw_list->AddText(
        ImVec2((min.x + max.x - size.x) / 2, (min.y + max.y - size.y) / 2),
        ImGui::GetColorU32(gui::GetWarningVec4()), ICON_MD_WARNING);
    return true;
  }
  if (HasStaticPreviewSurface() && bounds.w > 0 && bounds.h > 0) {
    // Use whole pixels whenever the slot can hold the native pose.
    const auto scale = std::floor(
        std::min((max.x - min.x) / bounds.w, (max.y - min.y) / bounds.h));
    if (scale >= 1) {
      const ImVec2 size(bounds.w * scale, bounds.h * scale);
      min.x = std::round((min.x + max.x - size.x) / 2);
      min.y = std::round((min.y + max.y - size.y) / 2);
      max = ImVec2(min.x + size.x, min.y + size.y);
    }
  }
  return DungeonRenderingHelpers::DrawSpritePreview(draw_list, pixels, bounds,
                                                    min, max, colors);
}

void SpriteEditorPanel::CachedSpritePreview::DrawSheetTooltip(
    const std::string& name, int id, const std::array<SDL_Color, 256>& colors,
    const char* instruction, const std::string& metadata_line) const {
  // Respect the usual tooltip delay while browsing. Alt peeks immediately.
  const auto delay = ImGui::GetIO().KeyAlt ? ImGuiHoveredFlags_None
                                           : ImGuiHoveredFlags_ForTooltip;
  if (!HasStaticPreviewSurface() ||
      !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | delay))
    return;
  PositionSheetTooltip();
  if (!ImGui::BeginTooltip())
    return;
  ImGui::Text("%s ($%02X)", name.c_str(), id);
  if (!metadata_line.empty()) {
    ImGui::TextDisabled("%s", metadata_line.c_str());
  }
  if (warning.empty()) {
    const ImVec2 size(bounds.w * 4.0f, bounds.h * 4.0f);
    ImGui::Dummy(size);
    Draw(ImGui::GetWindowDrawList(), ImGui::GetItemRectMin(),
         ImGui::GetItemRectMax(), colors);
    ImGui::SameLine();
    ImGui::TextDisabled("Static pose\n%s", source_label.empty()
                                               ? "Project preview"
                                               : source_label.c_str());
  } else {
    ImGui::TextColored(gui::GetWarningVec4(), "%s", warning.c_str());
  }
  if (instruction) {
    gui::TextWrapScope wrap(ImGui::GetCursorPosX() + 18 * ImGui::GetFontSize());
    ImGui::TextUnformatted(instruction);
  }
  ImGui::EndTooltip();
}

const SpriteEditorPanel::CachedSpritePreview&
SpriteEditorPanel::GetOrCreateSpritePreview(int sprite_id,
                                            const zelda3::Room& room) {
  const project::YazeProject* project =
      canvas_viewer_ ? canvas_viewer_->project() : nullptr;
  const std::string_view hack_name =
      project != nullptr && project->hack_manifest.loaded()
          ? std::string_view(project->hack_manifest.hack_name())
          : std::string_view{};
  const auto* game_data =
      canvas_viewer_ ? canvas_viewer_->game_data() : room.game_data();
  const bool resources_changed = sprite_preview_resources_.SetContext(
      project ? project->filepath : std::string{},
      project ? project->GetAbsolutePath(project->assets_folder)
              : std::string{},
      hack_name,
      project ? project->GetAbsolutePath(project->code_folder) : std::string{});
  if (resources_changed || cached_room_id_ != room.id() ||
      cached_spriteset_ != room.spriteset() ||
      cached_graphics_revision_ != room.graphics_revision() ||
      cached_game_data_ != game_data) {
    sprite_preview_cache_.clear();
    cached_room_id_ = room.id();
    cached_spriteset_ = room.spriteset();
    cached_graphics_revision_ = room.graphics_revision();
    cached_game_data_ = game_data;
  }

  // The picker shows a sprite before it is placed, so it has no subtype yet.
  const zelda3::SpritePreviewPlacement placement{
      zelda3::SpritePreviewScope::kDungeon, std::nullopt,
      static_cast<uint16_t>(room.id())};
  const auto* override_layout = zelda3::SpriteOamRegistry::GetProjectPreview(
      static_cast<uint8_t>(sprite_id), hack_name, placement);
  const bool is_custom = ResolveSpriteInfo(sprite_id, nullptr).is_custom;
  // Do not force a hardcoded vanilla OAM layout onto a custom project sprite
  // that lacks a project preview override.
  const auto* preview_layout =
      override_layout != nullptr
          ? override_layout
          : (is_custom
                 ? nullptr
                 : zelda3::SpriteOamRegistry::ResolvePreviewLayout(
                       static_cast<uint8_t>(sprite_id), hack_name, placement));
  const auto sheet_revision =
      preview_layout ? preview_layout->SheetRevision(game_data) : 0;
  auto it = sprite_preview_cache_.find(sprite_id);
  if (it != sprite_preview_cache_.end() &&
      it->second.sheet_revision == sheet_revision &&
      it->second.is_custom == is_custom) {
    return it->second;
  }

  CachedSpritePreview cached;
  cached.sheet_revision = sheet_revision;
  cached.is_custom = is_custom;
  zelda3::Sprite sprite;
  sprite.set_id(static_cast<uint8_t>(sprite_id));

  const auto& room_gfx = room.get_gfx_buffer();
  const std::span<const uint8_t> room_gfx_span(room_gfx.data(),
                                               room_gfx.size());
  const auto resource =
      sprite_preview_resources_.GetGraphics(preview_layout, game_data);
  if (override_layout != nullptr) {
    // Project preview overrides (decoded sheet, external OBJ page, or room
    // spriteset) render through RenderSpritePreview so thumbnails receive the
    // cropped opaque pose and explicit missing-resource / empty warnings.
    auto image = zelda3::RenderSpritePreview(sprite, room_gfx_span,
                                             override_layout, resource);
    cached.is_project_override = true;
    cached.status = image.status;
    cached.bounds = {0, 0, image.width, image.height};
    cached.pixels = std::move(image.indices);
    if (override_layout->graphics_sheet) {
      cached.sheet = override_layout->graphics_sheet;
      cached.source_label = absl::StrFormat("Sheet $%02X", *cached.sheet);
      if (image.status != zelda3::SpritePreviewStatus::kOk) {
        cached.warning =
            image.status == zelda3::SpritePreviewStatus::kMissingResource
                ? absl::StrFormat("Sheet $%02X is unavailable.", *cached.sheet)
                : absl::StrFormat("No visible pose on sheet $%02X.",
                                  *cached.sheet);
      }
    } else if (override_layout->NeedsArt()) {
      cached.resource_name = std::string(override_layout->ArtName());
      cached.source_label = absl::StrFormat("Asset %s", cached.resource_name);
      if (image.status != zelda3::SpritePreviewStatus::kOk) {
        cached.warning =
            image.status == zelda3::SpritePreviewStatus::kMissingResource
                ? absl::StrFormat("Requires external graphics (%s).",
                                  cached.resource_name)
                : absl::StrFormat("No visible pose in %s.",
                                  cached.resource_name);
      }
    } else if (override_layout->unavailable_reason != nullptr) {
      cached.source_label = "No static preview";
      cached.warning = override_layout->unavailable_reason;
    } else {
      cached.source_label = "Room spriteset";
      if (image.status != zelda3::SpritePreviewStatus::kOk) {
        cached.warning = "No visible pose in this room's spriteset.";
      }
    }
  } else {
    sprite.RenderPreviewGraphics(room_gfx_span, preview_layout, resource);
    if (sprite.IsOverlord()) {
      cached.status = zelda3::SpritePreviewStatus::kOverlord;
    } else if (preview_layout != nullptr
                   ? preview_layout->unavailable_reason != nullptr
                   : sprite.preview_is_placeholder()) {
      cached.status = zelda3::SpritePreviewStatus::kPlaceholder;
    } else if (sprite.preview_graphics() != nullptr &&
               !sprite.preview_graphics()->empty()) {
      cached.status = zelda3::SpritePreviewStatus::kOk;
    } else {
      cached.status = zelda3::SpritePreviewStatus::kEmpty;
    }
    if (sprite.preview_graphics() != nullptr &&
        !sprite.preview_graphics()->empty()) {
      cached.pixels = *sprite.preview_graphics();
      cached.bounds = sprite.preview_bounds();
    }
    if (preview_layout != nullptr &&
        preview_layout->unavailable_reason != nullptr) {
      cached.warning = preview_layout->unavailable_reason;
    }
  }
  auto [inserted_it, _] =
      sprite_preview_cache_.insert_or_assign(sprite_id, std::move(cached));
  return inserted_it->second;
}

void SpriteEditorPanel::DrawSpriteLibrary(bool split_for_room_list,
                                          ImGuiChildFlags child_flags,
                                          bool show_click_instruction) {
  constexpr const char* categories[] = {"All sprites", "Used here",
                                        "Custom / Project", "Placeable"};
  workbench::DrawDungeonBrowserControls(browser_state_, categories);
  snprintf(search_filter_, sizeof(search_filter_), "%s", browser_state_.search);

  auto& room = (*rooms_)[*current_room_id_];
  if (browser_state_.category == kCategoryPlaceable)
    UpdateFit(room, std::nullopt);
  std::vector<SpriteCatalogEntryInfo> entries;
  entries.reserve(256);
  for (int id = 0; id < 256; ++id) {
    auto info = ResolveSpriteInfo(id, &room);
    if (browser_state_.category == kCategoryUsedHere && info.placed_count == 0)
      continue;
    if (browser_state_.category == kCategoryProjectCustom && !info.is_custom)
      continue;
    if (browser_state_.category == kCategoryPlaceable &&
        FitFor(id).fit == sprite_roster::Fit::kIncompatible)
      continue;
    if (MatchesQuery(browser_state_.search, info))
      entries.push_back(std::move(info));
  }
  if (browser_state_.sort == 1) {
    std::stable_sort(entries.begin(), entries.end(),
                     [](const auto& a, const auto& b) {
                       return workbench::DungeonBrowserFold(a.display_name) <
                              workbench::DungeonBrowserFold(b.display_name);
                     });
  }

  if (!edit_feedback_error_.empty()) {
    ImGui::TextColored(gui::GetWarningVec4(), ICON_MD_ERROR_OUTLINE " %s",
                       edit_feedback_error_.c_str());
  }

  const bool can_place =
      canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_ &&
      canvas_viewer_->IsObjectInteractionEnabled() &&
      !canvas_viewer_->header_read_only();
  std::optional<size_t> selected_room_sprite_index;
  std::optional<uint8_t> selected_room_sprite_id;
  if (canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_) {
    const auto& selected = canvas_viewer_->object_interaction()
                               .entity_coordinator()
                               .GetSelectedEntities();
    if (selected.size() == 1 && selected.front().type == EntityType::Sprite &&
        selected.front().index < room.GetSprites().size()) {
      selected_room_sprite_index = selected.front().index;
      selected_room_sprite_id =
          room.GetSprites()[*selected_room_sprite_index].id();
    }
  }

  const float list_height =
      split_for_room_list
          ? std::max(1.0f,
                     std::max(1.0f, ImGui::GetContentRegionAvail().y) * 0.55f)
          : 0.0f;
  const auto colors = zelda3::BuildDungeonSpriteRenderPalette(
      room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);
  if (ImGui::BeginChild("##SpriteLibrary", ImVec2(0, list_height),
                        child_flags)) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float min_icon_w =
        std::max(ImGui::GetFrameHeight() * 2.4f, ImGui::GetFontSize() * 4.2f);
    const int cols = std::max(
        1, static_cast<int>((avail_w + spacing) / (min_icon_w + spacing)));
    const float icon_w = std::max(
        1.0f, (avail_w - (cols - 1) * spacing) / static_cast<float>(cols));
    int col = 0;

    {
      gui::DisabledScope disabled_place(!can_place);
      for (const auto& info : entries) {
        const int id = info.id;
        gui::IdScope sprite_scope(id);
        auto draw_preview = [&, id = id](ImVec2 pos, ImVec2 size) {
          const auto& preview = GetOrCreateSpritePreview(id, room);
          if (preview.HasStaticPreviewSurface() || !preview.pixels.empty()) {
            return preview.Draw(draw_list, pos,
                                ImVec2(pos.x + size.x, pos.y + size.y), colors);
          }
          if (show_click_instruction) {
            draw_list->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y),
                               ImGui::GetColorU32(theme.agent.status_inactive),
                               2.0f);
          }
          return false;
        };

        std::string badge;
        if (browser_state_.view == workbench::DungeonBrowserView::kIcons) {
          badge = info.is_custom ? absl::StrFormat("%02X*", id)
                                 : absl::StrFormat("%02X", id);
        } else if (info.is_custom && info.placed_count > 0) {
          badge = absl::StrFormat("%02X · Custom · x%d", id, info.placed_count);
        } else if (info.is_custom) {
          badge = absl::StrFormat("%02X · Custom", id);
        } else if (info.placed_count > 0) {
          badge = absl::StrFormat("%02X · x%d", id, info.placed_count);
        } else {
          badge = absl::StrFormat("%02X", id);
        }

        bool picked = false;
        if (browser_state_.view == workbench::DungeonBrowserView::kIcons) {
          picked = workbench::DrawDungeonBrowserIcon(
              id, info.display_name, selected_sprite_id_ == id, icon_w,
              draw_preview, badge, false);
          ++col;
          if (col < cols) {
            ImGui::SameLine(0.0f, spacing);
          } else {
            col = 0;
          }
        } else {
          picked = workbench::DrawDungeonBrowserRow(id, info.display_name,
                                                    selected_sprite_id_ == id,
                                                    draw_preview, badge, false);
        }
        gui::AutoRegisterLastItem("selectable",
                                  absl::StrFormat("place_sprite_%02X", id));

        if (ImGui::BeginPopupContextItem("##SpriteLibCtx")) {
          if (ImGui::MenuItem("Place Sprite", nullptr, false, can_place)) {
            StartPlacingSprite(static_cast<uint8_t>(id));
          }
          if (selected_room_sprite_index.has_value() &&
              *selected_room_sprite_id != static_cast<uint8_t>(id)) {
            const std::string replace_label =
                absl::StrFormat("Replace Selected ($%02X -> $%02X)",
                                *selected_room_sprite_id, id);
            if (ImGui::MenuItem(replace_label.c_str(), nullptr, false,
                                can_place)) {
              ReplaceSelectedSpriteType(static_cast<uint8_t>(id));
            }
          }
          if (info.placed_count > 0 && canvas_viewer_ != nullptr) {
            std::vector<size_t> placed_indices;
            const auto& room_sprites = room.GetSprites();
            for (size_t i = 0; i < room_sprites.size(); ++i) {
              if (room_sprites[i].id() == id) {
                placed_indices.push_back(i);
              }
            }
            if (placed_indices.size() == 1) {
              const auto& placed = room_sprites[placed_indices.front()];
              const std::string edit_label = absl::StrFormat(
                  "Edit Existing (%d,%d)", placed.x(), placed.y());
              if (ImGui::MenuItem(edit_label.c_str())) {
                SelectRoomSpriteForEditing(placed_indices.front(),
                                           /*open_inspector=*/true);
              }
            } else if (placed_indices.size() > 1 &&
                       ImGui::BeginMenu("Edit Existing")) {
              for (size_t idx : placed_indices) {
                const auto& placed = room_sprites[idx];
                const std::string item_label =
                    absl::StrFormat("#%zu (%d,%d) L%d", idx, placed.x(),
                                    placed.y(), placed.layer());
                if (ImGui::MenuItem(item_label.c_str())) {
                  SelectRoomSpriteForEditing(idx, /*open_inspector=*/true);
                }
              }
              ImGui::EndMenu();
            }
          }
          if (ImGui::MenuItem("Copy Sprite ID")) {
            const std::string hex = absl::StrFormat("0x%02X", id);
            ImGui::SetClipboardText(hex.c_str());
          }
          ImGui::EndPopup();
        }

        if (picked && can_place) {
          StartPlacingSprite(static_cast<uint8_t>(id));
        }

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          std::string metadata;
          if (info.is_custom) {
            metadata =
                info.is_new_slot ? "New project sprite" : "Project sprite";
            if (!info.vanilla_name.empty() &&
                info.vanilla_name != info.display_name) {
              metadata += absl::StrFormat(" (vanilla: %s)", info.vanilla_name);
            }
          }
          if (!info.group.empty()) {
            if (!metadata.empty())
              metadata += " · ";
            metadata += info.group;
          }
          if (info.placed_count > 0) {
            if (!metadata.empty())
              metadata += " · ";
            metadata += absl::StrFormat("In room: %d", info.placed_count);
          }
          if (info.variant_count > 0) {
            if (!metadata.empty())
              metadata += " · ";
            metadata += absl::StrFormat("%d subtype%s", info.variant_count,
                                        info.variant_count == 1 ? "" : "s");
            if (const auto* entry = canvas_viewer_
                                        ? canvas_viewer_->ProjectSpriteEntry(id)
                                        : nullptr) {
              const auto roles = entry->VariantSummary(true);
              if (!roles.empty())
                metadata += "\n" + roles;
            }
          }
          const char* instruction = nullptr;
          if (show_click_instruction) {
            instruction = can_place
                              ? "Click, then click the room to place."
                              : "Select an editable room to place sprites.";
          }
          const auto& preview = GetOrCreateSpritePreview(id, room);
          if (preview.HasStaticPreviewSurface()) {
            preview.DrawSheetTooltip(info.display_name, id, colors, instruction,
                                     metadata);
          } else {
            std::string tip =
                absl::StrFormat("%s ($%02X)", info.display_name, id);
            if (!metadata.empty()) {
              tip += "\n" + metadata;
            }
            if (preview.status == zelda3::SpritePreviewStatus::kOverlord) {
              tip += "\nOverlord spawner (no sprite art)";
            } else if (preview.status ==
                       zelda3::SpritePreviewStatus::kPlaceholder) {
              tip += "\n";
              tip += preview.warning.empty() ? "No static preview routine"
                                             : preview.warning;
            }
            if (instruction) {
              tip += "\n";
              tip += instruction;
            }
            ImGui::SetTooltip("%s", tip.c_str());
          }
        }
      }
    }

    if (entries.empty()) {
      const bool has_filter =
          browser_state_.search[0] != '\0' || browser_state_.category != 0;
      ImGui::Spacing();
      if (browser_state_.search[0] != '\0') {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No sprites match \"%s\"",
                            browser_state_.search);
      } else if (browser_state_.category == kCategoryUsedHere) {
        ImGui::TextDisabled(ICON_MD_INFO " No sprites used in this room");
      } else if (browser_state_.category == kCategoryProjectCustom) {
        ImGui::TextDisabled(ICON_MD_INFO " No custom project sprites found");
      } else {
        ImGui::TextDisabled(ICON_MD_SEARCH_OFF " No matching sprites");
      }
      if (has_filter) {
        if (ImGui::SmallButton(ICON_MD_CLEAR
                               " Clear filter##ClearSpriteFilter")) {
          browser_state_.search[0] = '\0';
          search_filter_[0] = '\0';
          browser_state_.category = kCategoryAll;
        }
        gui::AutoRegisterLastItem("button", "clear_sprite_filter",
                                  "Clear active sprite filter");
      }
    }
  }
  ImGui::EndChild();
}

void SpriteEditorPanel::DrawSpriteSelector(bool show_room_sprites) {
  DrawSpriteLibrary(/*split_for_room_list=*/show_room_sprites,
                    ImGuiChildFlags_Borders, /*show_click_instruction=*/true);
}

void SpriteEditorPanel::DrawRoomSprites() {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  auto& room = (*rooms_)[*current_room_id_];
  auto& sprites = room.GetSprites();
  int selected_sprite_list_index = -1;
  if (canvas_viewer_) {
    const auto& selected_entities = canvas_viewer_->object_interaction()
                                        .entity_coordinator()
                                        .GetSelectedEntities();
    if (selected_entities.size() == 1 &&
        selected_entities.front().type == EntityType::Sprite) {
      selected_sprite_list_index =
          static_cast<int>(selected_entities.front().index);
    }
  }

  // Sprite count with limit warning
  int sprite_count = static_cast<int>(sprites.size());
  ImVec4 count_color = sprite_count > 16 ? theme.error : theme.text_primary;
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::TextColored(count_color, ICON_MD_LIST " Room Sprites: %d/16",
                       sprite_count);
  }
  if (selected_sprite_list_index >= 0 && open_selection_inspector_callback_) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW " Inspect Selected")) {
      open_selection_inspector_callback_();
    }
  }

  if (sprite_count > 16) {
    ImGui::SameLine();
    ImGui::TextColored(theme.warning, ICON_MD_WARNING);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          tr("Room exceeds sprite limit (16 max)!\n"
             "This may cause game crashes."));
    }
  }

  if (sprites.empty()) {
    ImGui::TextColored(theme.text_secondary,
                       ICON_MD_INFO " No sprites in this room");
    return;
  }

  // Split view: list on top, properties below
  float available = ImGui::GetContentRegionAvail().y;
  float list_height =
      std::max(ImGui::GetFrameHeight() * 4.0f, available * 0.4f);

  const auto sprite_colors = zelda3::BuildDungeonSpriteRenderPalette(
      room, canvas_viewer_ ? canvas_viewer_->game_data() : nullptr);
  const ImGuiStyle& style = ImGui::GetStyle();
  const float line_h = ImGui::GetTextLineHeight();
  const float pad = std::max(2.0f, style.FramePadding.y * 0.5f);
  const float row_height =
      std::max(ImGui::GetFrameHeight() + 2.0f, line_h + pad * 2.0f + 4.0f);
  const float preview_dim = std::max(16.0f, row_height - pad * 2.0f);
  const bool can_edit_room =
      canvas_viewer_ &&
      canvas_viewer_->current_room_id() == *current_room_id_ &&
      canvas_viewer_->IsObjectInteractionEnabled() &&
      !canvas_viewer_->header_read_only();
  ImGui::BeginChild("##SpriteList", ImVec2(0, list_height),
                    ImGuiChildFlags_Borders);
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  for (size_t i = 0; i < sprites.size(); ++i) {
    const auto& sprite = sprites[i];
    bool is_selected = (selected_sprite_list_index == static_cast<int>(i));

    gui::IdScope sprite_scope(static_cast<int>(i));

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool row_selected =
        ImGui::Selectable("##row", is_selected, 0, ImVec2(0, row_height));
    const ImVec2 row_max = ImGui::GetItemRectMax();
    gui::AutoRegisterLastItem("selectable",
                              absl::StrFormat("sprite_row_%zu", i),
                              "Select a sprite in the current dungeon room");
    if (row_selected) {
      SelectRoomSpriteForEditing(i, /*open_inspector=*/false);
    }
    if (ImGui::BeginPopupContextItem("##RoomSpriteCtx")) {
      if (ImGui::MenuItem("Inspect", nullptr, false,
                          canvas_viewer_ != nullptr)) {
        SelectRoomSpriteForEditing(i, /*open_inspector=*/true);
      }
      if (ImGui::MenuItem("Place Another", nullptr, false, can_edit_room)) {
        StartPlacingSprite(sprite.id());
      }
      if (ImGui::MenuItem("Copy Sprite ID")) {
        const std::string hex = absl::StrFormat("0x%02X", sprite.id());
        ImGui::SetClipboardText(hex.c_str());
      }
      if (ImGui::MenuItem(ICON_MD_DELETE " Delete", nullptr, false,
                          can_edit_room)) {
        RequestDeletePlacedSprite(i);
      }
      ImGui::EndPopup();
    }

    auto info = ResolveSpriteInfo(sprite.id(), nullptr);
    const DungeonSpriteVariants variants(
        canvas_viewer_ ? canvas_viewer_->ProjectSpriteEntry(sprite.id())
                       : nullptr);
    if (const auto* variant = variants.Find(sprite.subtype()))
      info.display_name = variant->label;
    const auto& preview = GetOrCreateSpritePreview(sprite.id(), room);
    const ImVec2 preview_min(p0.x + pad, p0.y + pad);
    const ImVec2 preview_max(preview_min.x + preview_dim,
                             preview_min.y + preview_dim);
    preview.Draw(draw_list, preview_min, preview_max, sprite_colors);
    if (preview.HasStaticPreviewSurface() && ImGui::IsItemHovered())
      preview.DrawSheetTooltip(info.display_name, sprite.id(), sprite_colors);

    std::string label =
        absl::StrFormat("[%02X] %s", sprite.id(), info.display_name);
    if (info.is_custom) {
      label += " *";
    }
    if (sprite.key_drop() == 1) {
      label += " " ICON_MD_KEY;
    } else if (sprite.key_drop() == 2) {
      label += " " ICON_MD_VPN_KEY;
    }
    if (sprite.IsOverlord()) {
      label += " " ICON_MD_STAR;
    }

    std::string pos_text =
        absl::StrFormat("(%d,%d) L%d", sprite.x(), sprite.y(), sprite.layer());
    ImVec2 pos_size(0.0f, 0.0f);
    {
      gui::ScopedTabularFont tabular_font;
      pos_size = ImGui::CalcTextSize(pos_text.c_str());
    }
    const float gap = std::max(4.0f, style.ItemInnerSpacing.x);
    const float right_margin = pad * 2.0f;
    const float label_x = preview_max.x + gap;
    const float pos_x = row_max.x - pos_size.x - right_margin;
    const float avail_label_w = std::max(0.0f, pos_x - gap - label_x);
    const std::string display_label =
        workbench::DungeonBrowserEllipsize(label, avail_label_w);
    const float text_y = p0.y + (row_height - line_h) * 0.5f;

    draw_list->AddText(ImVec2(label_x, text_y),
                       ImGui::GetColorU32(is_selected ? theme.text_primary
                                                      : theme.text_secondary),
                       display_label.c_str());

    if (pos_x > label_x + gap) {
      gui::ScopedTabularFont tabular_font;
      draw_list->AddText(ImVec2(pos_x, text_y),
                         ImGui::GetColorU32(theme.text_secondary),
                         pos_text.c_str());
    }
  }
  ImGui::EndChild();
}

SpriteEditorPanel::SpriteCatalogEntryInfo SpriteEditorPanel::ResolveSpriteInfo(
    int sprite_id, const zelda3::Room* room) const {
  SpriteCatalogEntryInfo info;
  info.id = sprite_id;
  if (sprite_id < 0 || sprite_id > 0xFF) {
    return info;
  }

  const project::YazeProject* project =
      canvas_viewer_ ? canvas_viewer_->project() : nullptr;
  const auto labels = dungeon_project_labels::LabelsForProject(project);
  const auto resolved =
      labels.ResolveLabel(zelda3::ResourceType::kSprite, sprite_id);

  const zelda3::SpriteDirectoryEntry* dir_entry =
      canvas_viewer_ ? canvas_viewer_->ProjectSpriteEntry(sprite_id) : nullptr;
  const bool catalog_custom =
      dir_entry != nullptr &&
      dir_entry->status != zelda3::SpriteIdStatus::kVanilla;

  const std::string_view hack_name =
      project != nullptr && project->hack_manifest.loaded()
          ? std::string_view(project->hack_manifest.hack_name())
          : std::string_view{};
  const auto* override_layout =
      zelda3::SpriteOamRegistry::GetDungeonPreviewOverride(
          static_cast<uint8_t>(sprite_id), hack_name);

  info.vanilla_name = (dir_entry != nullptr && !dir_entry->vanilla_name.empty())
                          ? dir_entry->vanilla_name
                          : resolved.default_name;
  info.has_preview_override = (override_layout != nullptr);
  info.is_custom =
      resolved.from_project || catalog_custom || info.has_preview_override;
  info.is_new_slot =
      dir_entry != nullptr && dir_entry->status == zelda3::SpriteIdStatus::kNew;
  if (dir_entry != nullptr) {
    info.group = dir_entry->group;
    info.variant_count = static_cast<int>(dir_entry->variants.size());
  }

  if (resolved.from_project) {
    info.display_name = resolved.name;
  } else if (dir_entry != nullptr && !dir_entry->project_name.empty()) {
    info.display_name = dir_entry->project_name;
  } else if (override_layout != nullptr && override_layout->name != nullptr &&
             override_layout->name[0] != '\0') {
    info.display_name = override_layout->name;
  } else {
    info.display_name = resolved.name;
  }

  if (room != nullptr) {
    for (const auto& sprite : room->GetSprites()) {
      if (sprite.id() == sprite_id) {
        ++info.placed_count;
      }
    }
  }
  return info;
}

std::string SpriteEditorPanel::SpriteName(int sprite_id) const {
  return ResolveSpriteInfo(sprite_id, nullptr).display_name;
}

bool SpriteEditorPanel::MatchesQuery(std::string_view query,
                                     const SpriteCatalogEntryInfo& info) const {
  if (query.empty()) {
    return true;
  }
  if (workbench::DungeonBrowserMatches(query, info.id, info.display_name)) {
    return true;
  }
  const std::string folded = workbench::DungeonBrowserFold(query);
  if (!info.vanilla_name.empty() &&
      workbench::DungeonBrowserFold(info.vanilla_name).find(folded) !=
          std::string::npos) {
    return true;
  }
  if (!info.group.empty() &&
      workbench::DungeonBrowserFold(info.group).find(folded) !=
          std::string::npos) {
    return true;
  }
  if (const auto* catalog = canvas_viewer_
                                ? canvas_viewer_->ProjectSpriteEntry(info.id)
                                : nullptr) {
    const auto& entry = *catalog;
    for (const auto& asm_name : entry.asm_names) {
      if (workbench::DungeonBrowserFold(asm_name).find(folded) !=
          std::string::npos) {
        return true;
      }
    }
    for (const auto& variant : entry.variants) {
      if (workbench::DungeonBrowserFold(variant.label).find(folded) !=
              std::string::npos ||
          workbench::DungeonBrowserFold(variant.subtype_const).find(folded) !=
              std::string::npos) {
        return true;
      }
    }
  }
  return false;
}

bool SpriteEditorPanel::MatchesFilter(int sprite_id) const {
  return MatchesQuery(search_filter_, ResolveSpriteInfo(sprite_id, nullptr));
}

}  // namespace editor
}  // namespace yaze
