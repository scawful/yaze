#include "core/local_update_channel.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "core/source_artifact_publisher.h"
#include "util/platform_paths.h"

namespace yaze::core {

namespace {

std::filesystem::path ResolveHomeDir() {
  const char* home = std::getenv("HOME");
#ifdef _WIN32
  if (home == nullptr || *home == '\0') {
    home = std::getenv("USERPROFILE");
  }
#endif
  if (home == nullptr || *home == '\0') {
    return {};
  }
  return std::filesystem::path(home);
}

bool IsEnvTruthy(const char* value) {
  if (value == nullptr) {
    return false;
  }
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(value));
  return lower == "1" || lower == "true" || lower == "yes" || lower == "on";
}

bool IsChannelDirDisabled(const char* value) {
  if (value == nullptr) {
    return false;
  }
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(value));
  return lower == "none" || lower == "off" || lower == "disabled";
}

bool IsLocalUpdateExplicitlyDisabled() {
  return IsEnvTruthy(std::getenv("YAZE_DISABLE_LOCAL_UPDATE")) ||
         IsChannelDirDisabled(std::getenv("YAZE_UPDATE_CHANNEL_DIR"));
}

std::filesystem::path NormalizeComparisonPath(
    const std::filesystem::path& path) {
  if (path.empty()) {
    return {};
  }
  std::error_code ec;
  const auto canonical = std::filesystem::weakly_canonical(path, ec);
  if (!ec && !canonical.empty()) {
    return canonical.lexically_normal();
  }
  return path.lexically_normal();
}

bool IsPathWithinRoot(const std::filesystem::path& path,
                      const std::filesystem::path& root) {
  if (path.empty() || root.empty()) {
    return false;
  }
  auto p_it = path.begin();
  auto r_it = root.begin();
  while (r_it != root.end() && r_it->empty()) {
    ++r_it;
  }
  if (r_it == root.end()) {
    return false;
  }
  for (; r_it != root.end(); ++r_it) {
    if (r_it->empty()) {
      continue;
    }
    while (p_it != path.end() && p_it->empty()) {
      ++p_it;
    }
    if (p_it == path.end() || *p_it != *r_it) {
      return false;
    }
    ++p_it;
  }
  return true;
}

bool IsHexDigest64(std::string_view s) {
  if (s.size() != 64) {
    return false;
  }
  for (unsigned char ch : s) {
    if (!std::isxdigit(ch)) {
      return false;
    }
  }
  return true;
}

std::string ReadStagedLabel(const std::filesystem::path& build_info_path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(build_info_path, ec) || ec) {
    return "";
  }
  std::ifstream in(build_info_path, std::ios::binary);
  if (!in) {
    return "";
  }
  std::string line;
  std::string first_non_empty;
  while (std::getline(in, line)) {
    const std::string trimmed(absl::StripAsciiWhitespace(line));
    if (trimmed.empty()) {
      continue;
    }
    if (first_non_empty.empty()) {
      first_non_empty = trimmed;
    }
    if (absl::StartsWithIgnoreCase(trimmed, "commit=") ||
        absl::StartsWithIgnoreCase(trimmed, "git_sha=") ||
        absl::StartsWithIgnoreCase(trimmed, "sha=")) {
      const auto eq = trimmed.find('=');
      if (eq != std::string::npos) {
        return std::string(absl::StripAsciiWhitespace(
            std::string_view(trimmed).substr(eq + 1)));
      }
    }
  }
  return first_non_empty;
}

}  // namespace

bool IsExecutableManagedByQualifiedChannel(
    const std::filesystem::path& exe_path,
    const std::filesystem::path& home_dir) {
  const auto norm_exe = NormalizeComparisonPath(exe_path);
  if (norm_exe.empty()) {
    return false;
  }
  if (IsPathWithinRoot(norm_exe,
                       NormalizeComparisonPath("/Applications/yaze.app"))) {
    return true;
  }
  const auto resolved_home = home_dir.empty() ? ResolveHomeDir() : home_dir;
  if (resolved_home.empty()) {
    return false;
  }
  const auto qualified_root =
      NormalizeComparisonPath(resolved_home / ".yaze" / "qualified");
  return IsPathWithinRoot(norm_exe, qualified_root);
}

bool IsLocalUpdateChannelEnabledForCurrentProcess() {
#ifdef YAZE_LOCAL_UPDATE_CHANNEL_ENABLED
  constexpr bool kCompiledIn = true;
#else
  // Built without YAZE_ENABLE_LOCAL_UPDATE_CHANNEL (release packages).
  constexpr bool kCompiledIn = false;
#endif
  if (!kCompiledIn || IsLocalUpdateExplicitlyDisabled()) {
    return false;
  }
  if (const char* override_dir = std::getenv("YAZE_UPDATE_CHANNEL_DIR");
      override_dir != nullptr &&
      !absl::StripAsciiWhitespace(override_dir).empty()) {
    return true;
  }
  const auto exe_or = util::PlatformPaths::GetExecutablePath();
  return exe_or.ok() && IsExecutableManagedByQualifiedChannel(*exe_or);
}

std::filesystem::path DefaultLocalUpdateChannelDir() {
  if (IsLocalUpdateExplicitlyDisabled()) {
    return {};
  }
  if (const char* override_dir = std::getenv("YAZE_UPDATE_CHANNEL_DIR");
      override_dir != nullptr) {
    const auto trimmed = absl::StripAsciiWhitespace(override_dir);
    if (!trimmed.empty()) {
      return std::filesystem::path(trimmed);
    }
  }
  const auto home = ResolveHomeDir();
  if (home.empty()) {
    return {};
  }
  return home / ".yaze" / "qualified" / "latest";
}

std::filesystem::path DefaultLocalUpdaterScriptPath(
    const std::filesystem::path& channel_dir) {
  std::error_code ec;
  if (const char* env_script = std::getenv("YAZE_UPDATE_SCRIPT");
      env_script != nullptr && *env_script != '\0') {
    const std::filesystem::path env_path(env_script);
    if (std::filesystem::is_regular_file(env_path, ec) && !ec) {
      return env_path;
    }
  }
  if (const auto home = ResolveHomeDir(); !home.empty()) {
    const std::filesystem::path yaze_bin =
        home / ".yaze" / "bin" / "yaze-update";
    if (std::filesystem::is_regular_file(yaze_bin, ec) && !ec) {
      return yaze_bin;
    }
    const std::filesystem::path local_bin =
        home / ".local" / "bin" / "yaze-update";
    if (std::filesystem::is_regular_file(local_bin, ec) && !ec) {
      return local_bin;
    }
  }
  if (!channel_dir.empty()) {
    const std::filesystem::path bundled = channel_dir / "yaze-update";
    if (std::filesystem::is_regular_file(bundled, ec) && !ec) {
      return bundled;
    }
  }
  return {};
}

absl::StatusOr<std::string> GetRunningExecutableSha256() {
  // The executable identity belongs to this running process. The staged
  // channel can advance between polls, so only cache the running digest.
  static std::mutex mutex;
  static std::string running_digest;
  const std::lock_guard lock(mutex);
  if (!running_digest.empty())
    return running_digest;

  auto exe_or = util::PlatformPaths::GetExecutablePath();
  if (!exe_or.ok()) {
    return exe_or.status();
  }
  auto digest = ComputeSourceArtifactFileSha256(*exe_or);
  if (digest.ok())
    running_digest = *digest;
  return digest;
}

absl::StatusOr<LocalUpdateStatus> CheckLocalUpdateChannel(
    const std::filesystem::path& channel_dir,
    std::string_view running_sha256_override,
    const std::filesystem::path& updater_script_override) {
  namespace fs = std::filesystem;
  if (channel_dir.empty() && running_sha256_override.empty() &&
      !IsLocalUpdateChannelEnabledForCurrentProcess()) {
    return absl::FailedPreconditionError(
        "Local update channel disabled for non-qualified build");
  }
  const fs::path resolved_dir =
      channel_dir.empty() ? DefaultLocalUpdateChannelDir() : channel_dir;
  if (resolved_dir.empty()) {
    return absl::NotFoundError("Local update channel directory is unset");
  }
  std::error_code ec;
  if (!fs::exists(resolved_dir, ec) || ec) {
    return absl::NotFoundError(absl::StrFormat(
        "Update channel does not exist: %s", resolved_dir.string()));
  }
  const fs::path sha_file = resolved_dir / "yaze.sha256";
  if (!fs::is_regular_file(sha_file, ec) || ec) {
    return absl::NotFoundError(
        absl::StrFormat("Missing staged digest: %s", sha_file.string()));
  }
  std::ifstream in(sha_file, std::ios::binary);
  if (!in) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot read staged digest: %s", sha_file.string()));
  }
  std::string content;
  std::getline(in, content);
  std::istringstream iss(content);
  std::string token;
  iss >> token;
  absl::AsciiStrToLower(&token);
  if (!IsHexDigest64(token)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Malformed staged digest in %s", sha_file.string()));
  }

  const fs::path app_bundle = resolved_dir / "yaze.app";
  const fs::path app_binary = app_bundle / "Contents" / "MacOS" / "yaze";
  if (!fs::exists(app_binary, ec) || ec) {
    return absl::NotFoundError(
        absl::StrFormat("Staged app binary missing: %s", app_binary.string()));
  }

  std::string running_sha;
  if (!running_sha256_override.empty()) {
    running_sha = absl::AsciiStrToLower(running_sha256_override);
    if (!IsHexDigest64(running_sha)) {
      return absl::InvalidArgumentError(
          "running_sha256_override must be 64 hex characters");
    }
  } else {
    auto running_or = GetRunningExecutableSha256();
    if (!running_or.ok()) {
      return running_or.status();
    }
    running_sha = absl::AsciiStrToLower(*running_or);
  }

  LocalUpdateStatus out;
  out.channel_dir = resolved_dir;
  out.app_path = app_bundle;
  out.staged_sha256 = token;
  out.running_sha256 = running_sha;
  out.staged_label = ReadStagedLabel(resolved_dir / "BUILD_INFO.txt");
  out.updater_script_path = !updater_script_override.empty()
                                ? updater_script_override
                                : DefaultLocalUpdaterScriptPath(resolved_dir);
  out.update_available = (out.staged_sha256 != out.running_sha256);
  return out;
}

}  // namespace yaze::core
