#ifndef YAZE_UTIL_BUILD_IDENTITY_H_
#define YAZE_UTIL_BUILD_IDENTITY_H_

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(__has_include)
#if __has_include("yaze_config.h")
#include "yaze_config.h"
#endif
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#ifndef YAZE_VERSION_STRING
#define YAZE_VERSION_STRING "0.8.0"
#endif

#ifndef YAZE_GIT_SHA
#define YAZE_GIT_SHA "unknown"
#endif

#ifndef YAZE_BUILD_CHANNEL
#define YAZE_BUILD_CHANNEL "dev"
#endif

#ifndef YAZE_BUILD_TIMESTAMP
#define YAZE_BUILD_TIMESTAMP "unknown"
#endif

namespace yaze::util {

struct BuildIdentity {
  std::string version;
  std::string git_sha;
  std::string channel;
  std::string built_at;
  std::string branch;
  std::string dirty;
  std::string build_preset;
  std::string build_info_path;

  std::string VersionWithSha() const {
    const std::string ver = version.empty() ? "0.8.0" : version;
    const std::string sha = git_sha.empty() ? "unknown" : git_sha;
    return ver + "+g" + sha;
  }

  std::string FormatSummary() const {
    const std::string ch = channel.empty() ? "dev" : channel;
    const std::string built = built_at.empty() ? "unknown" : built_at;
    return VersionWithSha() + " \xC2\xB7 " + ch + " \xC2\xB7 " + built;
  }

  std::string FormatChip() const {
    const std::string ch = channel.empty() ? "dev" : channel;
    return VersionWithSha() + " \xC2\xB7 " + ch;
  }
};

struct BuildIdentityOptions {
  std::optional<std::filesystem::path> executable_path;
  std::optional<std::filesystem::path> build_info_path;
  std::optional<std::filesystem::path> changes_path;
  std::optional<std::string> env_channel;
};

struct BuildChangelog {
  bool found = false;
  std::string source_path;
  std::string text;
};

namespace detail {

inline std::string TrimBuildToken(std::string_view input) {
  size_t start = 0;
  while (start < input.size() &&
         (input[start] == ' ' || input[start] == '\t' || input[start] == '\r' ||
          input[start] == '\n')) {
    ++start;
  }
  size_t end = input.size();
  while (end > start && (input[end - 1] == ' ' || input[end - 1] == '\t' ||
                         input[end - 1] == '\r' || input[end - 1] == '\n')) {
    --end;
  }
  return std::string(input.substr(start, end - start));
}

inline std::string ReadEnvVarCopy(const char* name) {
  if (!name) {
    return "";
  }
#ifdef _WIN32
  char* raw = nullptr;
  size_t len = 0;
  if (_dupenv_s(&raw, &len, name) == 0 && raw != nullptr) {
    std::string out(raw);
    std::free(raw);
    return TrimBuildToken(out);
  }
  return "";
#else
  const char* raw = std::getenv(name);
  return raw ? TrimBuildToken(raw) : "";
#endif
}

inline std::filesystem::path DetectExecutablePath() {
  std::error_code ec;
#if defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  if (size > 0) {
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) == 0) {
      std::filesystem::path raw(buffer.c_str());
      auto resolved = std::filesystem::weakly_canonical(raw, ec);
      return ec ? raw : resolved;
    }
  }
#elif defined(_WIN32)
  std::vector<wchar_t> buffer(1024, L'\0');
  for (int attempt = 0; attempt < 4; ++attempt) {
    DWORD written = GetModuleFileNameW(nullptr, buffer.data(),
                                       static_cast<DWORD>(buffer.size()));
    if (written == 0) {
      break;
    }
    if (written < buffer.size()) {
      return std::filesystem::path(std::wstring_view(buffer.data(), written));
    }
    buffer.resize(buffer.size() * 2, L'\0');
  }
#elif defined(__linux__)
  auto target = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec && !target.empty()) {
    return target;
  }
#endif
  return {};
}

inline std::vector<std::filesystem::path> BuildCandidateRootDirs(
    const std::filesystem::path& exe_path) {
  std::vector<std::filesystem::path> dirs;
  auto push_unique = [&dirs](const std::filesystem::path& dir) {
    if (dir.empty()) {
      return;
    }
    if (std::find(dirs.begin(), dirs.end(), dir) == dirs.end()) {
      dirs.push_back(dir);
    }
  };

  if (exe_path.empty()) {
    return dirs;
  }

  std::filesystem::path exe_dir = exe_path.parent_path();
  push_unique(exe_dir);

  // macOS app bundle: .../Foo.app/Contents/MacOS/<bin>
  if (!exe_dir.empty() && exe_dir.filename() == "MacOS") {
    const auto contents_dir = exe_dir.parent_path();
    if (!contents_dir.empty() && contents_dir.filename() == "Contents") {
      push_unique(contents_dir / "Resources");
      const auto app_dir = contents_dir.parent_path();
      if (!app_dir.empty()) {
        push_unique(app_dir.parent_path());
      }
    }
  }

  // Standard installed bin/ or staging parent dir.
  if (!exe_dir.empty()) {
    push_unique(exe_dir.parent_path());
    if (!exe_dir.parent_path().empty()) {
      push_unique(exe_dir.parent_path() / "share" / "yaze");
      push_unique(exe_dir.parent_path() / "share" / "doc" / "yaze");
    }
  }
  return dirs;
}

inline std::filesystem::path FindBuildInfoPath(
    const BuildIdentityOptions& opts, const std::filesystem::path& exe_path) {
  std::error_code ec;
  if (opts.build_info_path.has_value()) {
    if (!opts.build_info_path->empty() &&
        std::filesystem::is_regular_file(*opts.build_info_path, ec)) {
      return *opts.build_info_path;
    }
    return {};
  }

  const std::string env_path = ReadEnvVarCopy("YAZE_BUILD_INFO_FILE");
  if (!env_path.empty()) {
    std::filesystem::path p(env_path);
    if (std::filesystem::is_regular_file(p, ec)) {
      return p;
    }
  }

  for (const auto& dir : BuildCandidateRootDirs(exe_path)) {
    const auto candidate = dir / "BUILD_INFO.txt";
    if (std::filesystem::is_regular_file(candidate, ec)) {
      return candidate;
    }
  }
  return {};
}

struct ParsedBuildInfo {
  std::string channel;
  std::string build_preset;
  std::string short_sha;
  std::string commit;
  std::string branch;
  std::string dirty;
  std::string built_at;
};

inline ParsedBuildInfo ParseBuildInfoFile(const std::filesystem::path& path) {
  ParsedBuildInfo info;
  if (path.empty()) {
    return info;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    return info;
  }
  std::string line;
  while (std::getline(in, line)) {
    const std::string trimmed = TrimBuildToken(line);
    if (trimmed.empty() || trimmed[0] == '#') {
      continue;
    }
    const size_t eq = trimmed.find('=');
    if (eq == std::string::npos || eq == 0) {
      continue;
    }
    const std::string key = TrimBuildToken(trimmed.substr(0, eq));
    const std::string val = TrimBuildToken(trimmed.substr(eq + 1));
    if (val.empty()) {
      continue;
    }
    if (key == "channel" || key == "build_channel") {
      info.channel = val;
    } else if (key == "build_preset") {
      info.build_preset = val;
    } else if (key == "short_sha") {
      info.short_sha = val;
    } else if (key == "commit") {
      info.commit = val;
    } else if (key == "branch") {
      info.branch = val;
    } else if (key == "dirty") {
      info.dirty = val;
    } else if (key == "built_at" || key == "installed_at" ||
               key == "staged_at" || key == "updated_at") {
      if (info.built_at.empty()) {
        info.built_at = val;
      }
    }
  }
  return info;
}

inline std::string NormalizeTextFileContents(std::string raw) {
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

}  // namespace detail

inline BuildIdentity ResolveBuildIdentity(
    const BuildIdentityOptions& options = {}) {
  BuildIdentity id;
  id.version = detail::TrimBuildToken(YAZE_VERSION_STRING);
  if (id.version.empty()) {
    id.version = "0.8.0";
  }

  id.git_sha = detail::TrimBuildToken(YAZE_GIT_SHA);
  if (id.git_sha.empty()) {
    id.git_sha = "unknown";
  }

  const std::string compiled_channel =
      detail::TrimBuildToken(YAZE_BUILD_CHANNEL);
  id.channel = compiled_channel.empty() ? "dev" : compiled_channel;

  id.built_at = detail::TrimBuildToken(YAZE_BUILD_TIMESTAMP);
  if (id.built_at.empty()) {
    id.built_at = "unknown";
  }

  const std::filesystem::path exe_path = options.executable_path.has_value()
                                             ? *options.executable_path
                                             : detail::DetectExecutablePath();

  const std::filesystem::path build_info_path =
      detail::FindBuildInfoPath(options, exe_path);
  if (!build_info_path.empty()) {
    id.build_info_path = build_info_path.string();
    const detail::ParsedBuildInfo parsed =
        detail::ParseBuildInfoFile(build_info_path);
    id.branch = parsed.branch;
    id.dirty = parsed.dirty;
    id.build_preset = parsed.build_preset;

    if (id.git_sha == "unknown") {
      if (!parsed.short_sha.empty()) {
        id.git_sha = parsed.short_sha;
      } else if (!parsed.commit.empty()) {
        id.git_sha =
            parsed.commit.substr(0, std::min<size_t>(9, parsed.commit.size()));
      }
    }
    if (id.built_at == "unknown" && !parsed.built_at.empty()) {
      id.built_at = parsed.built_at;
    }
    if (id.channel == "dev") {
      if (!parsed.channel.empty()) {
        id.channel = parsed.channel;
      } else if (!parsed.build_preset.empty()) {
        id.channel = parsed.build_preset;
      }
    }
  }

  if (options.env_channel.has_value()) {
    const std::string override_channel =
        detail::TrimBuildToken(*options.env_channel);
    if (!override_channel.empty()) {
      id.channel = override_channel;
    }
  } else {
    const std::string env_channel =
        detail::ReadEnvVarCopy("YAZE_BUILD_CHANNEL");
    if (!env_channel.empty()) {
      id.channel = env_channel;
    }
  }

  return id;
}

inline std::string FormatBuildIdentity(
    const BuildIdentityOptions& options = {}) {
  return ResolveBuildIdentity(options).FormatSummary();
}

inline std::string FormatBuildFallbackNotes(const BuildIdentity& id) {
  std::ostringstream oss;
  oss << "yaze " << id.VersionWithSha() << "\n"
      << "Channel: " << (id.channel.empty() ? "dev" : id.channel) << "\n"
      << "Built: " << (id.built_at.empty() ? "unknown" : id.built_at) << "\n\n"
      << "No CHANGES.txt notes file was bundled alongside this executable.\n"
      << "Use the commit SHA above to inspect exact changes in git log.";
  return oss.str();
}

inline BuildChangelog ReadBuildChangelog(
    const BuildIdentityOptions& options = {}) {
  const BuildIdentity id = ResolveBuildIdentity(options);
  const std::filesystem::path exe_path = options.executable_path.has_value()
                                             ? *options.executable_path
                                             : detail::DetectExecutablePath();

  std::vector<std::filesystem::path> candidates;
  auto push_candidate = [&candidates](const std::filesystem::path& p) {
    if (p.empty()) {
      return;
    }
    if (std::find(candidates.begin(), candidates.end(), p) ==
        candidates.end()) {
      candidates.push_back(p);
    }
  };

  if (options.changes_path.has_value()) {
    push_candidate(*options.changes_path);
  } else {
    const std::string env_changes = detail::ReadEnvVarCopy("YAZE_CHANGES_FILE");
    if (!env_changes.empty()) {
      push_candidate(std::filesystem::path(env_changes));
    }
    for (const auto& dir : detail::BuildCandidateRootDirs(exe_path)) {
      push_candidate(dir / "CHANGES.txt");
    }
    if (!id.build_info_path.empty()) {
      const auto info_dir =
          std::filesystem::path(id.build_info_path).parent_path();
      if (!info_dir.empty()) {
        push_candidate(info_dir / "CHANGES.txt");
        push_candidate(info_dir / "yaze.app" / "Contents" / "Resources" /
                       "CHANGES.txt");
        push_candidate(info_dir / "Yaze.app" / "Contents" / "Resources" /
                       "CHANGES.txt");
      }
    }
  }

  constexpr size_t kMaxChangesBytes = 65536;
  std::error_code ec;
  for (const auto& candidate : candidates) {
    if (!std::filesystem::is_regular_file(candidate, ec)) {
      continue;
    }
    std::ifstream in(candidate, std::ios::binary);
    if (!in.is_open()) {
      continue;
    }
    std::string raw(kMaxChangesBytes + 1, '\0');
    in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    const auto read_count = static_cast<size_t>(in.gcount());
    const bool truncated = read_count > kMaxChangesBytes;
    raw.resize(std::min(read_count, kMaxChangesBytes));
    std::string normalized = detail::NormalizeTextFileContents(std::move(raw));
    if (normalized.empty()) {
      continue;
    }
    if (truncated) {
      normalized += "\n\n... (truncated at 64 KiB)";
    }
    BuildChangelog out;
    out.found = true;
    out.source_path = candidate.string();
    out.text = std::move(normalized);
    return out;
  }

  BuildChangelog fallback;
  fallback.found = false;
  fallback.text = FormatBuildFallbackNotes(id);
  return fallback;
}

}  // namespace yaze::util

#endif  // YAZE_UTIL_BUILD_IDENTITY_H_
