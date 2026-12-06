#ifndef YAZE_CORE_INSTANCE_REGISTRY_H_
#define YAZE_CORE_INSTANCE_REGISTRY_H_

#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "util/build_identity.h"
#include "util/platform_paths.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <process.h>
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace yaze::core {

struct InstanceRecord {
  long pid = 0;
  int port = 0;
  std::string started_at_utc;
  std::string channel;
};

// Tracks live Yaze HTTP server instances in ~/.yaze/instances/<pid>.json so
// external tools (e.g., project_rom_lock.py) can discover active editor_control
// ports without hardcoding ports across multiple windows.
class InstanceRegistry {
 public:
  explicit InstanceRegistry(std::filesystem::path registry_dir = {})
      : registry_dir_(std::move(registry_dir)) {}

  ~InstanceRegistry() { Unregister(); }

  InstanceRegistry(const InstanceRegistry&) = delete;
  InstanceRegistry& operator=(const InstanceRegistry&) = delete;
  InstanceRegistry(InstanceRegistry&&) = delete;
  InstanceRegistry& operator=(InstanceRegistry&&) = delete;

  static std::filesystem::path DefaultDirectory() {
    if (const char* override_dir = std::getenv("YAZE_INSTANCE_REGISTRY_DIR");
        override_dir != nullptr && *override_dir != '\0') {
      return std::filesystem::path(override_dir);
    }
    const std::filesystem::path home = util::PlatformPaths::GetHomeDirectory();
    if (home.empty()) {
      return {};
    }
    return home / ".yaze" / "instances";
  }

  static long CurrentPid() {
#ifdef _WIN32
    return static_cast<long>(_getpid());
#elif defined(__EMSCRIPTEN__)
    return 0;
#else
    return static_cast<long>(::getpid());
#endif
  }

  static bool IsPidAlive(long pid) {
    if (pid <= 0) {
      return false;
    }
#ifdef _WIN32
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                       static_cast<DWORD>(pid));
    if (process == nullptr) {
      return GetLastError() == ERROR_ACCESS_DENIED;
    }
    DWORD exit_code = 0;
    const bool active =
        GetExitCodeProcess(process, &exit_code) && exit_code == STILL_ACTIVE;
    CloseHandle(process);
    return active;
#elif defined(__EMSCRIPTEN__)
    return false;
#else
    if (pid > static_cast<long>(std::numeric_limits<pid_t>::max())) {
      return false;
    }
    errno = 0;
    if (::kill(static_cast<pid_t>(pid), 0) == 0) {
      return true;
    }
    return errno == EPERM;
#endif
  }

  static std::string UtcNowIso() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &now) != 0) {
      return {};
    }
#else
    if (gmtime_r(&now, &utc) == nullptr) {
      return {};
    }
#endif
    char buffer[32] = {};
    const size_t n =
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(buffer, n);
  }

  static size_t PruneDeadEntries(const std::filesystem::path& dir = {}) {
    namespace fs = std::filesystem;
    const fs::path resolved = dir.empty() ? DefaultDirectory() : dir;
    if (resolved.empty()) {
      return 0;
    }
    std::error_code ec;
    if (!fs::is_directory(resolved, ec) || ec) {
      return 0;
    }
    size_t pruned = 0;
    for (fs::directory_iterator it(resolved, ec);
         !ec && it != fs::directory_iterator(); it.increment(ec)) {
      const fs::path entry_path = it->path();
      if (!it->is_regular_file(ec) || ec) {
        ec.clear();
        continue;
      }
      if (entry_path.extension() != ".json") {
        continue;
      }
      const std::string filename = entry_path.filename().string();
      if (!filename.empty() && filename[0] == '.') {
        continue;
      }

      std::optional<long> pid;
      const auto record = ReadRecordFile(entry_path);
      if (record.has_value()) {
        pid = record->pid;
      } else {
        pid = ParsePidFromStem(entry_path.stem().string());
      }

      if (pid.has_value() && (*pid <= 0 || !IsPidAlive(*pid))) {
        std::error_code rm_ec;
        if (fs::remove(entry_path, rm_ec) && !rm_ec) {
          ++pruned;
        }
      }
    }
    return pruned;
  }

  static std::vector<InstanceRecord> ListActive(
      const std::filesystem::path& dir = {}) {
    namespace fs = std::filesystem;
    const fs::path resolved = dir.empty() ? DefaultDirectory() : dir;
    PruneDeadEntries(resolved);

    std::vector<InstanceRecord> active;
    if (resolved.empty()) {
      return active;
    }
    std::error_code ec;
    if (!fs::is_directory(resolved, ec) || ec) {
      return active;
    }
    for (fs::directory_iterator it(resolved, ec);
         !ec && it != fs::directory_iterator(); it.increment(ec)) {
      if (!it->is_regular_file(ec) || ec) {
        ec.clear();
        continue;
      }
      const fs::path entry_path = it->path();
      if (entry_path.extension() != ".json") {
        continue;
      }
      const std::string filename = entry_path.filename().string();
      if (!filename.empty() && filename[0] == '.') {
        continue;
      }
      const auto record = ReadRecordFile(entry_path);
      if (!record.has_value() || record->pid <= 0 || record->port <= 0 ||
          record->port > 65535 || !IsPidAlive(record->pid)) {
        continue;
      }
      active.push_back(*record);
    }
    return active;
  }

  absl::Status Register(int port, std::string_view channel = "") {
#ifdef __EMSCRIPTEN__
    (void)port;
    (void)channel;
    return absl::UnimplementedError(
        "InstanceRegistry is unavailable in Emscripten builds");
#else
    if (port <= 0 || port > 65535) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid HTTP API port for registration: %d", port));
    }

    const std::lock_guard<std::mutex> lock(mutex_);
    namespace fs = std::filesystem;

    const fs::path dir = ResolveDirectory();
    if (dir.empty()) {
      return absl::FailedPreconditionError(
          "Cannot resolve ~/.yaze/instances directory");
    }

    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot create instance registry directory %s: %s",
                          dir.string(), ec.message()));
    }

    PruneDeadEntries(dir);

    const long pid = CurrentPid();
    if (pid <= 0) {
      return absl::FailedPreconditionError(
          "Cannot determine current process ID");
    }

    std::string resolved_channel(channel);
    if (resolved_channel.empty()) {
      resolved_channel = util::ResolveBuildIdentity().channel;
    }
    if (resolved_channel.empty()) {
      resolved_channel = "dev";
    }

    InstanceRecord record;
    record.pid = pid;
    record.port = port;
    record.started_at_utc = UtcNowIso();
    record.channel = resolved_channel;

    nlohmann::ordered_json doc;
    doc["pid"] = record.pid;
    doc["port"] = record.port;
    doc["started_at_utc"] = record.started_at_utc;
    doc["channel"] = record.channel;
    const std::string body = doc.dump(2) + "\n";

    const fs::path target = dir / absl::StrFormat("%ld.json", pid);
    if (!registered_path_.empty() && registered_path_ != target) {
      UnregisterUnlocked();
    }

    static std::atomic<uint64_t> temp_seq{0};
    const fs::path temp =
        dir / absl::StrFormat(".%ld.json.tmp.%llu", pid,
                              static_cast<unsigned long long>(++temp_seq));
    {
      std::ofstream out(temp, std::ios::binary | std::ios::trunc);
      if (!out) {
        return absl::PermissionDeniedError(
            absl::StrFormat("Cannot write instance file %s", temp.string()));
      }
      out.write(body.data(), static_cast<std::streamsize>(body.size()));
      out.flush();
      if (!out) {
        out.close();
        fs::remove(temp, ec);
        return absl::DataLossError(
            absl::StrFormat("Short write to instance file %s", temp.string()));
      }
    }

    fs::rename(temp, target, ec);
    if (ec) {
      std::error_code cleanup_ec;
      fs::remove(temp, cleanup_ec);
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot publish instance file %s: %s",
                          target.string(), ec.message()));
    }

    registered_path_ = target;
    registered_pid_ = pid;
    registered_port_ = port;
    return absl::OkStatus();
#endif
  }

  void Unregister() {
    const std::lock_guard<std::mutex> lock(mutex_);
    UnregisterUnlocked();
  }

  bool is_registered() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !registered_path_.empty();
  }

  std::filesystem::path registered_path() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return registered_path_;
  }

 private:
  std::filesystem::path ResolveDirectory() const {
    return registry_dir_.empty() ? DefaultDirectory() : registry_dir_;
  }

  void UnregisterUnlocked() {
    if (registered_path_.empty()) {
      return;
    }
    namespace fs = std::filesystem;
    bool should_remove = true;
    const auto existing = ReadRecordFile(registered_path_);
    if (existing.has_value()) {
      if (existing->pid != registered_pid_ ||
          (existing->port > 0 && registered_port_ > 0 &&
           existing->port != registered_port_)) {
        should_remove = false;
      }
    } else if (registered_pid_ != CurrentPid()) {
      should_remove = false;
    }

    if (should_remove) {
      std::error_code ec;
      fs::remove(registered_path_, ec);
    }
    registered_path_.clear();
    registered_pid_ = 0;
    registered_port_ = 0;
  }

  static std::optional<long> ParsePidFromStem(std::string_view stem) {
    if (stem.empty()) {
      return std::nullopt;
    }
    for (unsigned char ch : stem) {
      if (!std::isdigit(ch)) {
        return std::nullopt;
      }
    }
    long parsed = 0;
    const auto [ptr, ec] =
        std::from_chars(stem.data(), stem.data() + stem.size(), parsed, 10);
    if (ec != std::errc{} || ptr != stem.data() + stem.size() || parsed <= 0) {
      return std::nullopt;
    }
    return parsed;
  }

  static std::optional<InstanceRecord> ReadRecordFile(
      const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      return std::nullopt;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    const nlohmann::json doc = nlohmann::json::parse(
        buffer.str(), nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object()) {
      return std::nullopt;
    }
    InstanceRecord record;
    if (auto it = doc.find("pid");
        it != doc.end() && it->is_number_integer() && !it->is_boolean()) {
      record.pid = it->get<long>();
    } else {
      return std::nullopt;
    }
    if (auto it = doc.find("port");
        it != doc.end() && it->is_number_integer() && !it->is_boolean()) {
      record.port = it->get<int>();
    }
    if (auto it = doc.find("started_at_utc");
        it != doc.end() && it->is_string()) {
      record.started_at_utc = it->get<std::string>();
    }
    if (auto it = doc.find("channel"); it != doc.end() && it->is_string()) {
      record.channel = it->get<std::string>();
    }
    return record;
  }

  std::filesystem::path registry_dir_;
  mutable std::mutex mutex_;
  std::filesystem::path registered_path_;
  long registered_pid_ = 0;
  int registered_port_ = 0;
};

}  // namespace yaze::core

#endif  // YAZE_CORE_INSTANCE_REGISTRY_H_
