#ifndef YAZE_APP_NET_UPDATE_CHECKER_H_
#define YAZE_APP_NET_UPDATE_CHECKER_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace yaze::net {

struct RemoteReleaseInfo {
  bool update_available = false;
  bool is_prerelease = false;
  std::string tag_name;
  std::string version;
  std::string title;
  std::string release_notes;
  std::string html_url;
  std::string published_at;
  std::string platform_asset_name;
  std::string platform_asset_url;
};

// Compares two semantic version strings (optional leading 'v' and optional
// '-prerelease' suffix, ignoring '+build' metadata).
// Returns < 0 if lhs < rhs, 0 if equal, > 0 if lhs > rhs.
// Follows SemVer precedence: 0.9.0-beta.1 < 0.9.0-rc.1 < 0.9.0 < 0.9.1-dev.1.
int CompareReleaseVersions(std::string_view lhs, std::string_view rhs);

// Returns the normalized platform token ("macos", "windows", "linux") for the
// current host OS.
std::string CurrentReleasePlatform();

// Parses either a single GitHub Release JSON object (/releases/latest) or an
// array of GitHub Release JSON objects (/releases?per_page=...) and selects the
// highest matching version according to `include_prereleases` and
// `platform_override` (defaults to CurrentReleasePlatform()).
absl::StatusOr<RemoteReleaseInfo> ParseGitHubReleasesJson(
    std::string_view json_body, std::string_view current_version,
    bool include_prereleases, std::string_view platform_override = {});

// Queries GitHub Releases over HTTPS using CreateHttpClient().
// Safe to call from a background worker thread; never touches ImGui state.
absl::StatusOr<RemoteReleaseInfo> CheckRemoteRelease(
    std::string_view current_version, bool include_prereleases,
    std::string_view repo_slug = "scawful/yaze",
    std::string_view api_base = "https://api.github.com");

}  // namespace yaze::net

#endif  // YAZE_APP_NET_UPDATE_CHECKER_H_
