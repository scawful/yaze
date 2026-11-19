#include "app/editor/agent/play_session.h"

#include <atomic>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <system_error>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace {

using nlohmann::json;
namespace fs = std::filesystem;

bool IsOracleRoot(const fs::path& root) {
  std::error_code error;
  return fs::is_regular_file(root / "Data" / "debug" / "checkpoints.json",
                             error) ||
         fs::is_regular_file(
             root / "Data" / "debug" / "save_state_library.json", error);
}

std::string JsonText(const json& object, const char* key) {
  if (!object.is_object() || !object.contains(key))
    return {};
  const json& value = object.at(key);
  if (value.is_string())
    return value.get<std::string>();
  if (value.is_number_integer())
    return std::to_string(value.get<long long>());
  if (value.is_number_unsigned())
    return std::to_string(value.get<unsigned long long>());
  return {};
}

bool SafeRelative(std::string_view text) {
  if (text.empty() || text.size() > 512 ||
      text.find('\\') != std::string_view::npos)
    return false;
  const fs::path path{std::string(text)};
  if (path.is_absolute())
    return false;
  for (const fs::path& part : path) {
    if (part.empty() || part == "." || part == "..")
      return false;
  }
  return true;
}

std::string Slash(std::string text) {
  for (char& ch : text)
    if (ch == '\\')
      ch = '/';
  return text;
}

bool Allowed(std::string_view text,
             std::initializer_list<std::string_view> values) {
  for (const std::string_view value : values) {
    if (text == value)
      return true;
  }
  return false;
}

std::string ReadFile(const fs::path& path, std::string* error) {
  std::error_code io;
  if (fs::is_symlink(path, io)) {
    *error = path.string() + " is a symlink";
    return {};
  }
  std::ifstream in(path);
  if (!in) {
    *error = "Could not read " + path.string();
    return {};
  }
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

}  // namespace

fs::path FindOracleProjectRoot() {
  const char* keys[] = {"OOS_ROOT", "ORACLE_OF_SECRETS_ROOT",
                        "MESEN2_PROJECT_ROOT"};
  for (const char* key : keys) {
    if (const char* value = std::getenv(key)) {
      const fs::path root(value);
      if (IsOracleRoot(root))
        return root;
    }
  }
  if (const char* home = std::getenv("HOME")) {
    const fs::path root =
        fs::path(home) / "src" / "hobby" / "oracle-of-secrets";
    if (IsOracleRoot(root))
      return root;
  }
  return {};
}

FeatureSavestateCatalog LoadFeatureSavestates(const fs::path& oracle_root) {
  FeatureSavestateCatalog catalog;
  catalog.oracle_root = oracle_root;
  catalog.library_root = "Roms/SaveStates/library";
  if (oracle_root.empty()) {
    catalog.errors.push_back("Oracle project root was not found");
    return catalog;
  }
  const fs::path path =
      oracle_root / "Data" / "debug" / "save_state_library.json";
  if (!fs::is_regular_file(path)) {
    catalog.errors.push_back("Missing save_state_library.json");
    return catalog;
  }
  std::string error;
  const std::string text = ReadFile(path, &error);
  if (!error.empty()) {
    catalog.errors.push_back(error);
    return catalog;
  }
  const json parsed = json::parse(text, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object() ||
      !parsed.contains("entries") || !parsed.at("entries").is_array()) {
    catalog.errors.push_back("save_state_library.json has no entries");
    return catalog;
  }
  const std::string declared = JsonText(parsed, "library_root");
  if (SafeRelative(declared))
    catalog.library_root = declared;
  for (const json& item : parsed.at("entries")) {
    if (!item.is_object())
      continue;
    const std::string id = JsonText(item, "id");
    if (id.empty())
      continue;
    FeatureSavestate state;
    state.id = id;
    state.label = JsonText(item, "label");
    state.location.clear();
    if (item.contains("meta") && item.at("meta").is_object()) {
      if (state.label.empty())
        state.label = JsonText(item.at("meta"), "label");
      state.location = JsonText(item.at("meta"), "location");
    }
    if (item.contains("metadata") && item.at("metadata").is_object() &&
        state.location.empty()) {
      state.location = JsonText(item.at("metadata"), "location");
    }
    if (state.label.empty())
      state.label = JsonText(item, "description");
    if (state.label.empty())
      state.label = id;
    state.status = JsonText(item, "status");
    if (state.status.empty())
      state.status = "draft";
    std::string raw = Slash(JsonText(item, "state_path"));
    if (raw.empty()) {
      raw = Slash(JsonText(item, "path"));
      if (!raw.empty() && raw.find('/') == std::string::npos &&
          !(raw.size() > 1 && raw[1] == ':')) {
        raw = catalog.library_root + "/" + raw;
      }
    }
    const bool absolute =
        !raw.empty() && (raw[0] == '/' || (raw.size() > 2 && raw[1] == ':'));
    if (!raw.empty() && !absolute && !SafeRelative(raw))
      raw.clear();
    state.state_path = raw;
    if (item.contains("tags") && item.at("tags").is_array()) {
      for (const json& tag : item.at("tags")) {
        if (tag.is_string())
          state.tags.push_back(tag.get<std::string>());
      }
    }
    catalog.states.push_back(std::move(state));
  }
  return catalog;
}

fs::path ResolveFeatureSavestatePath(const fs::path& oracle_root,
                                     const FeatureSavestate& state) {
  if (state.state_path.empty())
    return {};
  const fs::path raw(state.state_path);
  if (raw.is_absolute())
    return raw.lexically_normal();
  if (!SafeRelative(state.state_path) || oracle_root.empty())
    return {};
  return (oracle_root / raw).lexically_normal();
}

fs::path PlayFeedbackFile(const fs::path& review_boards_dir) {
  return review_boards_dir / std::string(kPlayFeedbackBoardId) /
         absl::StrCat("feedback-", kPlayFeedbackBoardId, ".json");
}

absl::Status AppendPlayFeedback(const fs::path& review_boards_dir,
                                std::string_view decision,
                                std::string_view category,
                                std::string_view comment,
                                const PlayContext& play,
                                std::string_view at_utc) {
  if (review_boards_dir.empty())
    return absl::InvalidArgumentError("Review boards directory is empty");
  if (!Allowed(decision, {"comment", "needs_changes", "looks_good"}))
    return absl::InvalidArgumentError("Unknown decision");
  if (!Allowed(category, {"bug", "review", "general", "layout"}))
    return absl::InvalidArgumentError("Unknown category");
  if (!play.source.empty() &&
      !Allowed(play.source,
               {kPlaySourceYaze, kPlaySourceDesktop, kPlaySourceAndroid}))
    return absl::InvalidArgumentError("Unknown feedback source");
  if (comment.size() > 4000)
    return absl::InvalidArgumentError("Comment is too long");
  if (decision != "looks_good" && comment.empty())
    return absl::InvalidArgumentError("Write a comment first");

  const fs::path target = PlayFeedbackFile(review_boards_dir);
  std::error_code error;
  if (fs::is_symlink(target, error) ||
      fs::is_symlink(target.parent_path(), error))
    return absl::FailedPreconditionError("In-play feedback path is a symlink");
  fs::create_directories(target.parent_path(), error);
  if (error)
    return absl::UnavailableError(
        "Could not create the in-play feedback folder");

  json history = json::array();
  json answers = json::object();
  if (fs::is_regular_file(target, error)) {
    std::string read_error;
    const std::string existing = ReadFile(target, &read_error);
    if (!read_error.empty())
      return absl::FailedPreconditionError(read_error);
    const json parsed = json::parse(existing, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object() ||
        !parsed.contains("history") || !parsed.at("history").is_array() ||
        JsonText(parsed, "id") != kPlayFeedbackBoardId) {
      return absl::FailedPreconditionError(
          "Existing in-play feedback is not the in-play board");
    }
    const std::string schema = JsonText(parsed, "schema");
    if (!schema.empty() && schema != "yaze.review_board_feedback.v1" &&
        schema != "yaze.review_board_feedback.v2") {
      return absl::FailedPreconditionError(
          "Existing feedback schema is unknown");
    }
    history = parsed.at("history");
    if (parsed.contains("answers") && parsed.at("answers").is_object())
      answers = parsed.at("answers");
  }

  const std::string at =
      at_utc.empty() ? absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", absl::Now(),
                                        absl::UTCTimeZone())
                     : std::string(at_utc);
  json row = {{"at", at},
              {"decision", decision},
              {"category", category},
              {"comment", comment},
              {"answers", json::object()}};
  if (!play.empty()) {
    json play_json = json::object();
    if (!play.source.empty())
      play_json["source"] = play.source;
    if (!play.kind.empty() || !play.id.empty() || !play.label.empty()) {
      play_json["jump"] = {
          {"kind", play.kind}, {"id", play.id}, {"label", play.label}};
    }
    if (!play.savestate.empty())
      play_json["savestate"] = play.savestate;
    row["play"] = std::move(play_json);
  }
  history.push_back(std::move(row));
  std::string status = "commented";
  for (auto it = history.rbegin(); it != history.rend(); ++it) {
    const std::string prior = JsonText(*it, "decision");
    if (prior == "looks_good" || prior == "needs_changes") {
      status = prior;
      break;
    }
  }
  const json feedback = {{"schema", "yaze.review_board_feedback.v2"},
                         {"play_schema", kPlayFeedbackSchema},
                         {"id", kPlayFeedbackBoardId},
                         {"status", status},
                         {"answers", answers},
                         {"history", history}};
  const std::string text = feedback.dump(2) + "\n";

  static std::atomic<uint64_t> counter{0};
  const fs::path temp(target.string() +
                      absl::StrFormat(".tmp-%u", counter.fetch_add(1)));
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
    if (!out) {
      out.close();
      fs::remove(temp, error);
      return absl::UnavailableError("Could not write in-play feedback");
    }
  }
  fs::rename(temp, target, error);
  if (error) {
    fs::remove(temp, error);
    return absl::UnavailableError("Could not replace in-play feedback");
  }
  return absl::OkStatus();
}

}  // namespace yaze::editor
