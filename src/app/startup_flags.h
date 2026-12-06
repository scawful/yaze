#ifndef YAZE_APP_STARTUP_FLAGS_H_
#define YAZE_APP_STARTUP_FLAGS_H_

#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/string_view.h"

namespace yaze {

/**
 * @brief Tri-state toggle used for startup UI visibility controls.
 *
 * kAuto  - Use existing runtime logic (legacy behavior)
 * kShow  - Force the element to be shown on startup
 * kHide  - Force the element to be hidden on startup
 */
enum class StartupVisibility {
  kAuto,
  kShow,
  kHide,
};

/**
 * @brief Asset loading mode for editor resources.
 *
 * kAuto  - Choose based on runtime (e.g., headless/server => lazy).
 * kFull  - Load all editor assets on ROM load (legacy behavior).
 * kLazy  - Defer editor asset loading until first use.
 */
enum class AssetLoadMode {
  kAuto,
  kFull,
  kLazy,
};

inline StartupVisibility StartupVisibilityFromString(absl::string_view value) {
  const std::string lower = absl::AsciiStrToLower(std::string(value));
  if (lower == "show" || lower == "on" || lower == "visible") {
    return StartupVisibility::kShow;
  }
  if (lower == "hide" || lower == "off" || lower == "none") {
    return StartupVisibility::kHide;
  }
  return StartupVisibility::kAuto;
}

inline std::string StartupVisibilityToString(StartupVisibility value) {
  switch (value) {
    case StartupVisibility::kShow:
      return "show";
    case StartupVisibility::kHide:
      return "hide";
    case StartupVisibility::kAuto:
    default:
      return "auto";
  }
}

inline AssetLoadMode AssetLoadModeFromString(absl::string_view value) {
  const std::string lower = absl::AsciiStrToLower(std::string(value));
  if (lower == "full" || lower == "eager") {
    return AssetLoadMode::kFull;
  }
  if (lower == "lazy" || lower == "deferred" || lower == "on_demand") {
    return AssetLoadMode::kLazy;
  }
  return AssetLoadMode::kAuto;
}

inline std::string AssetLoadModeToString(AssetLoadMode value) {
  switch (value) {
    case AssetLoadMode::kFull:
      return "full";
    case AssetLoadMode::kLazy:
      return "lazy";
    case AssetLoadMode::kAuto:
    default:
      return "auto";
  }
}

/**
 * @brief True when the command line asks for a run with no editor window.
 *
 * Counts --headless, --service, --server, --export_symbols_fast and
 * --export_symbols. main() keeps unrecognized flags fatal for these runs so a
 * script fails at once; a GUI launch warns and opens instead. A bool flag set
 * to false (--headless=false, --headless 0) does not count. `args` excludes
 * argv[0].
 */
inline bool IsScriptedLaunch(const std::vector<std::string>& args) {
  static constexpr absl::string_view kModeFlags[] = {
      "--headless", "--service", "--server", "--export_symbols_fast"};
  for (size_t i = 0; i < args.size(); ++i) {
    const absl::string_view arg = args[i];
    absl::string_view name = arg;
    std::string value = "true";
    const size_t eq = arg.find('=');
    if (eq != absl::string_view::npos) {
      name = arg.substr(0, eq);
      value = std::string(arg.substr(eq + 1));
    } else if (i + 1 < args.size() && !absl::StartsWith(args[i + 1], "--")) {
      // FlagParser takes the next non-flag token as the value.
      value = args[i + 1];
    }
    if (name == "--export_symbols") {
      return true;
    }
    for (const absl::string_view mode_flag : kModeFlags) {
      if (name != mode_flag) {
        continue;
      }
      const std::string lower = absl::AsciiStrToLower(value);
      if (lower != "false" && lower != "0" && lower != "no" && lower != "off") {
        return true;
      }
    }
  }
  return false;
}

}  // namespace yaze

#endif  // YAZE_APP_STARTUP_FLAGS_H_
