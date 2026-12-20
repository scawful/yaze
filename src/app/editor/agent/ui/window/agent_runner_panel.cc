#include "app/editor/agent/ui/window/agent_runner_panel.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "cli/service/ai/cli_harness_service.h"
#include "cli/service/ai/provider_ids.h"
#include "cli/service/ai/subprocess_runner.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"

namespace yaze::editor {
namespace {

const char* SpinnerGlyph(double elapsed_sec) {
  static constexpr const char* kFrames[] = {"|", "/", "-", "\\"};
  const size_t idx = static_cast<size_t>(elapsed_sec * 8.0) % 4;
  return kFrames[idx];
}

std::string LocalDisplayLabel(const cli::LocalServerPreset& preset) {
  if (preset.provider_id == cli::kProviderLmStudio) {
    return "LM Studio (:1234)";
  }
  if (preset.provider_id == cli::kProviderOllama) {
    return "Ollama (:11434)";
  }
  if (preset.provider_id == cli::kProviderLlamaCpp) {
    return "llama.cpp (:8080)";
  }
  return "Custom OpenAI";
}

constexpr const char* kClearHistoryPopupId = "Clear agent history##confirm";

bool IsWordBoundaryChar(char ch) {
  const unsigned char uch = static_cast<unsigned char>(ch);
  return !(std::isalnum(uch) || ch == '_');
}

// Parses a hex (`0x..` / `$..`) or optionally decimal integer starting at `pos`.
// Updates `end_pos` past the parsed token when successful.
std::optional<int> ParseIdToken(std::string_view text, size_t pos,
                                bool allow_decimal, int min_val, int max_val,
                                size_t* end_pos = nullptr) {
  if (pos >= text.size()) {
    return std::nullopt;
  }
  int base = 10;
  size_t digit_start = pos;
  if (text[pos] == '$') {
    base = 16;
    digit_start = pos + 1;
  } else if (pos + 2 <= text.size() && text[pos] == '0' &&
             (text[pos + 1] == 'x' || text[pos + 1] == 'X')) {
    base = 16;
    digit_start = pos + 2;
  } else if (!allow_decimal) {
    return std::nullopt;
  }
  size_t cur = digit_start;
  while (cur < text.size()) {
    const unsigned char uch = static_cast<unsigned char>(text[cur]);
    const bool ok =
        base == 16 ? (std::isxdigit(uch) != 0) : (std::isdigit(uch) != 0);
    if (!ok) {
      break;
    }
    ++cur;
  }
  if (cur == digit_start) {
    return std::nullopt;
  }
  // Ensure the token ends at a word boundary (don't match "0x12G" or "0x12z").
  if (cur < text.size() && !IsWordBoundaryChar(text[cur])) {
    return std::nullopt;
  }
  int value = -1;
  const auto res = std::from_chars(text.data() + digit_start, text.data() + cur,
                                   value, base);
  if (res.ec != std::errc{} || value < min_val || value > max_val) {
    return std::nullopt;
  }
  if (end_pos != nullptr) {
    *end_pos = cur;
  }
  return value;
}

constexpr int kMaxAgentRoomId = 0x1FF;   // Supports vanilla (0x127) + OOSR v2.
constexpr int kMaxAgentMapId = 0xBF;     // LW/DW + Special World (0xA0..0xBF).
constexpr int kMaxAgentSheetId = 0xDF;   // 224 GFX sheets (0x00..0xDF).
constexpr int kMaxAgentSpriteId = 0xFF;  // 256 sprite IDs (0x00..0xFF).

std::string ActionDedupKey(const AgentReviewActionChip& chip) {
  return absl::StrFormat(
      "%s|%d|%d|%d|%d|%s|%s|%s", chip.command, chip.room_id.value_or(-1),
      chip.map_id.value_or(-1), chip.sheet_id.value_or(-1),
      chip.sprite_id.value_or(-1), chip.editor, chip.panel, chip.proposal_path);
}

bool IsSupportedSwitchEditor(std::string_view name) {
  static constexpr std::string_view kEditors[] = {
      "overworld", "dungeon",  "graphics", "palette",  "sprite",
      "message",   "screen",   "music",    "assembly", "hex",
      "emulator",  "planning", "agent",
  };
  for (const auto candidate : kEditors) {
    if (name == candidate) {
      return true;
    }
  }
  return false;
}

bool IsValidPanelToken(std::string_view token) {
  if (token.empty() || token.size() > 64) {
    return false;
  }
  for (char ch : token) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (!(std::isalnum(uch) || ch == '.' || ch == '_' || ch == '-')) {
      return false;
    }
  }
  return true;
}

const char* NativeActionIcon(std::string_view command) {
  if (command == "dungeon.select") {
    return ICON_MD_CASTLE;
  }
  if (command == "overworld.select") {
    return ICON_MD_MAP;
  }
  if (command == "graphics.select") {
    return ICON_MD_IMAGE;
  }
  if (command == "sprite.select") {
    return ICON_MD_PERSON;
  }
  if (command == "editor.switch") {
    return ICON_MD_OPEN_IN_NEW;
  }
  if (command == "panel.open") {
    return ICON_MD_DASHBOARD;
  }
  if (command == "proposal.load") {
    return ICON_MD_DESCRIPTION;
  }
  return ICON_MD_BOLT;
}

}  // namespace

std::vector<cli::agent::ChatMessage> BuildAgentConversationHistory(
    const std::vector<AgentRunnerTurn>& history, std::string_view next_prompt,
    size_t max_prior_turns) {
  std::vector<cli::agent::ChatMessage> messages;
  const std::string trimmed_next(absl::StripAsciiWhitespace(next_prompt));
  if (trimmed_next.empty()) {
    return messages;
  }

  std::vector<const AgentRunnerTurn*> valid_turns;
  valid_turns.reserve(history.size());
  for (const auto& turn : history) {
    if (turn.prompt.empty() || !turn.error.empty() ||
        !turn.response.has_value() || turn.response->text_response.empty()) {
      continue;
    }
    valid_turns.push_back(&turn);
  }

  const size_t start_idx = valid_turns.size() > max_prior_turns
                               ? (valid_turns.size() - max_prior_turns)
                               : 0u;
  messages.reserve((valid_turns.size() - start_idx) * 2 + 1);
  for (size_t i = start_idx; i < valid_turns.size(); ++i) {
    messages.push_back({.sender = cli::agent::ChatMessage::Sender::kUser,
                        .message = valid_turns[i]->prompt});
    messages.push_back({.sender = cli::agent::ChatMessage::Sender::kAgent,
                        .message = valid_turns[i]->response->text_response});
  }
  messages.push_back({.sender = cli::agent::ChatMessage::Sender::kUser,
                      .message = trimmed_next});
  return messages;
}

std::vector<AgentReviewActionChip> ExtractNativeActionsFromAgentResponse(
    const cli::AgentResponse& response, size_t max_actions) {
  std::vector<AgentReviewActionChip> out;
  if (max_actions == 0) {
    return out;
  }
  std::set<std::string> seen;
  auto push_unique = [&](AgentReviewActionChip chip) {
    if (out.size() >= max_actions) {
      return;
    }
    const std::string key = ActionDedupKey(chip);
    if (seen.insert(key).second) {
      out.push_back(std::move(chip));
    }
  };

  auto scan_entity_refs = [&](std::string_view text, bool flag_mode) {
    struct EntitySpec {
      std::string_view keyword;
      const char* command;
      const char* label_prefix;
      int max_id;
    };
    static constexpr EntitySpec kFlagSpecs[] = {
        {"--room", "dungeon.select", "Room", kMaxAgentRoomId},
        {"--map", "overworld.select", "Map", kMaxAgentMapId},
        {"--sheet", "graphics.select", "Sheet", kMaxAgentSheetId},
        {"--sprite", "sprite.select", "Sprite", kMaxAgentSpriteId},
    };
    static constexpr EntitySpec kProseSpecs[] = {
        {"room", "dungeon.select", "Room", kMaxAgentRoomId},
        {"map", "overworld.select", "Map", kMaxAgentMapId},
        {"sheet", "graphics.select", "Sheet", kMaxAgentSheetId},
        {"sprite", "sprite.select", "Sprite", kMaxAgentSpriteId},
    };

    const std::string lower = absl::AsciiStrToLower(text);
    const auto* specs = flag_mode ? kFlagSpecs : kProseSpecs;
    const size_t spec_count =
        flag_mode ? std::size(kFlagSpecs) : std::size(kProseSpecs);

    for (size_t s = 0; s < spec_count && out.size() < max_actions; ++s) {
      const auto& spec = specs[s];
      size_t pos = 0;
      while (pos < lower.size() && out.size() < max_actions) {
        pos = lower.find(spec.keyword, pos);
        if (pos == std::string::npos) {
          break;
        }
        const bool left_ok = (pos == 0) || IsWordBoundaryChar(lower[pos - 1]);
        size_t after = pos + spec.keyword.size();
        pos = after;
        if (!left_ok || after >= text.size()) {
          continue;
        }
        if (flag_mode) {
          if (text[after] == '=' || text[after] == ' ') {
            ++after;
            while (after < text.size() && text[after] == ' ') {
              ++after;
            }
          } else {
            continue;
          }
        } else {
          if (text[after] == ':' || text[after] == ' ') {
            ++after;
            while (after < text.size() && text[after] == ' ') {
              ++after;
            }
          } else {
            continue;
          }
        }
        size_t end_pos = after;
        const auto id_opt = ParseIdToken(
            text, after, /*allow_decimal=*/flag_mode, 0, spec.max_id, &end_pos);
        if (!id_opt.has_value()) {
          continue;
        }
        pos = end_pos;
        AgentReviewActionChip chip;
        chip.command = spec.command;
        if (std::string_view(spec.command) == "dungeon.select") {
          chip.room_id = *id_opt;
          chip.label = absl::StrFormat("%s 0x%02X", spec.label_prefix, *id_opt);
        } else if (std::string_view(spec.command) == "overworld.select") {
          chip.map_id = *id_opt;
          chip.label = absl::StrFormat("%s 0x%02X", spec.label_prefix, *id_opt);
        } else if (std::string_view(spec.command) == "graphics.select") {
          chip.sheet_id = *id_opt;
          chip.label = absl::StrFormat("%s 0x%02X", spec.label_prefix, *id_opt);
        } else if (std::string_view(spec.command) == "sprite.select") {
          chip.sprite_id = *id_opt;
          chip.label = absl::StrFormat("%s 0x%02X", spec.label_prefix, *id_opt);
        }
        push_unique(std::move(chip));
      }
    }
  };

  // 1. Scan structured commands first (highest signal).
  for (const auto& cmd : response.commands) {
    scan_entity_refs(cmd, /*flag_mode=*/true);
  }

  // 2. Scan explicit [[action:<cmd>:<target>]] tags in text_response.
  {
    const std::string_view text = response.text_response;
    constexpr std::string_view kTagPrefix = "[[action:";
    size_t pos = 0;
    while (pos < text.size() && out.size() < max_actions) {
      const size_t start = text.find(kTagPrefix, pos);
      if (start == std::string_view::npos) {
        break;
      }
      const size_t body_start = start + kTagPrefix.size();
      const size_t end = text.find("]]", body_start);
      if (end == std::string_view::npos) {
        break;
      }
      pos = end + 2;
      const std::string_view body = text.substr(body_start, end - body_start);
      const size_t sep = body.find(':');
      if (sep == std::string_view::npos) {
        continue;
      }
      const std::string cmd = absl::AsciiStrToLower(
          absl::StripAsciiWhitespace(body.substr(0, sep)));
      const std::string target(
          absl::StripAsciiWhitespace(body.substr(sep + 1)));
      if (cmd == "editor.switch") {
        const std::string lower_target = absl::AsciiStrToLower(target);
        if (IsSupportedSwitchEditor(lower_target)) {
          AgentReviewActionChip chip;
          chip.command = "editor.switch";
          chip.editor = lower_target;
          std::string pretty = lower_target;
          if (!pretty.empty()) {
            pretty[0] = static_cast<char>(
                std::toupper(static_cast<unsigned char>(pretty[0])));
          }
          chip.label = "Open " + pretty;
          push_unique(std::move(chip));
        }
      } else if (cmd == "panel.open" && IsValidPanelToken(target)) {
        AgentReviewActionChip chip;
        chip.command = "panel.open";
        chip.panel = target;
        chip.label = "Panel: " + target;
        push_unique(std::move(chip));
      } else if (cmd == "proposal.load" && !target.empty() &&
                 target.size() <= 256 &&
                 target.find("..") == std::string::npos &&
                 target.find('\n') == std::string::npos &&
                 target.find('\r') == std::string::npos) {
        AgentReviewActionChip chip;
        chip.command = "proposal.load";
        chip.proposal_path = target;
        const std::filesystem::path p(target);
        const std::string fname = p.filename().string();
        chip.label = "Proposal: " + (fname.empty() ? target : fname);
        push_unique(std::move(chip));
      }
    }
  }

  // 3. Scan inline hex references (room 0x65, map $28, sheet 0x3A, sprite 0xE8).
  scan_entity_refs(response.text_response, /*flag_mode=*/false);

  return out;
}

std::string SerializeAgentTranscriptJson(
    const std::vector<AgentRunnerTurn>& history, size_t max_turns) {
  nlohmann::json root;
  root["version"] = 1;
  nlohmann::json turns = nlohmann::json::array();
  const size_t start_idx = (max_turns > 0 && history.size() > max_turns)
                               ? (history.size() - max_turns)
                               : 0;
  for (size_t i = start_idx; i < history.size(); ++i) {
    const auto& turn = history[i];
    nlohmann::json item;
    item["prompt"] = turn.prompt;
    item["autonomy_mode"] = AgentAutonomyModeKey(turn.autonomy_mode);
    if (!turn.error.empty()) {
      item["error"] = turn.error;
    }
    if (turn.response.has_value()) {
      const auto& resp = *turn.response;
      nlohmann::json r;
      r["text_response"] = resp.text_response;
      if (!resp.reasoning.empty()) {
        r["reasoning"] = resp.reasoning;
      }
      if (!resp.provider.empty()) {
        r["provider"] = resp.provider;
      }
      if (!resp.model.empty()) {
        r["model"] = resp.model;
      }
      r["latency_seconds"] = resp.latency_seconds;
      if (!resp.commands.empty()) {
        r["commands"] = resp.commands;
      }
      if (!resp.warnings.empty()) {
        r["warnings"] = resp.warnings;
      }
      item["response"] = std::move(r);
    }
    turns.push_back(std::move(item));
  }
  root["turns"] = std::move(turns);
  return root.dump(2);
}

std::vector<AgentRunnerTurn> DeserializeAgentTranscriptJson(
    std::string_view json_text, size_t max_turns) {
  std::vector<AgentRunnerTurn> out;
  const auto parsed = nlohmann::json::parse(json_text, nullptr, false);
  if (!parsed.is_object() || !parsed.contains("turns") ||
      !parsed["turns"].is_array()) {
    return out;
  }
  const auto& turns = parsed["turns"];
  const size_t start_idx = (max_turns > 0 && turns.size() > max_turns)
                               ? (turns.size() - max_turns)
                               : 0;
  out.reserve(turns.size() - start_idx);
  for (size_t i = start_idx; i < turns.size(); ++i) {
    const auto& item = turns[i];
    if (!item.is_object()) {
      continue;
    }
    AgentRunnerTurn turn;
    if (item.contains("prompt") && item["prompt"].is_string()) {
      turn.prompt = item["prompt"].get<std::string>();
    }
    if (item.contains("autonomy_mode") && item["autonomy_mode"].is_string()) {
      if (auto parsed_mode =
              ParseAgentAutonomyMode(item["autonomy_mode"].get<std::string>());
          parsed_mode.has_value()) {
        turn.autonomy_mode = *parsed_mode;
      }
    }
    if (item.contains("error") && item["error"].is_string()) {
      turn.error = item["error"].get<std::string>();
    }
    if (item.contains("response") && item["response"].is_object()) {
      const auto& r = item["response"];
      cli::AgentResponse resp;
      if (r.contains("text_response") && r["text_response"].is_string()) {
        resp.text_response = r["text_response"].get<std::string>();
      }
      if (r.contains("reasoning") && r["reasoning"].is_string()) {
        resp.reasoning = r["reasoning"].get<std::string>();
      }
      if (r.contains("provider") && r["provider"].is_string()) {
        resp.provider = r["provider"].get<std::string>();
      }
      if (r.contains("model") && r["model"].is_string()) {
        resp.model = r["model"].get<std::string>();
      }
      if (r.contains("latency_seconds") && r["latency_seconds"].is_number()) {
        resp.latency_seconds = r["latency_seconds"].get<double>();
      }
      if (r.contains("commands") && r["commands"].is_array()) {
        for (const auto& cmd : r["commands"]) {
          if (cmd.is_string()) {
            resp.commands.push_back(cmd.get<std::string>());
          }
        }
      }
      if (r.contains("warnings") && r["warnings"].is_array()) {
        for (const auto& warn : r["warnings"]) {
          if (warn.is_string()) {
            resp.warnings.push_back(warn.get<std::string>());
          }
        }
      }
      turn.native_actions = ExtractNativeActionsFromAgentResponse(resp);
      turn.response = std::move(resp);
    }
    if (!turn.prompt.empty() || turn.response.has_value() ||
        !turn.error.empty()) {
      out.push_back(std::move(turn));
    }
  }
  return out;
}

std::vector<std::string> SplitZ3edCommandArgs(std::string_view command) {
  std::vector<std::string> args;
  std::string current;
  char quote = '\0';
  for (size_t i = 0; i < command.size(); ++i) {
    const char ch = command[i];
    if (quote != '\0') {
      if (ch == quote) {
        quote = '\0';
      } else {
        current.push_back(ch);
      }
      continue;
    }
    if (ch == '\'' || ch == '"') {
      quote = ch;
      continue;
    }
    if (std::isspace(static_cast<unsigned char>(ch))) {
      if (!current.empty()) {
        args.push_back(std::move(current));
        current.clear();
      }
      continue;
    }
    current.push_back(ch);
  }
  if (quote != '\0') {
    return {};  // Unclosed quote — reject safely.
  }
  if (!current.empty()) {
    args.push_back(std::move(current));
  }
  if (!args.empty()) {
    const std::string lower_first = absl::AsciiStrToLower(args.front());
    if (lower_first == "z3ed" || absl::EndsWith(lower_first, "/z3ed") ||
        absl::EndsWith(lower_first, "\\z3ed.exe")) {
      args.erase(args.begin());
    }
  }
  return args;
}

bool IsReadOnlyZ3edCommand(std::string_view command) {
  const std::string_view trimmed = absl::StripAsciiWhitespace(command);
  if (trimmed.empty()) {
    return false;
  }
  for (char ch : trimmed) {
    if (ch == ';' || ch == '|' || ch == '&' || ch == '$' || ch == '`' ||
        ch == '<' || ch == '>' || ch == '\n' || ch == '\r') {
      return false;
    }
  }
  const auto args = SplitZ3edCommandArgs(trimmed);
  if (args.empty()) {
    return false;
  }
  static constexpr std::string_view kBlockedFlags[] = {
      "--write",     "--apply",   "--save",   "--delete", "--in-place",
      "--overwrite", "--force",   "--patch",  "--output", "-o",
      "--out",       "--out-dir", "--mutate", "--commit",
  };
  static constexpr std::string_view kGlobalValueFlags[] = {
      "--rom", "--project", "--format", "--symbols", "--config", "--log-level",
  };
  std::string subcmd;
  bool skip_next_value = false;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string lower_arg = absl::AsciiStrToLower(args[i]);
    for (std::string_view flag : kBlockedFlags) {
      if (lower_arg == flag ||
          absl::StartsWith(lower_arg, std::string(flag) + "=")) {
        return false;
      }
    }
    if (skip_next_value) {
      skip_next_value = false;
      continue;
    }
    if (absl::StartsWith(lower_arg, "-")) {
      for (std::string_view vf : kGlobalValueFlags) {
        if (lower_arg == vf) {
          skip_next_value = true;
          break;
        }
      }
      continue;
    }
    if (subcmd.empty()) {
      subcmd = lower_arg;
    }
  }
  if (subcmd.empty()) {
    return false;
  }
  static constexpr std::string_view kBlockedSubcmdFragments[] = {
      "write",  "apply",  "save",    "delete",  "remove",   "import",
      "export", "patch",  "edit",    "set-",    "add-",     "place-",
      "create", "build",  "install", "commit",  "mutate",   "update",
      "clear",  "expand", "repack",  "compact", "relocate",
  };
  for (std::string_view blocked : kBlockedSubcmdFragments) {
    if (absl::StrContains(subcmd, blocked)) {
      return false;
    }
  }
  return true;
}

std::string FormatAgentTranscriptMarkdown(
    const std::vector<AgentRunnerTurn>& history) {
  std::ostringstream out;
  out << "# yaze AI Agent Transcript\n";
  for (size_t i = 0; i < history.size(); ++i) {
    const auto& turn = history[i];
    out << "\n## Turn " << (i + 1) << " ["
        << AgentAutonomyModeLabel(turn.autonomy_mode) << "]\n\n";
    if (!turn.prompt.empty()) {
      out << "**Prompt:**\n" << turn.prompt << "\n\n";
    }
    if (!turn.error.empty()) {
      out << "**Error:** " << turn.error << "\n";
      continue;
    }
    if (!turn.response.has_value()) {
      continue;
    }
    const auto& resp = *turn.response;
    out << "**Response";
    if (!resp.provider.empty() || !resp.model.empty()) {
      out << " (" << (resp.provider.empty() ? "agent" : resp.provider);
      if (!resp.model.empty()) {
        out << " / " << resp.model;
      }
      out << ")";
    }
    out << ":**\n" << resp.text_response << "\n";
    if (!resp.commands.empty()) {
      out << "\n**Suggested z3ed Commands:**\n```sh\n";
      for (const auto& cmd : resp.commands) {
        if (absl::StartsWith(cmd, "z3ed ")) {
          out << cmd << "\n";
        } else {
          out << "z3ed " << cmd << "\n";
        }
      }
      out << "```\n";
    }
  }
  return out.str();
}

std::optional<AgentSlashCommand> ParseAgentSlashCommand(
    std::string_view prompt) {
  const std::string_view trimmed = absl::StripAsciiWhitespace(prompt);
  if (trimmed.size() < 2 || trimmed.front() != '/') {
    return std::nullopt;
  }
  size_t sep = 1;
  while (sep < trimmed.size() &&
         !std::isspace(static_cast<unsigned char>(trimmed[sep]))) {
    ++sep;
  }
  const std::string verb = absl::AsciiStrToLower(trimmed.substr(1, sep - 1));
  const std::string arg(absl::StripAsciiWhitespace(
      sep < trimmed.size() ? trimmed.substr(sep) : std::string_view{}));

  if (verb == "help" || verb == "?") {
    return AgentSlashCommand{.kind = AgentSlashCommandKind::kHelp};
  }
  if (verb == "clear") {
    return AgentSlashCommand{.kind = AgentSlashCommandKind::kClear};
  }
  if (verb == "probe" || verb == "refresh") {
    return AgentSlashCommand{.kind = AgentSlashCommandKind::kProbe};
  }
  if (verb == "mode" || verb == "autonomy") {
    const std::string lower = absl::AsciiStrToLower(arg);
    if (lower == "suggest" || lower == "suggest_only" ||
        lower == "suggest-only") {
      return AgentSlashCommand{
          .kind = AgentSlashCommandKind::kAutonomy,
          .autonomy_mode = AgentAutonomyMode::kSuggestOnly};
    }
    if (lower == "stage" || lower == "stage_proposal" ||
        lower == "stage-proposal" || lower == "proposal") {
      return AgentSlashCommand{
          .kind = AgentSlashCommandKind::kAutonomy,
          .autonomy_mode = AgentAutonomyMode::kStageProposal};
    }
    if (lower == "auto" || lower == "auto_verify" || lower == "auto-verify") {
      return AgentSlashCommand{.kind = AgentSlashCommandKind::kAutonomy,
                               .autonomy_mode = AgentAutonomyMode::kAutoVerify};
    }
    return std::nullopt;
  }
  if (verb == "run" || verb == "z3ed") {
    if (arg.empty()) {
      return std::nullopt;
    }
    return AgentSlashCommand{.kind = AgentSlashCommandKind::kRunZ3ed,
                             .argument = arg};
  }
  if (verb == "room" || verb == "map" || verb == "sheet" || verb == "sprite") {
    if (arg.empty()) {
      return std::nullopt;
    }
    const int max_id = (verb == "room")    ? kMaxAgentRoomId
                       : (verb == "map")   ? kMaxAgentMapId
                       : (verb == "sheet") ? kMaxAgentSheetId
                                           : kMaxAgentSpriteId;
    size_t end_pos = 0;
    const auto id =
        ParseIdToken(arg, 0, /*allow_decimal=*/true, 0, max_id, &end_pos);
    if (!id.has_value() || end_pos != arg.size()) {
      return std::nullopt;
    }
    AgentSlashCommand cmd;
    cmd.kind = AgentSlashCommandKind::kNativeAction;
    if (verb == "room") {
      cmd.native_action.command = "dungeon.select";
      cmd.native_action.room_id = *id;
      cmd.native_action.label = absl::StrFormat("Room 0x%02X", *id);
    } else if (verb == "map") {
      cmd.native_action.command = "overworld.select";
      cmd.native_action.map_id = *id;
      cmd.native_action.label = absl::StrFormat("Map 0x%02X", *id);
    } else if (verb == "sheet") {
      cmd.native_action.command = "graphics.select";
      cmd.native_action.sheet_id = *id;
      cmd.native_action.label = absl::StrFormat("Sheet 0x%02X", *id);
    } else {
      cmd.native_action.command = "sprite.select";
      cmd.native_action.sprite_id = *id;
      cmd.native_action.label = absl::StrFormat("Sprite 0x%02X", *id);
    }
    return cmd;
  }
  if (verb == "editor") {
    const std::string lower = absl::AsciiStrToLower(arg);
    if (!IsSupportedSwitchEditor(lower)) {
      return std::nullopt;
    }
    AgentSlashCommand cmd;
    cmd.kind = AgentSlashCommandKind::kNativeAction;
    cmd.native_action.command = "editor.switch";
    cmd.native_action.editor = lower;
    std::string pretty = lower;
    pretty[0] =
        static_cast<char>(std::toupper(static_cast<unsigned char>(pretty[0])));
    cmd.native_action.label = "Open " + pretty;
    return cmd;
  }
  if (verb == "panel") {
    if (!IsValidPanelToken(arg)) {
      return std::nullopt;
    }
    AgentSlashCommand cmd;
    cmd.kind = AgentSlashCommandKind::kNativeAction;
    cmd.native_action.command = "panel.open";
    cmd.native_action.panel = arg;
    cmd.native_action.label = "Panel: " + arg;
    return cmd;
  }
  if (verb == "proposal") {
    if (arg.empty() || arg.size() > 256 ||
        arg.find("..") != std::string::npos ||
        arg.find('\n') != std::string::npos ||
        arg.find('\r') != std::string::npos) {
      return std::nullopt;
    }
    AgentSlashCommand cmd;
    cmd.kind = AgentSlashCommandKind::kNativeAction;
    cmd.native_action.command = "proposal.load";
    cmd.native_action.proposal_path = arg;
    const std::string fname = std::filesystem::path(arg).filename().string();
    cmd.native_action.label = "Proposal: " + (fname.empty() ? arg : fname);
    return cmd;
  }
  return std::nullopt;
}

std::vector<AgentResponseBlock> ParseAgentResponseBlocks(
    std::string_view text) {
  std::vector<AgentResponseBlock> blocks;
  std::string paragraph;
  bool in_code = false;
  std::string code_lang;
  std::string code_buf;

  auto flush_paragraph = [&]() {
    const std::string_view trimmed = absl::StripAsciiWhitespace(paragraph);
    if (!trimmed.empty()) {
      blocks.push_back({.kind = AgentResponseBlockKind::kParagraph,
                        .text = std::string(trimmed)});
    }
    paragraph.clear();
  };

  auto flush_code = [&]() {
    while (!code_buf.empty() &&
           (code_buf.back() == '\n' || code_buf.back() == '\r')) {
      code_buf.pop_back();
    }
    blocks.push_back({.kind = AgentResponseBlockKind::kCodeBlock,
                      .text = std::move(code_buf),
                      .language = std::move(code_lang)});
    code_buf.clear();
    code_lang.clear();
    in_code = false;
  };

  size_t pos = 0;
  while (pos <= text.size()) {
    const size_t nl = text.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? text.substr(pos)
                                : text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    const bool at_end = (nl == std::string_view::npos);
    pos = at_end ? (text.size() + 1) : (nl + 1);

    const std::string_view trimmed = absl::StripAsciiWhitespace(line);
    if (absl::StartsWith(trimmed, "```")) {
      if (in_code) {
        flush_code();
      } else {
        flush_paragraph();
        in_code = true;
        code_lang = std::string(absl::StripAsciiWhitespace(trimmed.substr(3)));
        code_buf.clear();
      }
      continue;
    }

    if (in_code) {
      if (!code_buf.empty()) {
        code_buf.push_back('\n');
      }
      code_buf.append(line.data(), line.size());
      continue;
    }

    if (trimmed.empty()) {
      flush_paragraph();
      continue;
    }

    // Markdown headings (`# `, `## `, `### `).
    if (trimmed.front() == '#') {
      size_t hashes = 0;
      while (hashes < trimmed.size() && hashes < 6 && trimmed[hashes] == '#') {
        ++hashes;
      }
      if (hashes < trimmed.size() && trimmed[hashes] == ' ') {
        const std::string_view heading_text =
            absl::StripAsciiWhitespace(trimmed.substr(hashes + 1));
        if (!heading_text.empty()) {
          flush_paragraph();
          blocks.push_back({.kind = AgentResponseBlockKind::kHeading,
                            .text = std::string(heading_text)});
          continue;
        }
      }
    }

    // Bullet list items (`- ` or `* `).
    if (trimmed.size() > 2 && (trimmed[0] == '-' || trimmed[0] == '*') &&
        trimmed[1] == ' ') {
      const std::string_view bullet_text =
          absl::StripAsciiWhitespace(trimmed.substr(2));
      if (!bullet_text.empty()) {
        flush_paragraph();
        blocks.push_back({.kind = AgentResponseBlockKind::kBullet,
                          .text = std::string(bullet_text)});
        continue;
      }
    }

    if (!paragraph.empty()) {
      paragraph.push_back('\n');
    }
    paragraph.append(line.data(), line.size());
  }

  if (in_code) {
    flush_code();
  } else {
    flush_paragraph();
  }
  return blocks;
}

bool ScrollAnchorState::Update(float scroll_y, float scroll_max_y,
                               size_t item_count, float bottom_threshold_px) {
  const float threshold = std::max(0.0f, bottom_threshold_px);
  const bool at_bottom =
      (scroll_max_y <= 0.0f) || ((scroll_max_y - scroll_y) <= threshold);

  if (item_count < observed_item_count) {
    observed_item_count = item_count;
    has_unread_below = false;
    pending_scroll_to_bottom = false;
    pinned_to_bottom = true;
    return false;
  }

  if (pending_scroll_to_bottom) {
    observed_item_count = item_count;
    pending_scroll_to_bottom = false;
    has_unread_below = false;
    pinned_to_bottom = true;
    return true;
  }

  const bool new_items_arrived = item_count > observed_item_count;
  if (new_items_arrived) {
    observed_item_count = item_count;
    if (pinned_to_bottom) {
      has_unread_below = false;
      return true;
    }
    // User scrolled up to read earlier output: preserve their position and
    // surface a non-intrusive "Jump to latest" indicator instead of yanking.
    has_unread_below = true;
    return false;
  }

  pinned_to_bottom = at_bottom;
  if (at_bottom) {
    has_unread_below = false;
  }
  return false;
}

void ScrollAnchorState::RequestJumpToBottom() {
  pending_scroll_to_bottom = true;
  has_unread_below = false;
}

void ScrollAnchorState::Reset() {
  pinned_to_bottom = true;
  pending_scroll_to_bottom = false;
  has_unread_below = false;
  observed_item_count = 0;
}

AgentRunnerView::AgentRunnerView() {
  InitDefaultCatalog();
}

AgentRunnerView::~AgentRunnerView() {
  Shutdown();
}

void AgentRunnerView::InitDefaultCatalog() {
  backends_.clear();
  for (const auto& profile : cli::ListAllCliHarnessProfiles()) {
    cli::AgentBackendStatus status;
    status.provider_id = profile.provider_id;
    status.display_name = profile.display_name;
    status.kind = cli::AgentBackendKind::kCliHarness;
    status.endpoint_or_binary = profile.binary_name;
    status.active_model = profile.default_model;
    status.models = cli::GetFallbackCliModels(profile.provider_id);
    status.detail = "not probed";
    backends_.push_back(std::move(status));
  }

  for (const char* local_id :
       {cli::kProviderLmStudio, cli::kProviderOllama, cli::kProviderLlamaCpp,
        cli::kProviderOpenAiCompatible}) {
    const auto preset = cli::GetLocalServerPreset(local_id);
    cli::AgentBackendStatus status;
    status.provider_id = preset.provider_id;
    status.display_name = LocalDisplayLabel(preset);
    status.kind = cli::AgentBackendKind::kLocalOpenAiServer;
    status.endpoint_or_binary = preset.default_base_url;
    status.detail = "not probed";
    backends_.push_back(std::move(status));
  }

  if (selected_provider_.empty() && !backends_.empty()) {
    SelectProvider(backends_.front().provider_id);
  }
}

void AgentRunnerView::Shutdown() {
  cancel_requested_.store(true);
  command_cancel_requested_.store(true);
  if (probe_thread_.joinable()) {
    probe_thread_.join();
  }
  if (run_thread_.joinable()) {
    run_thread_.join();
  }
  if (command_thread_.joinable()) {
    command_thread_.join();
  }
  probing_.store(false);
  probe_done_.store(false);
  running_.store(false);
  run_done_.store(false);
  command_running_.store(false);
  command_done_.store(false);
}

void AgentRunnerView::SetProjectContext(project::YazeProject* project) {
  project_ = project;
  std::string next_path;
  if (project_ != nullptr) {
    if (!project_->workspace_folders.app_data_folder.empty()) {
      next_path =
          (std::filesystem::path(project_->workspace_folders.app_data_folder) /
           "agent_chat_transcript.json")
              .string();
    } else if (!project_->filepath.empty()) {
      next_path = (std::filesystem::path(project_->filepath).parent_path() /
                   ".yaze" / "agent_chat_transcript.json")
                      .string();
    }
  }
  if (next_path != transcript_path_) {
    SetTranscriptPath(std::move(next_path));
  }
}

void AgentRunnerView::SetTranscriptPath(std::string path) {
  transcript_path_ = std::move(path);
  history_.clear();
  last_response_.reset();
  last_error_.clear();
  scroll_anchor_.Reset();
  if (!transcript_path_.empty() && std::filesystem::exists(transcript_path_)) {
    LoadTranscriptFromFile(transcript_path_);
  }
}

bool AgentRunnerView::SaveTranscriptToFile(const std::string& path) const {
  if (path.empty()) {
    return false;
  }
  std::error_code ec;
  const std::filesystem::path target(path);
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
      return false;
    }
  }
  const std::filesystem::path tmp = target.string() + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return false;
    }
    const std::string payload = SerializeAgentTranscriptJson(history_);
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    if (!out.good()) {
      return false;
    }
  }
  std::filesystem::rename(tmp, target, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return false;
  }
  return true;
}

bool AgentRunnerView::LoadTranscriptFromFile(const std::string& path) {
  if (path.empty()) {
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  auto loaded = DeserializeAgentTranscriptJson(ss.str());
  history_ = std::move(loaded);
  last_response_.reset();
  last_error_.clear();
  if (!history_.empty()) {
    const auto& back = history_.back();
    if (back.response.has_value()) {
      last_response_ = back.response;
    } else if (!back.error.empty()) {
      last_error_ = back.error;
    }
  }
  scroll_anchor_.Reset();
  return true;
}

bool AgentRunnerView::StartReadOnlyCommandAsync(const std::string& command) {
  if (command_running_.load() || !IsReadOnlyZ3edCommand(command)) {
    return false;
  }
  std::vector<std::string> args = SplitZ3edCommandArgs(command);
  if (args.empty()) {
    return false;
  }
  // Auto-attach active ROM path when a ROM is loaded and `--rom` was omitted.
  const bool has_rom_flag =
      std::any_of(args.begin(), args.end(), [](const std::string& arg) {
        return arg == "--rom" || absl::StartsWith(arg, "--rom=");
      });
  if (!has_rom_flag && rom_ != nullptr && rom_->is_loaded() &&
      !rom_->filename().empty()) {
    args.push_back("--rom=" + rom_->filename());
  }

  std::string workdir;
  if (project_ != nullptr && !project_->filepath.empty()) {
    workdir = std::filesystem::path(project_->filepath).parent_path().string();
  }

  if (command_thread_.joinable()) {
    command_thread_.join();
  }
  command_cancel_requested_.store(false);
  command_running_.store(true);
  command_done_.store(false);

  const std::string display_cmd =
      absl::StartsWith(command, "z3ed ") ? command : ("z3ed " + command);
  command_thread_ = std::thread([this, args = std::move(args),
                                 workdir = std::move(workdir),
                                 display_cmd]() mutable {
    std::string output;
    bool ok = false;
    const auto bin = cli::ResolveCliBinary("z3ed");
    if (!bin.ok()) {
      output = std::string(bin.status().message());
    } else {
      cli::SubprocessOptions opts;
      opts.executable = *bin;
      opts.args = std::move(args);
      opts.working_directory = workdir;
      opts.timeout = std::chrono::seconds(15);
      opts.cancel_requested = &command_cancel_requested_;
      const auto res = cli::RunSubprocess(opts);
      if (!res.ok()) {
        output = std::string(res.status().message());
      } else {
        ok = (res->exit_code == 0 && !res->timed_out);
        output = res->stdout_output;
        if (!res->stderr_output.empty()) {
          if (!output.empty()) {
            output += "\n--- stderr ---\n";
          }
          output += res->stderr_output;
        }
        if (output.empty()) {
          output = absl::StrFormat("(exit code %d, no output)", res->exit_code);
        }
      }
    }
    {
      std::lock_guard<std::mutex> lock(command_mutex_);
      pending_command_label_ = display_cmd;
      pending_command_output_ = std::move(output);
      pending_command_ok_ = ok;
    }
    command_done_.store(true);
  });
  return true;
}

void AgentRunnerView::PollAsyncResults() {
  if (probe_done_.exchange(false)) {
    if (probe_thread_.joinable()) {
      probe_thread_.join();
    }
    std::vector<cli::AgentBackendStatus> results;
    {
      std::lock_guard<std::mutex> lock(probe_mutex_);
      results = std::move(pending_probe_results_);
      pending_probe_results_.clear();
    }
    probing_.store(false);
    ApplyProbeResults(std::move(results));
  }

  if (command_done_.exchange(false)) {
    if (command_thread_.joinable()) {
      command_thread_.join();
    }
    std::string cmd_label;
    std::string cmd_output;
    bool cmd_ok = false;
    {
      std::lock_guard<std::mutex> lock(command_mutex_);
      cmd_label = std::move(pending_command_label_);
      cmd_output = std::move(pending_command_output_);
      cmd_ok = pending_command_ok_;
      pending_command_label_.clear();
      pending_command_output_.clear();
      pending_command_ok_ = false;
    }
    command_running_.store(false);
    if (on_command_output_) {
      on_command_output_(cmd_label, cmd_output, cmd_ok);
    } else if (toast_manager_) {
      toast_manager_->Show(
          cmd_ok ? ("Ran: " + cmd_label) : ("Command failed: " + cmd_label),
          cmd_ok ? ToastType::kSuccess : ToastType::kError);
    }
  }

  if (run_done_.exchange(false)) {
    if (run_thread_.joinable()) {
      run_thread_.join();
    }
    std::optional<cli::AgentResponse> response;
    std::string error;
    {
      std::lock_guard<std::mutex> lock(run_mutex_);
      response = std::move(pending_response_);
      error = std::move(pending_error_);
      pending_response_.reset();
      pending_error_.clear();
    }
    {
      std::lock_guard<std::mutex> lock(stream_mutex_);
      streaming_text_.clear();
    }
    streaming_chunk_count_.store(0, std::memory_order_relaxed);
    running_.store(false);
    AgentRunnerTurn turn;
    turn.prompt = active_run_prompt_;
    turn.autonomy_mode = active_run_autonomy_mode_;
    if (response.has_value()) {
      turn.native_actions = ExtractNativeActionsFromAgentResponse(*response);
      turn.response = *response;
    } else {
      turn.error = error;
    }
    if (auto completed = std::exchange(active_completion_, {})) {
      if (!completed(turn)) {
        active_run_prompt_.clear();
        return;
      }
    }
    if (response) {
      last_response_ = std::move(response);
      last_error_.clear();
    } else {
      last_error_ = std::move(error);
    }
    history_.push_back(std::move(turn));
    active_run_prompt_.clear();
    if (!transcript_path_.empty()) {
      SaveTranscriptToFile(transcript_path_);
    }
  }
}

cli::AgentBackendProbeOptions AgentRunnerView::BuildProbeOptions() const {
  cli::AgentBackendProbeOptions opts;
  opts.timeout_ms = 400;
  opts.probe_cli = true;
  opts.probe_local = true;
  if (!endpoint_override_.empty()) {
    if (selected_provider_ == cli::kProviderLmStudio) {
      opts.lmstudio_url = endpoint_override_;
    } else if (selected_provider_ == cli::kProviderOllama) {
      opts.ollama_url = endpoint_override_;
    } else if (selected_provider_ == cli::kProviderLlamaCpp) {
      opts.llamacpp_url = endpoint_override_;
    } else if (selected_provider_ == cli::kProviderOpenAiCompatible) {
      opts.custom_endpoint = endpoint_override_;
    }
  }
  return opts;
}

void AgentRunnerView::ApplyProbeResults(
    std::vector<cli::AgentBackendStatus> results) {
  bool custom_present = false;
  for (auto& status : results) {
    if (status.kind == cli::AgentBackendKind::kLocalOpenAiServer) {
      status.display_name =
          LocalDisplayLabel(cli::GetLocalServerPreset(status.provider_id));
    }
    if (status.provider_id == cli::kProviderOpenAiCompatible) {
      custom_present = true;
    }
  }
  if (!custom_present) {
    const auto preset =
        cli::GetLocalServerPreset(cli::kProviderOpenAiCompatible);
    cli::AgentBackendStatus custom;
    custom.provider_id = preset.provider_id;
    custom.display_name = LocalDisplayLabel(preset);
    custom.kind = cli::AgentBackendKind::kLocalOpenAiServer;
    custom.endpoint_or_binary = endpoint_override_;
    custom.detail =
        endpoint_override_.empty() ? "enter base URL" : "not probed";
    results.push_back(std::move(custom));
  }

  backends_ = std::move(results);

  const cli::AgentBackendStatus* exact_current = nullptr;
  for (const auto& backend : backends_) {
    if (backend.provider_id == selected_provider_) {
      exact_current = &backend;
      break;
    }
  }
  if (!exact_current || !exact_current->available ||
      !exact_current->reachable) {
    // Prefer an available backend automatically if current is missing or off.
    for (const auto& candidate : backends_) {
      if (candidate.available && candidate.reachable) {
        SelectProvider(candidate.provider_id);
        return;
      }
    }
    if (!exact_current && !backends_.empty()) {
      SelectProvider(backends_.front().provider_id);
      return;
    }
  }
  if (exact_current) {
    if (selected_model_.empty() && !exact_current->active_model.empty()) {
      selected_model_ = exact_current->active_model;
    }
  }
}

void AgentRunnerView::StartProbeAsync() {
  PollAsyncResults();
  if (probing_.load()) {
    return;
  }
  if (probe_thread_.joinable()) {
    probe_thread_.join();
  }
  probing_.store(true);
  probe_done_.store(false);
  cli::AgentBackendProbeOptions opts = BuildProbeOptions();
  probe_thread_ = std::thread([this, opts = std::move(opts)]() {
    auto probed = cli::ProbeAgentBackends(opts);
    {
      std::lock_guard<std::mutex> lock(probe_mutex_);
      pending_probe_results_ = std::move(probed);
    }
    probe_done_.store(true);
  });
}

void AgentRunnerView::ProbeSyncForTest(
    const cli::AgentBackendProbeOptions& options) {
  auto_probed_once_ = true;
  ApplyProbeResults(cli::ProbeAgentBackends(options));
}

int AgentRunnerView::AvailableBackendCount() const {
  int count = 0;
  for (const auto& backend : backends_) {
    if (backend.available && backend.reachable) {
      ++count;
    }
  }
  return count;
}

const cli::AgentBackendStatus* AgentRunnerView::SelectedBackend() const {
  for (const auto& backend : backends_) {
    if (backend.provider_id == selected_provider_) {
      return &backend;
    }
  }
  return backends_.empty() ? nullptr : &backends_.front();
}

void AgentRunnerView::SelectProvider(const std::string& provider_id) {
  selected_provider_ = provider_id;
  const auto* backend = SelectedBackend();
  if (!backend) {
    return;
  }
  selected_model_ = backend->active_model;
  if (selected_model_.empty() && !backend->models.empty()) {
    selected_model_ = backend->models.front().name;
  }
  if (backend->kind == cli::AgentBackendKind::kLocalOpenAiServer) {
    const auto preset = cli::GetLocalServerPreset(backend->provider_id);
    endpoint_override_ = backend->endpoint_or_binary.empty()
                             ? preset.default_base_url
                             : backend->endpoint_or_binary;
  } else {
    endpoint_override_.clear();
  }
  NotifyBackendSelectionChanged();
}

void AgentRunnerView::SetSelectedModel(const std::string& model) {
  if (selected_model_ == model) {
    return;
  }
  selected_model_ = model;
  NotifyBackendSelectionChanged();
}

void AgentRunnerView::NotifyBackendSelectionChanged() {
  if (on_backend_selection_changed_) {
    on_backend_selection_changed_(selected_provider_, selected_model_);
  }
}

void AgentRunnerView::TriggerNativeAction(const AgentReviewActionChip& chip) {
  if (!on_native_action_) {
    if (toast_manager_) {
      toast_manager_->Show("Native editor actions are not wired in this view.",
                           ToastType::kWarning);
    }
    return;
  }
  const absl::Status status = on_native_action_(chip);
  if (!status.ok()) {
    if (toast_manager_) {
      toast_manager_->Show(std::string(status.message()), ToastType::kError);
    }
  } else if (toast_manager_) {
    const std::string label = chip.label.empty() ? chip.command : chip.label;
    toast_manager_->Show(absl::StrFormat("Jumped to %s", label),
                         ToastType::kInfo);
  }
}

void AgentRunnerView::SeedPrompt(const std::string& title,
                                 const std::string& context,
                                 const std::string& prompt) {
  seeded_title_ = title;
  seeded_context_ = context;
  include_seeded_context_ = !context.empty();
  if (!prompt.empty()) {
    prompt_text_ = prompt;
  }
}

void AgentRunnerView::ClearSeededContext() {
  seeded_title_.clear();
  seeded_context_.clear();
  include_seeded_context_ = false;
}

void AgentRunnerView::SetAutonomyMode(AgentAutonomyMode mode) {
  if (autonomy_mode_ == mode) {
    return;
  }
  autonomy_mode_ = mode;
  if (on_autonomy_mode_changed_) {
    on_autonomy_mode_changed_(mode);
  }
}

std::string AgentRunnerView::BuildSystemInstruction() const {
  std::string instruction =
      cli::BuildAgentPromptContext(CaptureContextSnapshot());
  const char* directive = AgentAutonomyModePromptDirective(autonomy_mode_);
  if (directive != nullptr && directive[0] != '\0') {
    if (!instruction.empty()) {
      instruction += "\n\n";
    }
    instruction += directive;
  }
  if (!instruction.empty()) {
    instruction += "\n\n";
  }
  instruction +=
      "Native editor navigation: when referencing specific targets, use hex "
      "IDs such as `room 0x65`, `map 0x28`, `sheet 0x3A`, or `sprite 0xE8` "
      "so yaze can surface clickable jump chips directly in the chat.";
  return instruction;
}

void AgentRunnerView::RequestClearHistory() {
  if (!HasClearableHistory()) {
    return;
  }
  pending_clear_history_ = true;
  open_clear_history_popup_ = true;
}

bool AgentRunnerView::ConfirmClearHistory() {
  if (!pending_clear_history_) {
    return false;
  }
  history_.clear();
  last_response_.reset();
  last_error_.clear();
  scroll_anchor_.Reset();
  pending_clear_history_ = false;
  open_clear_history_popup_ = false;
  if (!transcript_path_.empty()) {
    SaveTranscriptToFile(transcript_path_);
  }
  if (toast_manager_) {
    toast_manager_->Show("Cleared agent runner history", ToastType::kInfo);
  }
  return true;
}

void AgentRunnerView::CancelClearHistory() {
  pending_clear_history_ = false;
  open_clear_history_popup_ = false;
}

void AgentRunnerView::AppendHistoryTurnForTest(AgentRunnerTurn turn) {
  if (turn.response.has_value()) {
    if (turn.native_actions.empty()) {
      turn.native_actions =
          ExtractNativeActionsFromAgentResponse(*turn.response);
    }
    last_response_ = turn.response;
    last_error_.clear();
  } else if (!turn.error.empty()) {
    last_error_ = turn.error;
  }
  history_.push_back(std::move(turn));
}

cli::AgentContextSnapshot AgentRunnerView::CaptureContextSnapshot() const {
  cli::AgentContextSnapshot snap;
  if (include_project_rom_context_) {
    if (project_) {
      snap.project_name = project_->name;
      snap.project_path = project_->filepath;
    }
    if (rom_ && rom_->is_loaded()) {
      snap.rom_title = rom_->title();
      snap.rom_path = rom_->filename();
    }
  }
  std::vector<std::string> extra_parts;
  if (include_editor_context_ && live_editor_context_provider_) {
    const AgentLiveEditorContext live = live_editor_context_provider_();
    snap.active_editor = live.active_editor;
    snap.active_map_id = live.active_map_id;
    snap.active_room_id = live.active_room_id;
    if (live.active_sheet_id >= 0) {
      extra_parts.push_back(absl::StrFormat("Active graphics sheet: 0x%02X",
                                            live.active_sheet_id));
    }
    if (!live.selection_summary.empty()) {
      extra_parts.push_back("Selection: " + live.selection_summary);
    }
  }
  if (include_plan_context_ && plan_summary_provider_) {
    snap.plan_summary = plan_summary_provider_();
  }
  if (include_seeded_context_ && !seeded_context_.empty()) {
    extra_parts.push_back(seeded_context_);
  }
  if (!extra_parts.empty()) {
    snap.extra_context = absl::StrJoin(extra_parts, "\n");
  }
  return snap;
}

bool AgentRunnerView::TryHandleSlashCommand(std::string_view prompt) {
  const auto parsed = ParseAgentSlashCommand(prompt);
  if (!parsed.has_value()) {
    return false;
  }
  switch (parsed->kind) {
    case AgentSlashCommandKind::kHelp: {
      AgentRunnerTurn turn;
      turn.prompt = std::string(absl::StripAsciiWhitespace(prompt));
      turn.autonomy_mode = autonomy_mode_;
      cli::AgentResponse resp;
      resp.provider = "local";
      resp.model = "slash-commands";
      resp.text_response =
          "Local slash commands (run immediately without calling an LLM):\n"
          "- /room <hex|dec> — Jump to dungeon room (e.g. /room 0x65)\n"
          "- /map <hex|dec> — Jump to overworld map (e.g. /map 0x28)\n"
          "- /sheet <hex|dec> — Jump to graphics sheet (e.g. /sheet 0x3A)\n"
          "- /sprite <hex|dec> — Jump to sprite (e.g. /sprite 0xE8)\n"
          "- /editor <name> — Switch editor (dungeon, overworld, graphics, "
          "sprite, palette, music, screen, message, assembly)\n"
          "- /panel <id> — Open workspace panel (e.g. /panel "
          "overworld.proposals)\n"
          "- /proposal <path> — Open a proposal packet JSON\n"
          "- /run <z3ed cmd> — Run a safe read-only z3ed inspection command\n"
          "- /mode <suggest|stage|auto> — Switch autonomy mode\n"
          "- /probe — Refresh local/CLI agent backends\n"
          "- /clear — Clear runner chat history";
      turn.response = resp;
      last_response_ = std::move(resp);
      last_error_.clear();
      history_.push_back(std::move(turn));
      if (!transcript_path_.empty()) {
        SaveTranscriptToFile(transcript_path_);
      }
      prompt_text_.clear();
      return true;
    }
    case AgentSlashCommandKind::kClear:
      RequestClearHistory();
      prompt_text_.clear();
      return true;
    case AgentSlashCommandKind::kProbe:
      StartProbeAsync();
      prompt_text_.clear();
      return true;
    case AgentSlashCommandKind::kAutonomy:
      SetAutonomyMode(parsed->autonomy_mode);
      if (toast_manager_) {
        toast_manager_->Show(
            absl::StrFormat("Autonomy mode: %s",
                            AgentAutonomyModeLabel(parsed->autonomy_mode)),
            ToastType::kInfo);
      }
      prompt_text_.clear();
      return true;
    case AgentSlashCommandKind::kNativeAction:
      TriggerNativeAction(parsed->native_action);
      prompt_text_.clear();
      return true;
    case AgentSlashCommandKind::kRunZ3ed:
      if (!IsReadOnlyZ3edCommand(parsed->argument)) {
        if (toast_manager_) {
          toast_manager_->Show(
              "Blocked non-read-only or unsafe z3ed command. Only read-only "
              "inspection commands can run directly from chat.",
              ToastType::kWarning);
        }
        return true;
      }
      if (StartReadOnlyCommandAsync(parsed->argument)) {
        prompt_text_.clear();
      } else if (toast_manager_) {
        toast_manager_->Show("A read-only z3ed command is already running.",
                             ToastType::kInfo);
      }
      return true;
  }
  return false;
}

void AgentRunnerView::StartRunAsync(RunCompletion completion) {
  PollAsyncResults();
  if (running_.load()) {
    return;
  }
  const std::string prompt(absl::StripAsciiWhitespace(prompt_text_));
  if (prompt.empty()) {
    return;
  }
  if (TryHandleSlashCommand(prompt)) {
    return;
  }
  if (run_thread_.joinable()) {
    run_thread_.join();
  }

  cli::AgentBackendConfig config;
  config.provider = selected_provider_.empty() ? std::string(cli::kProviderAuto)
                                               : selected_provider_;
  const std::string override_model(
      absl::StripAsciiWhitespace(custom_model_override_));
  config.model = override_model.empty() ? selected_model_ : override_model;
  if (const auto* backend = SelectedBackend();
      backend && backend->kind == cli::AgentBackendKind::kLocalOpenAiServer) {
    config.endpoint =
        std::string(absl::StripAsciiWhitespace(endpoint_override_));
    config.api_key_env = std::string(absl::StripAsciiWhitespace(api_key_env_));
  }
  if (project_ && !project_->filepath.empty()) {
    config.working_directory =
        std::filesystem::path(project_->filepath).parent_path().string();
  }
  config.system_instruction =
      completion ? "Investigate only. Never modify files or the active session."
                 : BuildSystemInstruction();
  config.cancel_requested = &cancel_requested_;

  std::vector<cli::agent::ChatMessage> conversation_history;
  if (!completion && include_chat_history_) {
    conversation_history = BuildAgentConversationHistory(history_, prompt);
  } else {
    conversation_history.push_back(
        {.sender = cli::agent::ChatMessage::Sender::kUser, .message = prompt});
  }

  {
    std::lock_guard<std::mutex> lock(stream_mutex_);
    streaming_text_.clear();
  }
  streaming_chunk_count_.store(0, std::memory_order_relaxed);

  cancel_requested_.store(false);
  running_.store(true);
  run_done_.store(false);
  run_started_at_ = std::chrono::steady_clock::now();
  active_completion_ = std::move(completion);
  active_run_prompt_ = prompt;
  active_run_autonomy_mode_ = autonomy_mode_;
  prompt_text_.clear();
  last_error_.clear();

  run_thread_ =
      std::thread([this, config = std::move(config),
                   conversation_history = std::move(conversation_history)]() {
        auto service_or = cli::CreateAgentService(config);
        if (!service_or.ok()) {
          std::lock_guard<std::mutex> lock(run_mutex_);
          pending_error_ = std::string(service_or.status().message());
          run_done_.store(true);
          return;
        }
        auto response_or =
            (*service_or)
                ->GenerateResponseStreaming(
                    conversation_history, [this](absl::string_view chunk) {
                      if (chunk.empty()) {
                        return;
                      }
                      {
                        std::lock_guard<std::mutex> lock(stream_mutex_);
                        streaming_text_.append(chunk.data(), chunk.size());
                      }
                      streaming_chunk_count_.fetch_add(
                          1, std::memory_order_relaxed);
                    });
        {
          std::lock_guard<std::mutex> lock(run_mutex_);
          if (response_or.ok()) {
            pending_response_ = std::move(*response_or);
          } else {
            pending_error_ = std::string(response_or.status().message());
          }
        }
        run_done_.store(true);
      });
}

void AgentRunnerView::CancelRun() {
  cancel_requested_.store(true);
}

void AgentRunnerView::DrawBackendSelector(bool compact) {
  const auto* selected = SelectedBackend();
  const std::string preview =
      selected ? selected->display_name : std::string("Select backend");

  if (compact && !compact_config_expanded_) {
    if (selected) {
      const bool ready = selected->available && selected->reachable;
      gui::ColoredText(ready ? ICON_MD_CHECK_CIRCLE : ICON_MD_ERROR,
                       ready ? gui::GetSuccessColor() : gui::GetErrorColor());
      if (ImGui::IsItemHovered() && !selected->detail.empty()) {
        ImGui::SetTooltip("%s", selected->detail.c_str());
      }
      ImGui::SameLine();
    }
    const std::string active_model =
        !custom_model_override_.empty()
            ? custom_model_override_
            : (selected_model_.empty() ? std::string("default")
                                       : selected_model_);
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s", preview.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("· %s", active_model.c_str());
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_TUNE "##toggle_compact_cfg")) {
      compact_config_expanded_ = true;
    }
    ImGui::SetItemTooltip("%s", "Configure backend, model, and endpoint");
    ImGui::SameLine();
    {
      gui::DisabledScope disabled_probe(probing_.load());
      if (gui::SmallIconButton(ICON_MD_REFRESH "##compact_probe")) {
        StartProbeAsync();
      }
    }
    ImGui::SetItemTooltip(
        "%s", probing_.load() ? "Probing backends..." : "Probe backends");
    return;
  }

  if (selected) {
    const bool ready = selected->available && selected->reachable;
    gui::ColoredText(ready ? ICON_MD_CHECK_CIRCLE : ICON_MD_ERROR,
                     ready ? gui::GetSuccessColor() : gui::GetErrorColor());
    if (ImGui::IsItemHovered() && !selected->detail.empty()) {
      ImGui::SetTooltip("%s", selected->detail.c_str());
    }
    ImGui::SameLine();
  }

  ImGui::SetNextItemWidth(compact ? -108.0f : -148.0f);
  if (ImGui::BeginCombo("##backend_combo", preview.c_str())) {
    ImGui::TextDisabled("CLI Harnesses");
    for (const auto& backend : backends_) {
      if (backend.kind != cli::AgentBackendKind::kCliHarness) {
        continue;
      }
      gui::IdScope backend_scope(backend.provider_id.c_str());
      const bool ready = backend.available && backend.reachable;
      const std::string label = absl::StrFormat(
          "%s %s  [%s]", ready ? ICON_MD_CHECK_CIRCLE : ICON_MD_ERROR,
          backend.display_name, ready ? "ready" : "off");
      if (ImGui::Selectable(label.c_str(),
                            backend.provider_id == selected_provider_)) {
        SelectProvider(backend.provider_id);
      }
    }
    ImGui::Separator();
    ImGui::TextDisabled("Local OpenAI-Compatible Servers");
    for (const auto& backend : backends_) {
      if (backend.kind != cli::AgentBackendKind::kLocalOpenAiServer) {
        continue;
      }
      gui::IdScope backend_scope(backend.provider_id.c_str());
      const bool ready = backend.available && backend.reachable;
      const std::string label = absl::StrFormat(
          "%s %s  [%s]", ready ? ICON_MD_CHECK_CIRCLE : ICON_MD_ERROR,
          backend.display_name, ready ? "ready" : "off");
      if (ImGui::Selectable(label.c_str(),
                            backend.provider_id == selected_provider_)) {
        SelectProvider(backend.provider_id);
      }
    }
    ImGui::EndCombo();
  }

  ImGui::SameLine();
  {
    gui::DisabledScope disabled_probe(probing_.load());
    if (ImGui::SmallButton(probing_.load() ? "Probing..."
                                           : (compact ? ICON_MD_REFRESH " Probe"
                                                      : ICON_MD_REFRESH
                                                  " Probe Backends"))) {
      StartProbeAsync();
    }
  }
  if (compact) {
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_EXPAND_LESS "##collapse_compact_cfg")) {
      compact_config_expanded_ = false;
    }
    ImGui::SetItemTooltip("%s", "Collapse backend configuration");
  }

  if (selected) {
    ImGui::TextDisabled("%s (%d/%zu ready)", selected->detail.c_str(),
                        AvailableBackendCount(), backends_.size());
  }

  // Local OpenAI server configuration (endpoint + optional API key env var).
  if (selected && selected->kind == cli::AgentBackendKind::kLocalOpenAiServer) {
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##endpoint_url",
                             "Endpoint URL (e.g. http://127.0.0.1:1234)",
                             &endpoint_override_);
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##api_key_env",
                             "API key env var (optional, e.g. OPENAI_API_KEY)",
                             &api_key_env_);
  }

  // Model selector + manual model override.
  if (selected) {
    const std::string model_preview = selected_model_.empty()
                                          ? std::string("(default model)")
                                          : selected_model_;
    ImGui::SetNextItemWidth(compact ? -1.0f
                                    : ImGui::GetContentRegionAvail().x * 0.52f);
    if (ImGui::BeginCombo("##model_combo", model_preview.c_str())) {
      if (ImGui::Selectable("(default model)", selected_model_.empty())) {
        SetSelectedModel("");
      }
      for (const auto& model : selected->models) {
        const std::string display =
            model.display_name.empty() ? model.name : model.display_name;
        if (ImGui::Selectable(display.c_str(), selected_model_ == model.name)) {
          SetSelectedModel(model.name);
        }
      }
      ImGui::EndCombo();
    }
    if (!compact) {
      ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##model_override", "Manual model override",
                             &custom_model_override_);
  }
}

void AgentRunnerView::DrawAutonomySelector(bool compact) {
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", compact ? "Mode" : "Autonomy");
  ImGui::SameLine();
  const std::string preview =
      absl::StrFormat("%s %s", AgentAutonomyModeIcon(autonomy_mode_),
                      AgentAutonomyModeLabel(autonomy_mode_));
  ImGui::SetNextItemWidth(compact ? -1.0f : gui::ScaledPx(185.0f));
  if (ImGui::BeginCombo("##autonomy_mode_combo", preview.c_str())) {
    for (const AgentAutonomyMode candidate :
         {AgentAutonomyMode::kSuggestOnly, AgentAutonomyMode::kStageProposal,
          AgentAutonomyMode::kAutoVerify}) {
      const bool selected = (candidate == autonomy_mode_);
      const std::string label =
          absl::StrFormat("%s %s", AgentAutonomyModeIcon(candidate),
                          AgentAutonomyModeLabel(candidate));
      if (ImGui::Selectable(label.c_str(), selected)) {
        SetAutonomyMode(candidate);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", AgentAutonomyModeDescription(candidate));
      }
      if (selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", AgentAutonomyModeDescription(autonomy_mode_));
  }
}

void AgentRunnerView::DrawContextChips(const AgentLiveEditorContext& live_ctx) {
  ImGui::Checkbox("Project/ROM", &include_project_rom_context_);
  ImGui::SameLine();
  std::string editor_chip = "Editor";
  if (live_ctx.active_room_id >= 0 && live_ctx.active_editor == "Dungeon") {
    editor_chip = absl::StrFormat("Room 0x%02X", live_ctx.active_room_id);
  } else if (live_ctx.active_map_id >= 0 &&
             live_ctx.active_editor == "Overworld") {
    editor_chip = absl::StrFormat("Map 0x%02X", live_ctx.active_map_id);
  } else if (live_ctx.active_sheet_id >= 0 &&
             live_ctx.active_editor == "Graphics") {
    editor_chip = absl::StrFormat("Sheet 0x%02X", live_ctx.active_sheet_id);
  } else if (!live_ctx.active_editor.empty()) {
    editor_chip = live_ctx.active_editor;
  }
  ImGui::Checkbox(absl::StrFormat("%s##editor_ctx", editor_chip).c_str(),
                  &include_editor_context_);
  ImGui::SameLine();
  ImGui::Checkbox("Plan", &include_plan_context_);
  ImGui::SameLine();
  const std::string history_label =
      history_.empty() ? std::string("History")
                       : absl::StrFormat("History (%zu)", history_.size());
  ImGui::Checkbox(absl::StrFormat("%s##history_ctx", history_label).c_str(),
                  &include_chat_history_);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s",
                      "Send prior turns to the backend for multi-turn chat");
  }
  if (!seeded_context_.empty()) {
    const std::string chip =
        seeded_title_.empty() ? "Seeded" : ("Seed: " + seeded_title_);
    ImGui::Checkbox(chip.c_str(), &include_seeded_context_);
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CLEAR "##clear_seed")) {
      ClearSeededContext();
    }
    ImGui::SetItemTooltip("%s", "Clear the seeded context");
  }
}

void AgentRunnerView::DrawPromptInput(bool compact) {
  const float input_h = ImGui::GetTextLineHeight() * (compact ? 3.8f : 5.0f);
  ImGui::InputTextMultiline("##agent_prompt", &prompt_text_,
                            ImVec2(-1.0f, input_h));

  const bool is_running = running_.load();
  const bool can_run =
      !is_running && !absl::StripAsciiWhitespace(prompt_text_).empty();

  // Support Cmd+Enter (macOS) / Ctrl+Enter (Win/Linux) to submit from composer.
  if (can_run && ImGui::IsItemFocused()) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool primary_mod = io.KeySuper || io.KeyCtrl;
    if (primary_mod && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                        ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
      StartRunAsync();
    }
  }

  DrawSlashCommandHints();

  {
    gui::DisabledScope disabled_run(!can_run);
    if (ImGui::Button(ICON_MD_PLAY_ARROW " Run")) {
      StartRunAsync();
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    if (!can_run) {
      ImGui::SetTooltip("%s", is_running
                                  ? "Wait for or cancel the active run first"
                                  : "Enter a prompt to run");
    } else {
      ImGui::SetTooltip("Run prompt (%s+Enter)", gui::GetCtrlDisplayName());
    }
  }

  if (is_running) {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_STOP " Cancel")) {
      CancelRun();
    }
    ImGui::SameLine();
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                      run_started_at_)
            .count();
    gui::ColoredTextF(gui::GetInfoColor(), "%s Running... %.1fs",
                      SpinnerGlyph(elapsed), elapsed);
  } else {
    const bool has_history = HasClearableHistory();
    ImGui::SameLine();
    {
      gui::DisabledScope disabled_copy(history_.empty());
      if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy Chat")) {
        ImGui::SetClipboardText(
            FormatAgentTranscriptMarkdown(history_).c_str());
        if (toast_manager_) {
          toast_manager_->Show("Copied agent transcript as Markdown",
                               ToastType::kInfo);
        }
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", history_.empty()
                                  ? "No transcript turns to copy"
                                  : "Copy full conversation as Markdown");
    }
    ImGui::SameLine();
    {
      gui::DisabledScope disabled_clear(!has_history);
      if (ImGui::SmallButton(ICON_MD_DELETE_SWEEP " Clear History")) {
        RequestClearHistory();
      }
    }
    if (!has_history &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", "No runner history to clear");
    }
    if (compact && on_open_desk_) {
      ImGui::SameLine();
      if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW " Open Desk")) {
        on_open_desk_();
      }
    }
  }
  DrawClearHistoryConfirm();
}

void AgentRunnerView::DrawClearHistoryConfirm() {
  if (open_clear_history_popup_) {
    open_clear_history_popup_ = false;
    ImGui::OpenPopup(kClearHistoryPopupId);
  }
  if (!pending_clear_history_) {
    return;
  }
  const std::string message = absl::StrFormat(
      "Clear %zu recorded agent turn%s and response output? This cannot be "
      "undone.",
      history_.size(), history_.size() == 1 ? "" : "s");
  const bool was_open = ImGui::IsPopupOpen(kClearHistoryPopupId);
  if (gui::ConfirmationDialog(kClearHistoryPopupId, "Clear agent history?",
                              message.c_str(), "Clear History", "Cancel")) {
    ConfirmClearHistory();
  } else if (was_open && !ImGui::IsPopupOpen(kClearHistoryPopupId)) {
    CancelClearHistory();
  }
}

void AgentRunnerView::DrawStarterPrompts(
    const AgentLiveEditorContext& live_ctx) {
  struct Starter {
    std::string label;
    std::string prompt;
  };
  std::vector<Starter> starters;
  if (live_ctx.active_room_id >= 0) {
    starters.push_back(
        {absl::StrFormat(ICON_MD_CASTLE " Inspect Room 0x%02X",
                         live_ctx.active_room_id),
         absl::StrFormat(
             "Inspect dungeon room 0x%02X: summarize layout, doors, sprites, "
             "and potential anomalies.",
             live_ctx.active_room_id)});
  }
  if (live_ctx.active_map_id >= 0) {
    starters.push_back(
        {absl::StrFormat(ICON_MD_MAP " Audit Map 0x%02X",
                         live_ctx.active_map_id),
         absl::StrFormat(
             "Audit overworld map 0x%02X: check exits, entrances, transitions, "
             "and suggest read-only z3ed verification commands.",
             live_ctx.active_map_id)});
  }
  if (live_ctx.active_sheet_id >= 0 && live_ctx.active_editor == "Graphics") {
    starters.push_back(
        {absl::StrFormat(ICON_MD_IMAGE " Inspect Sheet 0x%02X",
                         live_ctx.active_sheet_id),
         absl::StrFormat(
             "Explain how graphics sheet 0x%02X is used and what palettes "
             "pair with it.",
             live_ctx.active_sheet_id)});
  }
  if (plan_summary_provider_ && !plan_summary_provider_().empty()) {
    starters.push_back(
        {ICON_MD_ROUTE " Summarize Active Plan",
         "Summarize the active project plan, open decisions, and next "
         "recommended verification steps."});
  }
  starters.push_back(
      {ICON_MD_LIGHTBULB_OUTLINE " Suggest Next Checks",
       "Based on the current project and editor context, suggest the most "
       "useful read-only checks to run next."});

  ImGui::Spacing();
  ImGui::TextDisabled("Quick prompts:");
  const float max_x =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  for (size_t i = 0; i < starters.size(); ++i) {
    gui::IdScope starter_scope(static_cast<int>(i));
    const float next_w = ImGui::CalcTextSize(starters[i].label.c_str()).x +
                         ImGui::GetStyle().FramePadding.x * 2.0f;
    if (i > 0 &&
        ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + next_w <
            max_x) {
      ImGui::SameLine();
    }
    if (ImGui::SmallButton(starters[i].label.c_str())) {
      prompt_text_ = starters[i].prompt;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Fill prompt: %s", starters[i].prompt.c_str());
    }
  }
}

void AgentRunnerView::DrawSlashCommandHints() {
  const std::string_view trimmed = absl::StripAsciiWhitespace(prompt_text_);
  if (trimmed.empty() || trimmed.front() != '/' ||
      trimmed.find('\n') != std::string_view::npos) {
    return;
  }
  struct Hint {
    const char* prefix;
    const char* fill;
    const char* desc;
  };
  static constexpr Hint kHints[] = {
      {"/room", "/room 0x", "Jump to dungeon room"},
      {"/map", "/map 0x", "Jump to overworld map"},
      {"/sheet", "/sheet 0x", "Jump to graphics sheet"},
      {"/sprite", "/sprite 0x", "Jump to sprite"},
      {"/editor", "/editor dungeon", "Switch active editor"},
      {"/panel", "/panel ", "Open workspace panel"},
      {"/proposal", "/proposal ", "Open proposal packet"},
      {"/run", "/run rom-info", "Run read-only z3ed command"},
      {"/mode", "/mode stage", "Switch autonomy mode"},
      {"/probe", "/probe", "Refresh agent backends"},
      {"/clear", "/clear", "Clear chat history"},
      {"/help", "/help", "Show all slash commands"},
  };

  size_t space_pos = trimmed.find(' ');
  const std::string typed_prefix = absl::AsciiStrToLower(
      space_pos == std::string_view::npos ? trimmed
                                          : trimmed.substr(0, space_pos));

  std::vector<const Hint*> matches;
  for (const auto& hint : kHints) {
    if (absl::StartsWith(hint.prefix, typed_prefix)) {
      matches.push_back(&hint);
    }
  }
  if (matches.empty()) {
    return;
  }
  const float max_x =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const size_t limit = std::min<size_t>(matches.size(), 6);
  for (size_t i = 0; i < limit; ++i) {
    gui::IdScope hint_scope(static_cast<int>(i));
    const float next_w = ImGui::CalcTextSize(matches[i]->prefix).x +
                         ImGui::GetStyle().FramePadding.x * 2.0f;
    if (i > 0 &&
        ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + next_w <
            max_x) {
      ImGui::SameLine();
    }
    if (ImGui::SmallButton(matches[i]->prefix)) {
      prompt_text_ = matches[i]->fill;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s (%s)", matches[i]->desc, matches[i]->fill);
    }
  }
}

void AgentRunnerView::DrawFormattedResponseText(std::string_view text) {
  const auto blocks = ParseAgentResponseBlocks(text);
  for (size_t i = 0; i < blocks.size(); ++i) {
    const auto& block = blocks[i];
    gui::IdScope block_scope(static_cast<int>(i));
    switch (block.kind) {
      case AgentResponseBlockKind::kHeading:
        if (i > 0) {
          ImGui::Spacing();
        }
        gui::ColoredText(block.text.c_str(), gui::GetAccentColor());
        break;
      case AgentResponseBlockKind::kBullet:
        ImGui::Bullet();
        ImGui::TextWrapped("%s", block.text.c_str());
        break;
      case AgentResponseBlockKind::kCodeBlock: {
        ImGui::Spacing();
        gui::StyleColorGuard bg_guard(
            ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
        ImGui::BeginChild("##code_block", ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_HorizontalScrollbar);
        if (!block.language.empty()) {
          ImGui::TextDisabled("%s", block.language.c_str());
          ImGui::SameLine();
        }
        if (gui::SmallIconButton(ICON_MD_CONTENT_COPY "##copy_code")) {
          ImGui::SetClipboardText(block.text.c_str());
        }
        ImGui::SetItemTooltip("%s", "Copy code block");
        if (on_command_output_ && block.text.find('\n') == std::string::npos &&
            absl::StartsWith(absl::StripAsciiWhitespace(block.text), "z3ed ") &&
            IsReadOnlyZ3edCommand(block.text)) {
          ImGui::SameLine();
          const bool cmd_busy = command_running_.load();
          {
            gui::DisabledScope disabled_cmd(cmd_busy);
            if (gui::SmallIconButton(ICON_MD_PLAY_ARROW "##run_code_cmd")) {
              StartReadOnlyCommandAsync(
                  std::string(absl::StripAsciiWhitespace(block.text)));
            }
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "%s", cmd_busy ? "A read-only z3ed command is already running"
                               : "Run read-only z3ed command in Tool Output");
          }
        }
        ImGui::TextUnformatted(block.text.c_str());
        ImGui::EndChild();
        ImGui::Spacing();
        break;
      }
      case AgentResponseBlockKind::kParagraph:
        ImGui::TextWrapped("%s", block.text.c_str());
        break;
    }
  }
}

void AgentRunnerView::DrawNativeActionChips(
    const std::vector<AgentReviewActionChip>& actions) {
  if (actions.empty()) {
    return;
  }
  ImGui::Spacing();
  ImGui::TextDisabled(ICON_MD_NEAR_ME " Native Editor Actions:");
  const float max_x =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  for (size_t i = 0; i < actions.size(); ++i) {
    const auto& chip = actions[i];
    gui::IdScope chip_scope(static_cast<int>(i));
    const std::string label =
        absl::StrFormat("%s %s", NativeActionIcon(chip.command),
                        chip.label.empty() ? chip.command : chip.label);
    const float next_w = ImGui::CalcTextSize(label.c_str()).x +
                         ImGui::GetStyle().FramePadding.x * 2.0f;
    if (i > 0 &&
        ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + next_w <
            max_x) {
      ImGui::SameLine();
    }
    if (ImGui::SmallButton(label.c_str())) {
      TriggerNativeAction(chip);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Execute native action: %s", chip.command.c_str());
    }
  }
}

void AgentRunnerView::DrawResponseArea(bool /*compact*/,
                                       const AgentLiveEditorContext& live_ctx) {
  ImGui::Separator();

  if (!scroll_anchor_.pinned_to_bottom && scroll_anchor_.has_unread_below) {
    if (ImGui::SmallButton(ICON_MD_ARROW_DOWNWARD " Jump to latest output")) {
      scroll_anchor_.RequestJumpToBottom();
    }
  }

  ImGui::BeginChild("##agent_runner_response", ImVec2(0.0f, 0.0f),
                    ImGuiChildFlags_Borders);

  const bool is_running = running_.load();
  const size_t total_items = history_.size() + (is_running ? 1u : 0u);

  if (total_items == 0 && last_error_.empty() && !last_response_.has_value()) {
    ImGui::TextDisabled(
        "Ask about the active ROM or type / for commands (%s+Enter).",
        gui::GetCtrlDisplayName());
    DrawStarterPrompts(live_ctx);
    scroll_anchor_.Update(ImGui::GetScrollY(), ImGui::GetScrollMaxY(), 0);
    ImGui::EndChild();
    return;
  }

  std::string retry_prompt;

  for (size_t idx = 0; idx < history_.size(); ++idx) {
    const auto& turn = history_[idx];
    gui::IdScope turn_scope(static_cast<int>(idx));
    if (idx > 0) {
      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();
    }

    ImGui::TextDisabled(
        "%s [%s] Prompt:", AgentAutonomyModeIcon(turn.autonomy_mode),
        AgentAutonomyModeLabel(turn.autonomy_mode));
    if (!turn.prompt.empty()) {
      ImGui::SameLine();
      if (gui::SmallIconButton(ICON_MD_EDIT "##reuse_prompt")) {
        prompt_text_ = turn.prompt;
      }
      ImGui::SetItemTooltip("%s", "Reuse prompt in composer");
      ImGui::TextWrapped("%s", turn.prompt.c_str());
    }

    if (!turn.error.empty()) {
      gui::ColoredTextF(gui::GetErrorColor(), ICON_MD_ERROR " %s",
                        turn.error.c_str());
      if (!is_running && !turn.prompt.empty()) {
        if (ImGui::SmallButton(ICON_MD_REFRESH " Retry")) {
          retry_prompt = turn.prompt;
        }
      }
      continue;
    }

    if (!turn.response.has_value()) {
      continue;
    }

    const auto& resp = *turn.response;
    const bool has_warnings = !resp.warnings.empty();
    const char* status_icon =
        has_warnings ? ICON_MD_WARNING : ICON_MD_CHECK_CIRCLE;
    const ImVec4 status_col =
        has_warnings ? gui::GetWarningColor() : gui::GetSuccessColor();
    gui::ColoredTextF(status_col, "%s %s  |  %s  |  %.2fs", status_icon,
                      resp.provider.empty() ? selected_provider_.c_str()
                                            : resp.provider.c_str(),
                      resp.model.empty() ? "-" : resp.model.c_str(),
                      resp.latency_seconds);
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy Response")) {
      ImGui::SetClipboardText(resp.text_response.c_str());
    }

    for (const auto& warning : resp.warnings) {
      gui::ColoredTextF(gui::GetWarningColor(), ICON_MD_WARNING " %s",
                        warning.c_str());
    }

    if (!resp.reasoning.empty()) {
      if (ImGui::CollapsingHeader("Reasoning")) {
        ImGui::TextWrapped("%s", resp.reasoning.c_str());
      }
    }

    ImGui::Spacing();
    DrawFormattedResponseText(resp.text_response);

    if (!turn.native_actions.empty()) {
      DrawNativeActionChips(turn.native_actions);
    }

    if (!resp.commands.empty()) {
      ImGui::Spacing();
      ImGui::SeparatorText(absl::StrFormat(ICON_MD_TERMINAL
                                           " Suggested z3ed Commands (%zu)",
                                           resp.commands.size())
                               .c_str());
      for (size_t i = 0; i < resp.commands.size(); ++i) {
        gui::IdScope cmd_scope(static_cast<int>(i));
        const std::string full_cmd = absl::StartsWith(resp.commands[i], "z3ed ")
                                         ? resp.commands[i]
                                         : ("z3ed " + resp.commands[i]);
        if (gui::SmallIconButton(ICON_MD_CONTENT_COPY "##copy_cmd")) {
          ImGui::SetClipboardText(full_cmd.c_str());
        }
        ImGui::SetItemTooltip("%s", "Copy command");
        if (on_command_output_ && IsReadOnlyZ3edCommand(full_cmd)) {
          ImGui::SameLine();
          const bool cmd_busy = command_running_.load();
          {
            gui::DisabledScope disabled_cmd(cmd_busy);
            if (gui::SmallIconButton(ICON_MD_PLAY_ARROW "##run_ro_cmd")) {
              StartReadOnlyCommandAsync(full_cmd);
            }
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "%s",
                cmd_busy
                    ? "A read-only z3ed command is already running"
                    : "Run read-only z3ed command and show in Tool Output");
          }
        }
        ImGui::SameLine();
        ImGui::TextWrapped("%s", full_cmd.c_str());
      }
    }
  }

  // Immediate pending turn feedback + live streamed tokens while running.
  size_t stream_ticks = 0;
  if (is_running) {
    if (!history_.empty()) {
      ImGui::Spacing();
      ImGui::Separator();
      ImGui::Spacing();
    }
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                      run_started_at_)
            .count();
    ImGui::TextDisabled(
        "%s [%s] Prompt:", AgentAutonomyModeIcon(active_run_autonomy_mode_),
        AgentAutonomyModeLabel(active_run_autonomy_mode_));
    if (!active_run_prompt_.empty()) {
      ImGui::TextWrapped("%s", active_run_prompt_.c_str());
    }
    std::string stream_snapshot;
    {
      std::lock_guard<std::mutex> lock(stream_mutex_);
      stream_snapshot = streaming_text_;
    }
    stream_ticks = streaming_chunk_count_.load(std::memory_order_relaxed);
    const auto* backend = SelectedBackend();
    gui::ColoredTextF(
        gui::GetInfoColor(), "%s %s %s... %.1fs", SpinnerGlyph(elapsed),
        stream_snapshot.empty() ? "Waiting for" : "Streaming from",
        backend ? backend->display_name.c_str() : "agent", elapsed);
    if (!stream_snapshot.empty()) {
      ImGui::Spacing();
      gui::IdScope stream_scope("live_stream");
      DrawFormattedResponseText(stream_snapshot);
    }
  }

  if (scroll_anchor_.Update(ImGui::GetScrollY(), ImGui::GetScrollMaxY(),
                            total_items + stream_ticks)) {
    ImGui::SetScrollHereY(1.0f);
  }

  ImGui::EndChild();

  if (!retry_prompt.empty()) {
    prompt_text_ = std::move(retry_prompt);
    StartRunAsync();
  }
}

void AgentRunnerView::Draw() {
  PollAsyncResults();
  if (!auto_probed_once_) {
    auto_probed_once_ = true;
    StartProbeAsync();
  }
  const AgentLiveEditorContext live_ctx = live_editor_context_provider_
                                              ? live_editor_context_provider_()
                                              : AgentLiveEditorContext{};
  DrawBackendSelector(/*compact=*/false);
  ImGui::Separator();
  DrawAutonomySelector(/*compact=*/false);
  DrawContextChips(live_ctx);
  DrawPromptInput(/*compact=*/false);
  DrawResponseArea(/*compact=*/false, live_ctx);
}

void AgentRunnerView::DrawCompact() {
  PollAsyncResults();
  if (!auto_probed_once_) {
    auto_probed_once_ = true;
    StartProbeAsync();
  }
  const AgentLiveEditorContext live_ctx = live_editor_context_provider_
                                              ? live_editor_context_provider_()
                                              : AgentLiveEditorContext{};
  DrawBackendSelector(/*compact=*/true);
  ImGui::Separator();
  DrawAutonomySelector(/*compact=*/true);
  DrawContextChips(live_ctx);
  DrawPromptInput(/*compact=*/true);
  DrawResponseArea(/*compact=*/true, live_ctx);
}

}  // namespace yaze::editor
