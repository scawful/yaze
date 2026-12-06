#include "app/editor/menu/menu_shortcut_labels.h"

#include <cctype>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/editor/system/commands/shortcut_manager.h"
#include "app/gui/core/platform_keys.h"
#include "imgui/imgui.h"

namespace yaze {
namespace editor {

namespace {

absl::string_view TrimWhitespace(absl::string_view text) {
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.front()))) {
    text.remove_prefix(1);
  }
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  return text;
}

// Expand macOS modifier symbols (⌘, ⌥, ⇧, ⌃) into ParseShortcut()-compatible
// modifier tokens so raw symbol hints format consistently with text hints.
std::string ExpandModifierSymbols(absl::string_view input) {
  std::string out;
  out.reserve(input.size() * 2);

  auto append_mod = [&](absl::string_view mod, size_t& i, size_t len) {
    if (!out.empty() && out.back() != '+') {
      out.push_back('+');
    }
    out.append(mod.data(), mod.size());
    size_t next = i + len;
    while (next < input.size() &&
           std::isspace(static_cast<unsigned char>(input[next]))) {
      ++next;
    }
    if (next < input.size() && input[next] == '+') {
      i = next;
    } else {
      i = i + len - 1;
    }
    out.push_back('+');
  };

  for (size_t i = 0; i < input.size(); ++i) {
    const absl::string_view tail = input.substr(i);
    if (absl::StartsWith(tail, "\xE2\x8C\x98")) {  // ⌘
      append_mod("Cmd", i, 3);
    } else if (absl::StartsWith(tail, "\xE2\x8C\xA5")) {  // ⌥
      append_mod("Opt", i, 3);
    } else if (absl::StartsWith(tail, "\xE2\x87\xA7")) {  // ⇧
      append_mod("Shift", i, 3);
    } else if (absl::StartsWith(tail, "\xE2\x8C\x83")) {  // ⌃
      append_mod(gui::IsMacPlatform() ? "Super" : "Ctrl", i, 3);
    } else {
      out.push_back(input[i]);
    }
  }
  return out;
}

}  // namespace

std::string ShortcutLabelForAction(const ShortcutManager* shortcut_manager,
                                   absl::string_view action) {
  if (shortcut_manager == nullptr || action.empty()) {
    return "";
  }
  return shortcut_manager->GetDisplayString(std::string(action));
}

std::string FormatShortcutHint(absl::string_view shortcut_hint) {
  const absl::string_view trimmed = TrimWhitespace(shortcut_hint);
  if (trimmed.empty()) {
    return "";
  }

  const std::string expanded = ExpandModifierSymbols(trimmed);
  std::vector<absl::string_view> parts = absl::StrSplit(expanded, '+');
  size_t part_count = 0;
  for (absl::string_view part : parts) {
    part = TrimWhitespace(part);
    if (part.empty()) {
      return std::string(trimmed);
    }
    ++part_count;
  }

  const std::vector<ImGuiKey> keys = ParseShortcut(expanded);
  if (keys.size() != part_count) {
    return std::string(trimmed);
  }

  bool has_main_key = false;
  for (ImGuiKey key : keys) {
    if ((static_cast<int>(key) & ImGuiMod_Mask_) == 0) {
      has_main_key = true;
      break;
    }
  }
  if (!has_main_key) {
    return std::string(trimmed);
  }

  const std::string formatted = PrintShortcut(keys);
  if (formatted.empty() || formatted.back() == '+') {
    return std::string(trimmed);
  }
  if (!absl::StrContains(trimmed, '?') &&
      (formatted == "?" || absl::EndsWith(formatted, "+?"))) {
    return std::string(trimmed);
  }
  return formatted;
}

std::string ShortcutLabelForPanel(const ShortcutManager* shortcut_manager,
                                  absl::string_view card_id,
                                  absl::string_view fallback_hint) {
  if (shortcut_manager != nullptr && !card_id.empty()) {
    const std::string toggle_id = absl::StrCat("view.toggle.", card_id);
    if (const Shortcut* shortcut = shortcut_manager->FindShortcut(toggle_id);
        shortcut != nullptr) {
      return PrintShortcut(shortcut->keys);
    }
  }
  return FormatShortcutHint(fallback_hint);
}

}  // namespace editor
}  // namespace yaze
