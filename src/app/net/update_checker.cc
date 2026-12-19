#include "app/net/update_checker.h"

#include <algorithm>
#include <cctype>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "app/net/http_client.h"
#include "app/net/network_factory.h"
#include "util/json.h"

namespace yaze::net {

namespace {

struct ParsedSemVer {
  int major = 0;
  int minor = 0;
  int patch = 0;
  std::vector<std::string> prerelease;
  bool valid = false;
};

std::string NormalizeVersionString(std::string_view raw) {
  std::string s(absl::StripAsciiWhitespace(raw));
  if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) {
    s.erase(s.begin());
  }
  const size_t plus = s.find('+');
  if (plus != std::string::npos) {
    s.resize(plus);
  }
  return s;
}

ParsedSemVer ParseSemVer(std::string_view raw) {
  ParsedSemVer out;
  const std::string s = NormalizeVersionString(raw);
  if (s.empty()) {
    return out;
  }

  std::string_view core = s;
  std::string_view pre;
  const size_t dash = core.find('-');
  if (dash != std::string_view::npos) {
    pre = core.substr(dash + 1);
    core = core.substr(0, dash);
  }

  std::vector<std::string_view> parts = absl::StrSplit(core, '.');
  if (parts.empty() || parts.size() > 3) {
    return out;
  }
  if (!absl::SimpleAtoi(parts[0], &out.major)) {
    return out;
  }
  if (parts.size() >= 2 && !absl::SimpleAtoi(parts[1], &out.minor)) {
    return out;
  }
  if (parts.size() >= 3 && !absl::SimpleAtoi(parts[2], &out.patch)) {
    return out;
  }

  if (!pre.empty()) {
    for (std::string_view id : absl::StrSplit(pre, '.')) {
      if (!id.empty()) {
        out.prerelease.emplace_back(id);
      }
    }
  }
  out.valid = true;
  return out;
}

bool IsAllDigits(std::string_view s) {
  if (s.empty()) {
    return false;
  }
  for (unsigned char c : s) {
    if (!std::isdigit(c)) {
      return false;
    }
  }
  return true;
}

int ComparePrereleaseId(std::string_view a, std::string_view b) {
  const bool a_num = IsAllDigits(a);
  const bool b_num = IsAllDigits(b);
  if (a_num && b_num) {
    int64_t av = 0;
    int64_t bv = 0;
    if (absl::SimpleAtoi(a, &av) && absl::SimpleAtoi(b, &bv)) {
      if (av < bv)
        return -1;
      if (av > bv)
        return 1;
      return 0;
    }
  }
  if (a_num != b_num) {
    // SemVer 2.0: numeric identifiers always have lower precedence than
    // non-numeric identifiers.
    return a_num ? -1 : 1;
  }
  const int cmp = absl::AsciiStrToLower(a).compare(absl::AsciiStrToLower(b));
  if (cmp < 0)
    return -1;
  if (cmp > 0)
    return 1;
  return 0;
}

int ScoreAssetForPlatform(std::string_view name_lower,
                          std::string_view platform) {
  if (platform == "macos") {
    if (absl::EndsWith(name_lower, ".dmg"))
      return 100;
    if (absl::StrContains(name_lower, "macos") &&
        absl::EndsWith(name_lower, ".zip")) {
      return 80;
    }
    if (absl::StrContains(name_lower, "darwin") &&
        absl::EndsWith(name_lower, ".tar.gz")) {
      return 60;
    }
  } else if (platform == "windows") {
    if (absl::StrContains(name_lower, "win") &&
        absl::EndsWith(name_lower, ".exe")) {
      return 100;
    }
    if (absl::EndsWith(name_lower, ".exe"))
      return 90;
    if (absl::StrContains(name_lower, "win") &&
        absl::EndsWith(name_lower, ".zip")) {
      return 80;
    }
  } else if (platform == "linux") {
    if (absl::EndsWith(name_lower, ".appimage"))
      return 100;
    if (absl::EndsWith(name_lower, ".deb"))
      return 90;
    if (absl::StrContains(name_lower, "linux") &&
        absl::EndsWith(name_lower, ".tar.gz")) {
      return 80;
    }
  }
  return 0;
}

#if defined(YAZE_WITH_JSON)
RemoteReleaseInfo ParseSingleReleaseObject(const nlohmann::json& obj,
                                           std::string_view current_version,
                                           std::string_view platform) {
  RemoteReleaseInfo info;
  info.tag_name = obj.value("tag_name", std::string{});
  info.version = NormalizeVersionString(info.tag_name);
  info.title = obj.value("name", std::string{});
  if (info.title.empty()) {
    info.title = info.tag_name;
  }
  info.release_notes = obj.value("body", std::string{});
  info.html_url = obj.value("html_url", std::string{});
  info.published_at = obj.value("published_at", std::string{});
  info.is_prerelease = obj.value("prerelease", false);

  if (obj.contains("assets") && obj["assets"].is_array()) {
    int best_score = 0;
    for (const auto& asset : obj["assets"]) {
      if (!asset.is_object())
        continue;
      const std::string name = asset.value("name", std::string{});
      const std::string url =
          asset.value("browser_download_url", std::string{});
      if (name.empty() || url.empty())
        continue;
      const int score =
          ScoreAssetForPlatform(absl::AsciiStrToLower(name), platform);
      if (score > best_score) {
        best_score = score;
        info.platform_asset_name = name;
        info.platform_asset_url = url;
      }
    }
  }

  info.update_available =
      !info.version.empty() &&
      CompareReleaseVersions(current_version, info.version) < 0;
  return info;
}
#endif

}  // namespace

int CompareReleaseVersions(std::string_view lhs, std::string_view rhs) {
  const ParsedSemVer a = ParseSemVer(lhs);
  const ParsedSemVer b = ParseSemVer(rhs);
  if (!a.valid && !b.valid) {
    return 0;
  }
  if (!a.valid)
    return -1;
  if (!b.valid)
    return 1;

  if (a.major != b.major)
    return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor)
    return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch)
    return a.patch < b.patch ? -1 : 1;

  const bool a_pre = !a.prerelease.empty();
  const bool b_pre = !b.prerelease.empty();
  if (!a_pre && !b_pre)
    return 0;
  if (a_pre && !b_pre)
    return -1;  // Prerelease < stable
  if (!a_pre && b_pre)
    return 1;

  const size_t n = std::min(a.prerelease.size(), b.prerelease.size());
  for (size_t i = 0; i < n; ++i) {
    const int cmp = ComparePrereleaseId(a.prerelease[i], b.prerelease[i]);
    if (cmp != 0)
      return cmp;
  }
  if (a.prerelease.size() != b.prerelease.size()) {
    return a.prerelease.size() < b.prerelease.size() ? -1 : 1;
  }
  return 0;
}

std::string CurrentReleasePlatform() {
#if defined(__APPLE__)
  return "macos";
#elif defined(_WIN32)
  return "windows";
#else
  return "linux";
#endif
}

absl::StatusOr<RemoteReleaseInfo> ParseGitHubReleasesJson(
    std::string_view json_body, std::string_view current_version,
    bool include_prereleases, std::string_view platform_override) {
#if !defined(YAZE_WITH_JSON)
  (void)json_body;
  (void)current_version;
  (void)include_prereleases;
  (void)platform_override;
  return absl::UnimplementedError("JSON support is not enabled in this build.");
#else
  nlohmann::json parsed;
  try {
    parsed = nlohmann::json::parse(json_body.begin(), json_body.end());
  } catch (const std::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrCat("Failed to parse GitHub Releases JSON: ", e.what()));
  }

  const std::string platform = platform_override.empty()
                                   ? CurrentReleasePlatform()
                                   : std::string(platform_override);

  if (parsed.is_object()) {
    if (parsed.value("draft", false)) {
      return absl::NotFoundError("No published release found.");
    }
    if (!include_prereleases && parsed.value("prerelease", false)) {
      return absl::NotFoundError("No stable release found.");
    }
    return ParseSingleReleaseObject(parsed, current_version, platform);
  }

  if (!parsed.is_array()) {
    return absl::InvalidArgumentError(
        "Unexpected GitHub Releases response shape.");
  }

  bool found = false;
  RemoteReleaseInfo best;
  for (const auto& entry : parsed) {
    if (!entry.is_object())
      continue;
    if (entry.value("draft", false))
      continue;
    const bool is_pre = entry.value("prerelease", false);
    if (is_pre && !include_prereleases)
      continue;

    RemoteReleaseInfo candidate =
        ParseSingleReleaseObject(entry, current_version, platform);
    if (candidate.version.empty())
      continue;
    if (!found || CompareReleaseVersions(best.version, candidate.version) < 0) {
      best = std::move(candidate);
      found = true;
    }
  }

  if (!found) {
    return absl::NotFoundError("No matching GitHub release found.");
  }
  return best;
#endif
}

absl::StatusOr<RemoteReleaseInfo> CheckRemoteRelease(
    std::string_view current_version, bool include_prereleases,
    std::string_view repo_slug, std::string_view api_base) {
  auto client = CreateHttpClient();
  if (!client) {
    return absl::UnavailableError("HTTP client unavailable in this build.");
  }
  client->SetTimeout(12);

  std::string base(api_base);
  while (!base.empty() && base.back() == '/') {
    base.pop_back();
  }
  const std::string url =
      include_prereleases
          ? absl::StrFormat("%s/repos/%s/releases?per_page=15", base, repo_slug)
          : absl::StrFormat("%s/repos/%s/releases/latest", base, repo_slug);

  Headers headers;
  headers["Accept"] = "application/vnd.github+json";
  headers["User-Agent"] = "yaze-update-checker";

  auto resp_or = client->Get(url, headers);
  if (!resp_or.ok()) {
    return resp_or.status();
  }
  if (!resp_or->IsSuccess()) {
    return absl::UnavailableError(absl::StrFormat(
        "GitHub Releases API returned HTTP %d.", resp_or->status_code));
  }
  return ParseGitHubReleasesJson(resp_or->body, current_version,
                                 include_prereleases);
}

}  // namespace yaze::net
