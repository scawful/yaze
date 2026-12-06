#include "core/local_update_channel.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "core/source_artifact_publisher.h"
#include "util/build_identity.h"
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

std::filesystem::path StripTrailingSeparator(std::filesystem::path path) {
  path = path.lexically_normal();
  while (path.filename().empty() && path.has_parent_path() &&
         path != path.root_path()) {
    path = path.parent_path();
  }
  return path;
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

struct ParsedChannelBuildInfo {
  bool exists = false;
  std::string staged_label;
  std::string describe;
  std::string version;
  std::string channel;
  int build_number = 0;
  std::string binary_sha256;
};

ParsedChannelBuildInfo ReadChannelBuildInfo(
    const std::filesystem::path& build_info_path) {
  ParsedChannelBuildInfo out;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(build_info_path, ec) || ec) {
    return out;
  }
  std::ifstream in(build_info_path, std::ios::binary);
  if (!in) {
    return out;
  }
  out.exists = true;
  std::string line;
  std::string first_non_empty;
  while (std::getline(in, line)) {
    const std::string trimmed(absl::StripAsciiWhitespace(line));
    if (trimmed.empty() || trimmed[0] == '#') {
      continue;
    }
    if (first_non_empty.empty()) {
      first_non_empty = trimmed;
    }
    const auto eq = trimmed.find('=');
    if (eq == std::string::npos || eq == 0) {
      continue;
    }
    const std::string key = absl::AsciiStrToLower(
        absl::StripAsciiWhitespace(std::string_view(trimmed).substr(0, eq)));
    const std::string val(
        absl::StripAsciiWhitespace(std::string_view(trimmed).substr(eq + 1)));
    if (val.empty()) {
      continue;
    }
    if ((key == "commit" || key == "git_sha" || key == "sha") &&
        out.staged_label.empty()) {
      out.staged_label = val;
    } else if (key == "describe") {
      out.describe = val;
    } else if (key == "version") {
      out.version = val;
    } else if (key == "channel" || key == "build_channel") {
      out.channel = val;
    } else if (key == "build_number") {
      int parsed = 0;
      if (absl::SimpleAtoi(val, &parsed) && parsed >= 0) {
        out.build_number = parsed;
      }
    } else if (key == "binary_sha256") {
      out.binary_sha256 = absl::AsciiStrToLower(val);
    }
  }
  if (out.staged_label.empty()) {
    out.staged_label = !out.describe.empty() ? out.describe : first_non_empty;
  }
  return out;
}

std::string NormalizeTextFileContents(std::string raw) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '\r') {
      if (i + 1 < raw.size() && raw[i + 1] == '\n') {
        continue;
      }
      out.push_back('\n');
    } else {
      out.push_back(raw[i]);
    }
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) {
    out.pop_back();
  }
  return out;
}

std::string ReadChangesSummary(const std::filesystem::path& channel_dir,
                               const std::filesystem::path& app_bundle) {
  namespace fs = std::filesystem;
  constexpr size_t kMaxChangesBytes = 65536;
  std::error_code ec;
  const fs::path candidates[] = {
      channel_dir / "CHANGES.txt",
      app_bundle / "Contents" / "Resources" / "CHANGES.txt",
  };
  for (const fs::path& candidate : candidates) {
    if (!fs::is_regular_file(candidate, ec) || ec) {
      continue;
    }
    std::ifstream in(candidate, std::ios::binary);
    if (!in) {
      continue;
    }
    std::string raw(kMaxChangesBytes + 1, '\0');
    in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    const auto read_count = static_cast<size_t>(in.gcount());
    const bool truncated = read_count > kMaxChangesBytes;
    raw.resize(std::min(read_count, kMaxChangesBytes));
    std::string normalized = NormalizeTextFileContents(std::move(raw));
    if (normalized.empty()) {
      continue;
    }
    if (truncated) {
      normalized += "\n\n... (truncated at 64 KiB)";
    }
    return normalized;
  }
  return "";
}

std::filesystem::path ResolveReleaseExecutable(
    const std::filesystem::path& release_dir) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path app_binary =
      release_dir / "yaze.app" / "Contents" / "MacOS" / "yaze";
  if (fs::exists(app_binary, ec) && !ec) {
    return app_binary;
  }
#if !defined(__APPLE__)
  const fs::path flat_binary = release_dir / "yaze";
  if (fs::exists(flat_binary, ec) && !ec) {
    return flat_binary;
  }
#endif
  return {};
}

std::filesystem::path InferChannelRootFromDir(
    const std::filesystem::path& release_or_current_dir) {
  const auto clean = StripTrailingSeparator(release_or_current_dir);
  if (clean.empty()) {
    return {};
  }
  if (clean.filename() == "current") {
    return clean.parent_path();
  }
  if (clean.parent_path().filename() == "releases") {
    return clean.parent_path().parent_path();
  }
  return {};
}

absl::Status AtomicReplaceSymlink(const std::filesystem::path& link_path,
                                  const std::filesystem::path& target) {
#ifdef _WIN32
  (void)link_path;
  (void)target;
  return absl::UnimplementedError(
      "Atomic symlink swap is not supported on Windows");
#else
  namespace fs = std::filesystem;
  static std::atomic<uint64_t> counter{0};
  const fs::path parent = link_path.parent_path();
  if (parent.empty()) {
    return absl::InvalidArgumentError("Symlink path must have a parent dir");
  }
  const std::string tmp_name =
      absl::StrFormat(".rollback-%ld-%llu", static_cast<long>(getpid()),
                      static_cast<unsigned long long>(
                          counter.fetch_add(1, std::memory_order_relaxed)));
  const fs::path tmp_link = parent / tmp_name;

  std::error_code ec;
  fs::remove(tmp_link, ec);
  if (::symlink(target.c_str(), tmp_link.c_str()) != 0) {
    return absl::InternalError(absl::StrFormat(
        "Failed to stage symlink %s -> %s: %s", tmp_link.string(),
        target.string(), std::strerror(errno)));
  }
  if (std::rename(tmp_link.c_str(), link_path.c_str()) != 0) {
    const int err = errno;
    fs::remove(tmp_link, ec);
    return absl::InternalError(absl::StrFormat(
        "Failed to swap symlink %s -> %s: %s", link_path.string(),
        target.string(), std::strerror(err)));
  }
  return absl::OkStatus();
#endif
}

std::filesystem::path ResolveSymlinkTarget(
    const std::filesystem::path& link_path) {
  std::error_code ec;
  std::filesystem::path target = std::filesystem::read_symlink(link_path, ec);
  if (ec || target.empty()) {
    return {};
  }
  if (target.is_relative()) {
    return (link_path.parent_path() / target).lexically_normal();
  }
  return target.lexically_normal();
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

std::filesystem::path ResolveLocalChannelRoot(
    std::string_view channel,
    const std::filesystem::path& channel_root_override) {
  std::filesystem::path base_root = channel_root_override;
  if (base_root.empty()) {
    if (const char* env_root = std::getenv("YAZE_CHANNEL_ROOT");
        env_root != nullptr && !absl::StripAsciiWhitespace(env_root).empty()) {
      base_root = std::filesystem::path(absl::StripAsciiWhitespace(env_root));
    } else {
      const auto home = ResolveHomeDir();
      if (home.empty()) {
        return {};
      }
      base_root = home / ".local" / "yaze";
    }
  }

  std::string resolved_channel(absl::StripAsciiWhitespace(channel));
  if (resolved_channel.empty()) {
    resolved_channel = util::ResolveBuildIdentity().channel;
  }
  if (resolved_channel.empty()) {
    resolved_channel = "dev";
  }
  return base_root / resolved_channel;
}

std::filesystem::path ResolveActiveLocalUpdateChannelDir() {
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
  const auto exe_or = util::PlatformPaths::GetExecutablePath();
  if (exe_or.ok() && IsExecutableManagedByQualifiedChannel(*exe_or)) {
    return DefaultLocalUpdateChannelDir();
  }
  const auto channel_root = ResolveLocalChannelRoot();
  if (channel_root.empty()) {
    return {};
  }
  return channel_root / "current";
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
  const fs::path resolved_dir = StripTrailingSeparator(
      channel_dir.empty() ? DefaultLocalUpdateChannelDir() : channel_dir);
  if (resolved_dir.empty()) {
    return absl::NotFoundError("Local update channel directory is unset");
  }
  std::error_code ec;
  if (!fs::exists(resolved_dir, ec) || ec) {
    return absl::NotFoundError(absl::StrFormat(
        "Update channel does not exist: %s", resolved_dir.string()));
  }

  const fs::path build_info_path = resolved_dir / "BUILD_INFO.txt";
  const ParsedChannelBuildInfo build_info =
      ReadChannelBuildInfo(build_info_path);

  const fs::path app_bundle = resolved_dir / "yaze.app";
  const fs::path app_binary = ResolveReleaseExecutable(resolved_dir);

  std::string staged_sha;
  const fs::path sha_file = resolved_dir / "yaze.sha256";
  if (fs::is_regular_file(sha_file, ec) && !ec) {
    std::ifstream in(sha_file, std::ios::binary);
    if (!in) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot read staged digest: %s", sha_file.string()));
    }
    std::string content;
    std::getline(in, content);
    std::istringstream iss(content);
    iss >> staged_sha;
    absl::AsciiStrToLower(&staged_sha);
    if (!IsHexDigest64(staged_sha)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Malformed staged digest in %s", sha_file.string()));
    }
  } else if (!build_info.binary_sha256.empty()) {
    if (!IsHexDigest64(build_info.binary_sha256)) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Malformed binary_sha256 in %s", build_info_path.string()));
    }
    staged_sha = build_info.binary_sha256;
  } else if (build_info.exists && !app_binary.empty()) {
    auto computed_or = ComputeSourceArtifactFileSha256(app_binary);
    if (!computed_or.ok()) {
      return computed_or.status();
    }
    staged_sha = absl::AsciiStrToLower(*computed_or);
  } else {
    return absl::NotFoundError(
        absl::StrFormat("Missing staged digest: %s", sha_file.string()));
  }

  if (app_binary.empty()) {
    const fs::path expected_binary = app_bundle / "Contents" / "MacOS" / "yaze";
    return absl::NotFoundError(absl::StrFormat("Staged app binary missing: %s",
                                               expected_binary.string()));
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
  out.app_path = fs::exists(app_bundle, ec) ? app_bundle : app_binary;
  out.staged_sha256 = staged_sha;
  out.running_sha256 = running_sha;
  out.staged_label = build_info.staged_label;
  out.version = build_info.version;
  out.channel = build_info.channel;
  out.build_number = build_info.build_number;
  out.changes_summary = ReadChangesSummary(resolved_dir, app_bundle);
  out.updater_script_path = !updater_script_override.empty()
                                ? updater_script_override
                                : DefaultLocalUpdaterScriptPath(resolved_dir);
  out.update_available = (out.staged_sha256 != out.running_sha256);

  const fs::path channel_root = InferChannelRootFromDir(resolved_dir);
  if (!channel_root.empty()) {
    if (out.channel.empty()) {
      out.channel = channel_root.filename().string();
    }
    const fs::path prev_link = channel_root / "previous";
    std::error_code prev_ec;
    if (fs::exists(prev_link, prev_ec) && !prev_ec) {
      const bool same_release =
          fs::equivalent(prev_link, resolved_dir, prev_ec) && !prev_ec;
      if (!same_release && !ResolveReleaseExecutable(prev_link).empty()) {
        out.has_previous_release = true;
        const fs::path canonical_prev =
            fs::weakly_canonical(prev_link, prev_ec);
        out.previous_release_path =
            (!prev_ec && !canonical_prev.empty()) ? canonical_prev : prev_link;
        const ParsedChannelBuildInfo prev_info =
            ReadChannelBuildInfo(prev_link / "BUILD_INFO.txt");
        out.previous_build_number = prev_info.build_number;
        if (!prev_info.describe.empty()) {
          out.previous_label = prev_info.describe;
        } else if (!prev_info.staged_label.empty()) {
          out.previous_label = prev_info.staged_label;
        } else {
          out.previous_label = out.previous_release_path.filename().string();
        }
      }
    }
  }
  return out;
}

absl::StatusOr<LocalUpdateStatus> RollbackLocalUpdateChannel(
    const std::filesystem::path& channel_or_dir,
    std::string_view running_sha256_override,
    const std::filesystem::path& updater_script_override) {
  namespace fs = std::filesystem;
  std::error_code ec;

  fs::path resolved_input = StripTrailingSeparator(channel_or_dir);
  if (resolved_input.empty()) {
    resolved_input = ResolveActiveLocalUpdateChannelDir();
  }
  if (resolved_input.empty()) {
    return absl::FailedPreconditionError(
        "Local update channel directory is unset");
  }

  // Allow passing a bare channel name ("dev", "daily", "release") when it does
  // not refer to an existing relative directory.
  if (!resolved_input.is_absolute() && !fs::exists(resolved_input, ec) &&
      resolved_input.parent_path().empty()) {
    resolved_input = ResolveLocalChannelRoot(resolved_input.string());
  }

  fs::path channel_root = InferChannelRootFromDir(resolved_input);
  if (channel_root.empty()) {
    channel_root = resolved_input;
  }

  const fs::path current_link = channel_root / "current";
  const fs::path previous_link = channel_root / "previous";

  if (!fs::exists(previous_link, ec) || ec) {
    return absl::NotFoundError(absl::StrFormat(
        "No previous release available in %s", channel_root.string()));
  }
  if (!fs::is_symlink(previous_link, ec) || ec) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Previous release pointer is not a symlink: %s",
                        previous_link.string()));
  }

  const fs::path prev_raw_target = fs::read_symlink(previous_link, ec);
  if (ec || prev_raw_target.empty()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot read previous release symlink: %s", previous_link.string()));
  }
  const fs::path prev_resolved_target = ResolveSymlinkTarget(previous_link);
  if (prev_resolved_target.empty() || !fs::exists(prev_resolved_target, ec) ||
      ec || ResolveReleaseExecutable(prev_resolved_target).empty()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Previous release is incomplete or missing executable: %s",
        prev_resolved_target.string()));
  }

  if (fs::exists(current_link, ec) && !ec) {
    if (!fs::is_symlink(current_link, ec) || ec) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Refusing to replace non-symlink current path: %s",
                          current_link.string()));
    }
    std::error_code eq_ec;
    if (fs::equivalent(current_link, previous_link, eq_ec) && !eq_ec) {
      return absl::FailedPreconditionError(
          "Current release already points to previous release");
    }
  }

  std::error_code cur_ec;
  const bool had_current_symlink = fs::is_symlink(current_link, cur_ec);
  const fs::path prev_current_raw_target =
      had_current_symlink ? fs::read_symlink(current_link, cur_ec) : fs::path{};

  absl::Status swap_status =
      AtomicReplaceSymlink(current_link, prev_raw_target);
  if (!swap_status.ok()) {
    return swap_status;
  }

  if (!prev_current_raw_target.empty()) {
    const fs::path resolved_old_current =
        prev_current_raw_target.is_relative()
            ? (channel_root / prev_current_raw_target).lexically_normal()
            : prev_current_raw_target.lexically_normal();
    if (fs::exists(resolved_old_current, ec) && !ec &&
        resolved_old_current != prev_resolved_target) {
      // Best-effort swap of previous -> old current so rollback is reversible.
      (void)AtomicReplaceSymlink(previous_link, prev_current_raw_target);
    }
  }

  return CheckLocalUpdateChannel(current_link, running_sha256_override,
                                 updater_script_override);
}

absl::Status RelaunchLocalUpdateChannelApp(
    const std::filesystem::path& app_path,
    const std::string& project_or_rom_path, int dungeon_room_id,
    const std::string& launcher_script_override) {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  namespace fs = std::filesystem;
  std::error_code ec;
  if (app_path.empty() || !fs::exists(app_path, ec) || ec) {
    return absl::NotFoundError(absl::StrFormat(
        "Target app bundle not found for relaunch: %s", app_path.string()));
  }
  const fs::path canonical_app = fs::weakly_canonical(app_path, ec);
  const std::string resolved_app = (!ec && !canonical_app.empty())
                                       ? canonical_app.string()
                                       : app_path.string();

  std::string launcher = launcher_script_override;
  if (launcher.empty()) {
    if (const char* env_launcher = std::getenv("YAZE_ORACLE_BETA_REFRESH");
        env_launcher != nullptr && *env_launcher != '\0') {
      launcher = env_launcher;
    }
  }

  bool use_launcher = false;
  if (!launcher.empty() && ::access(launcher.c_str(), X_OK) == 0) {
    if (project_or_rom_path.empty()) {
      use_launcher = true;
    } else if (const char* bundle_env = std::getenv("ORACLE_BUNDLE");
               bundle_env != nullptr && *bundle_env != '\0') {
      std::error_code eq_ec;
      use_launcher = fs::equivalent(fs::path(project_or_rom_path),
                                    fs::path(bundle_env), eq_ec) &&
                     !eq_ec;
    }
  }

  const pid_t parent_pid = ::getpid();
  const std::string room_arg =
      dungeon_room_id >= 0 ? absl::StrFormat("--room=%d", dungeon_room_id) : "";

  std::filesystem::path log_dir;
  if (const auto home = ResolveHomeDir(); !home.empty()) {
    log_dir = home / ".yaze" / "logs";
    fs::create_directories(log_dir, ec);
  }
  const std::string log_str =
      log_dir.empty() ? "/dev/null" : (log_dir / "yaze-update.log").string();

  const pid_t child = ::fork();
  if (child < 0) {
    return absl::InternalError("Failed to spawn relaunch helper process");
  }
  if (child == 0) {
    ::setsid();
    const int dev_null = ::open("/dev/null", O_RDONLY);
    if (dev_null >= 0) {
      ::dup2(dev_null, STDIN_FILENO);
      if (dev_null > STDERR_FILENO) {
        ::close(dev_null);
      }
    }
    const int log_fd =
        ::open(log_str.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (log_fd >= 0) {
      ::dup2(log_fd, STDOUT_FILENO);
      ::dup2(log_fd, STDERR_FILENO);
      if (log_fd > STDERR_FILENO) {
        ::close(log_fd);
      }
    }

    for (int i = 0; i < 300; ++i) {
      if (::kill(parent_pid, 0) != 0) {
        break;
      }
      ::usleep(100000);
    }

    if (use_launcher) {
      if (!room_arg.empty()) {
        ::execl(launcher.c_str(), launcher.c_str(), room_arg.c_str(),
                static_cast<char*>(nullptr));
      } else {
        ::execl(launcher.c_str(), launcher.c_str(),
                static_cast<char*>(nullptr));
      }
    } else if (!project_or_rom_path.empty()) {
      const std::string rom_arg =
          absl::StrCat("--rom_file=", project_or_rom_path);
      if (!room_arg.empty()) {
        ::execl("/usr/bin/open", "/usr/bin/open", "-n", "-a",
                resolved_app.c_str(), "--args", rom_arg.c_str(),
                "--editor=Dungeon", room_arg.c_str(), "--asset_mode=lazy",
                static_cast<char*>(nullptr));
      } else {
        ::execl("/usr/bin/open", "/usr/bin/open", "-n", "-a",
                resolved_app.c_str(), "--args", rom_arg.c_str(),
                static_cast<char*>(nullptr));
      }
    } else {
      ::execl("/usr/bin/open", "/usr/bin/open", "-n", "-a",
              resolved_app.c_str(), static_cast<char*>(nullptr));
    }
    ::_exit(127);
  }
  return absl::OkStatus();
#else
  (void)app_path;
  (void)project_or_rom_path;
  (void)dungeon_room_id;
  (void)launcher_script_override;
  return absl::UnimplementedError(
      "Channel relaunch is only supported on macOS");
#endif
}

}  // namespace yaze::core
