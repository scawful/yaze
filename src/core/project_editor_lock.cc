#include "core/project_editor_lock.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <system_error>

#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "util/log.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <fcntl.h>
#if TARGET_OS_OSX
#include <libproc.h>
#endif
#include <signal.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace yaze::core {
namespace {

namespace fs = std::filesystem;

#if defined(__APPLE__) || defined(__linux__)
long CurrentPid() {
  return static_cast<long>(::getpid());
}
#else
long CurrentPid() {
  return 0;
}
#endif

// `ps -o lstart=` prints strftime("%c") in the C locale.
std::string FormatLocalStart(time_t seconds) {
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &seconds);
#else
  localtime_r(&seconds, &local);
#endif
  char buffer[64];
  const size_t n =
      std::strftime(buffer, sizeof(buffer), "%a %b %e %H:%M:%S %Y", &local);
  return std::string(buffer, n);
}

std::string UtcIsoForTime(time_t when) {
  std::tm utc{};
#ifdef _WIN32
  gmtime_s(&utc, &when);
#else
  gmtime_r(&when, &utc);
#endif
  char buffer[64];
  const size_t n =
      std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &utc);
  return std::string(buffer, n);
}

std::string UtcNowIso() {
  return UtcIsoForTime(std::time(nullptr));
}

int64_t NowEpochMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string GenerateLeaseToken(long pid) {
  static std::atomic<uint64_t> counter{0};
  const uint64_t seq = ++counter;
  const uint64_t tick = static_cast<uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  return absl::StrFormat("lease-%ld-%llx-%llu", pid,
                         static_cast<unsigned long long>(tick),
                         static_cast<unsigned long long>(seq));
}

std::string SerializeLease(const EditorLockLease& lease) {
  nlohmann::ordered_json json;
  json["token"] = lease.token;
  json["owner"] = lease.owner;
  json["pid"] = lease.pid;
  json["ttl_seconds"] = lease.ttl_seconds;
  json["granted_at"] = lease.granted_at;
  json["expires_at"] = lease.expires_at;
  json["expires_epoch_ms"] = lease.expires_epoch_ms;
  return json.dump(2);
}

absl::StatusOr<EditorLockLease> ParseLease(const std::string& text) {
  nlohmann::json json = nlohmann::json::parse(text, nullptr,
                                              /*allow_exceptions=*/false);
  if (json.is_discarded() || !json.is_object()) {
    return absl::DataLossError("unreadable lock lease sidecar");
  }
  EditorLockLease lease;
  if (auto it = json.find("token"); it != json.end() && it->is_string()) {
    lease.token = it->get<std::string>();
  }
  if (auto it = json.find("owner"); it != json.end() && it->is_string()) {
    lease.owner = it->get<std::string>();
  }
  if (auto it = json.find("pid"); it != json.end() && it->is_number_integer()) {
    lease.pid = it->get<long>();
  }
  if (auto it = json.find("ttl_seconds");
      it != json.end() && it->is_number_integer()) {
    lease.ttl_seconds = it->get<int>();
  }
  if (auto it = json.find("granted_at"); it != json.end() && it->is_string()) {
    lease.granted_at = it->get<std::string>();
  }
  if (auto it = json.find("expires_at"); it != json.end() && it->is_string()) {
    lease.expires_at = it->get<std::string>();
  }
  if (auto it = json.find("expires_epoch_ms");
      it != json.end() && it->is_number_integer()) {
    lease.expires_epoch_ms = it->get<int64_t>();
  }
  if (lease.token.empty()) {
    return absl::DataLossError("lock lease sidecar missing token");
  }
  return lease;
}

absl::Status WriteTextAtomic(const fs::path& target, const std::string& body,
                             long pid) {
  std::error_code ec;
  if (target.has_parent_path()) {
    fs::create_directories(target.parent_path(), ec);
  }
  const fs::path temp(absl::StrFormat("%s.tmp.%ld", target.string(), pid));
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::PermissionDeniedError(
          absl::StrFormat("cannot write lease sidecar %s", target.string()));
    }
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
    out.flush();
    if (!out) {
      out.close();
      fs::remove(temp, ec);
      return absl::DataLossError(
          absl::StrFormat("short write to lease sidecar %s", target.string()));
    }
  }
  fs::rename(temp, target, ec);
  if (ec) {
    fs::remove(temp, ec);
    return absl::PermissionDeniedError(absl::StrFormat(
        "cannot publish lease sidecar %s: %s", target.string(), ec.message()));
  }
  return absl::OkStatus();
}

std::string CurrentExecutable() {
#if defined(__APPLE__) && TARGET_OS_OSX
  char buffer[PROC_PIDPATHINFO_MAXSIZE];
  if (proc_pidpath(::getpid(), buffer, sizeof(buffer)) > 0) {
    return buffer;
  }
#elif defined(__linux__)
  std::error_code ec;
  auto exe = fs::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    return exe.string();
  }
#endif
  return "yaze";
}

std::string CurrentOwner() {
  const char* user = std::getenv("USER");
  return (user != nullptr && user[0] != '\0') ? user : "yaze";
}

absl::StatusOr<std::string> ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(path.string());
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

// True when `record` names a process that is still running with the same start
// time. Mirrors project_rom_lock.py read_lock(): only an int pid > 0 can be
// proven stale; anything else counts as held.
bool RecordIsLive(const EditorLockRecord& record) {
  if (record.pid <= 0) {
    return true;
  }
#if defined(__APPLE__) && TARGET_OS_IOS
  return true;
#endif
  auto start = ProcessStartString(record.pid);
  return start.ok() && *start == record.start;
}

}  // namespace

absl::StatusOr<std::string> ProcessStartString(long pid) {
  if (pid <= 0) {
    return absl::InvalidArgumentError("pid must be positive");
  }
#if defined(__APPLE__) && TARGET_OS_IOS
  // The sandbox cannot inspect other processes. Only generate our own
  // stable lease identity and never infer that a foreign lock is stale.
  if (pid != CurrentPid())
    return absl::UnavailableError("Cannot inspect another iOS process");
  static const auto identity = FormatLocalStart(std::time(nullptr));
  return identity;
#elif defined(__APPLE__)
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(pid)};
  struct kinfo_proc info{};
  size_t size = sizeof(info);
  if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0 || size == 0) {
    return absl::NotFoundError(absl::StrFormat("no process %d", pid));
  }
  return FormatLocalStart(info.kp_proc.p_starttime.tv_sec);
#elif defined(__linux__)
  std::ifstream stat_file(absl::StrFormat("/proc/%d/stat", pid));
  if (!stat_file) {
    return absl::NotFoundError(absl::StrFormat("no process %d", pid));
  }
  std::string stat;
  std::getline(stat_file, stat);
  // Field 2 (comm) may contain spaces; parse after its closing paren.
  const size_t close = stat.rfind(')');
  if (close == std::string::npos) {
    return absl::InternalError("unexpected /proc stat format");
  }
  std::istringstream fields(stat.substr(close + 2));
  std::string field;
  unsigned long long start_ticks = 0;
  // Fields after comm start at 3 (state); starttime is field 22.
  for (int index = 3; index <= 22 && (fields >> field); ++index) {
    if (index == 22) {
      start_ticks = std::stoull(field);
    }
  }
  std::ifstream proc_stat("/proc/stat");
  std::string line;
  long long boot_time = 0;
  while (std::getline(proc_stat, line)) {
    if (line.rfind("btime ", 0) == 0) {
      boot_time = std::stoll(line.substr(6));
      break;
    }
  }
  const long ticks = sysconf(_SC_CLK_TCK);
  return FormatLocalStart(
      static_cast<time_t>(boot_time + start_ticks / (ticks > 0 ? ticks : 100)));
#else
  return absl::UnimplementedError("process start time not available");
#endif
}

std::string SerializeEditorLock(const EditorLockRecord& record) {
  nlohmann::ordered_json json;
  json["owner"] = record.owner;
  json["pid"] = record.pid;
  json["start"] = record.start;
  json["command"] = record.command;
  json["since"] = record.since;
  return json.dump(2);
}

absl::StatusOr<EditorLockRecord> ParseEditorLock(const std::string& text) {
  nlohmann::json json = nlohmann::json::parse(text, nullptr,
                                              /*allow_exceptions=*/false);
  if (json.is_discarded() || !json.is_object()) {
    return absl::DataLossError("unreadable lock file");
  }
  EditorLockRecord record;
  if (auto it = json.find("owner"); it != json.end() && it->is_string()) {
    record.owner = it->get<std::string>();
  }
  if (auto it = json.find("pid"); it != json.end() && it->is_number_integer()) {
    record.pid = it->get<long>();
  }
  if (auto it = json.find("start"); it != json.end() && it->is_string()) {
    record.start = it->get<std::string>();
  }
  if (auto it = json.find("command"); it != json.end() && it->is_array()) {
    for (const auto& part : *it) {
      if (part.is_string()) {
        record.command.push_back(part.get<std::string>());
      }
    }
  }
  if (auto it = json.find("since"); it != json.end() && it->is_string()) {
    record.since = it->get<std::string>();
  }
  return record;
}

std::string DescribeEditorLock(const EditorLockRecord& record) {
  const std::string since =
      record.since.size() >= 16 ? record.since.substr(11, 5) : "";
  return absl::StrFormat("%s (pid %d, since %sZ)",
                         record.owner.empty() ? "?" : record.owner, record.pid,
                         since);
}

std::string DescribeEditorLockLease(const EditorLockLease& lease) {
  const std::string expires =
      lease.expires_at.size() >= 16 ? lease.expires_at.substr(11, 5) : "";
  const int64_t remaining_ms = lease.expires_epoch_ms - NowEpochMs();
  const long long remaining_s =
      remaining_ms > 0 ? (remaining_ms + 999) / 1000 : 0;
  const char* owner = lease.owner.empty() ? "?" : lease.owner.c_str();
  if (!expires.empty()) {
    return absl::StrFormat("%s (pid %ld, expires %sZ, %llds left)", owner,
                           lease.pid, expires, remaining_s);
  }
  return absl::StrFormat("%s (pid %ld, %llds left)", owner, lease.pid,
                         remaining_s);
}

ProjectEditorLock::~ProjectEditorLock() {
  Release();
}

absl::Status ProjectEditorLock::Acquire(const fs::path& path,
                                        const std::string& owner) {
#if !defined(__APPLE__) && !defined(__linux__)
  (void)path;
  (void)owner;
  return absl::UnimplementedError("editor lock needs macOS or Linux");
#else
  Release();
  const long self = CurrentPid();

  if (auto text = ReadText(path); text.ok()) {
    auto record = ParseEditorLock(*text);
    if (!record.ok()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "project is locked: unreadable lock file %s", path.string()));
    }
#if defined(__APPLE__) && TARGET_OS_IOS
    // iOS has no launcher exec handoff, even if the same PID is reused.
    return absl::FailedPreconditionError("Project has an existing editor lock");
#endif
    if (RecordIsLive(*record)) {
      if (record->pid == self) {
        // A launcher took the lock for this pid and exec'd yaze; keep it and
        // leave its removal to the launcher.
        path_ = path;
        owner_ = record->owner;
        pid_ = self;
        owns_file_ = false;
        return absl::OkStatus();
      }
      return absl::FailedPreconditionError(absl::StrFormat(
          "project is locked: held by %s", DescribeEditorLock(*record)));
    }
    std::error_code ec;
    fs::remove(path, ec);
  }

  auto start = ProcessStartString(self);
  if (!start.ok()) {
    return start.status();
  }
  EditorLockRecord record;
  record.owner = owner.empty() ? CurrentOwner() : owner;
  record.pid = self;
  record.start = *start;
  record.command = {CurrentExecutable()};
  record.since = UtcNowIso();
  const std::string body = SerializeEditorLock(record);

  std::error_code ec;
  if (path.has_parent_path()) {
    fs::create_directories(path.parent_path(), ec);
  }
  const int fd =
      ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
  if (fd < 0) {
    if (errno == EEXIST) {
      return absl::FailedPreconditionError(
          "project is locked: lock was taken at the same moment");
    }
    return absl::PermissionDeniedError(absl::StrFormat(
        "cannot create lock %s: %s", path.string(), std::strerror(errno)));
  }
  size_t written = 0;
  while (written < body.size()) {
    const ssize_t n = ::write(fd, body.data() + written, body.size() - written);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      break;
    }
    written += static_cast<size_t>(n);
  }
  ::close(fd);
  path_ = path;
  owner_ = record.owner;
  pid_ = self;
  owns_file_ = true;
  if (written != body.size()) {
    Release();
    return absl::DataLossError(
        absl::StrFormat("short write to lock %s", path.string()));
  }
  return absl::OkStatus();
#endif
}

fs::path ProjectEditorLock::LeaseSidecarPath(const fs::path& lock_path) {
  if (lock_path.empty()) {
    return {};
  }
  return fs::path(lock_path.string() + ".lease");
}

std::optional<EditorLockLease> ProjectEditorLock::ReadActiveLease(
    const fs::path& lock_path) {
  const fs::path sidecar = LeaseSidecarPath(lock_path);
  if (sidecar.empty()) {
    return std::nullopt;
  }
  auto text = ReadText(sidecar);
  if (!text.ok()) {
    return std::nullopt;
  }
  auto parsed = ParseLease(*text);
  if (!parsed.ok()) {
    return std::nullopt;
  }
  if (parsed->expires_epoch_ms <= NowEpochMs()) {
    return std::nullopt;
  }
  return *parsed;
}

void ProjectEditorLock::ClearExpiredOrStaleLease() const {
  if (path_.empty()) {
    active_lease_token_.clear();
    active_lease_deadline_ = {};
    return;
  }
  const fs::path sidecar = LeaseSidecarPath(path_);
  auto text = ReadText(sidecar);
  if (!text.ok()) {
    active_lease_token_.clear();
    active_lease_deadline_ = {};
    return;
  }
  auto parsed = ParseLease(*text);
  const int64_t now_ms = NowEpochMs();
  const bool clock_expired =
      !active_lease_token_.empty() &&
      std::chrono::steady_clock::now() >= active_lease_deadline_;
  if (!parsed.ok() || parsed->expires_epoch_ms <= now_ms || clock_expired) {
    if (parsed.ok() && parsed->pid == pid_) {
      std::error_code ec;
      fs::remove(sidecar, ec);
    }
    active_lease_token_.clear();
    active_lease_deadline_ = {};
  }
}

bool ProjectEditorLock::IsLeaseActive() const {
  return ActiveLease().has_value();
}

std::optional<EditorLockLease> ProjectEditorLock::ActiveLease() const {
  if (path_.empty()) {
    return std::nullopt;
  }
  ClearExpiredOrStaleLease();
  return ReadActiveLease(path_);
}

absl::Status ProjectEditorLock::CheckSaveAllowed(bool bypass_lock_lease) const {
  const auto lease = ActiveLease();
  if (!lease.has_value()) {
    return absl::OkStatus();
  }
  if (bypass_lock_lease) {
    LOG_WARN("ProjectEditorLock",
             "Bypassing active external lock lease held by %s",
             DescribeEditorLockLease(*lease).c_str());
    return absl::OkStatus();
  }
  return absl::FailedPreconditionError(absl::StrFormat(
      "project ROM saves are blocked while an external lock lease is active "
      "(%s)",
      DescribeEditorLockLease(*lease)));
}

absl::Status ProjectEditorLock::YieldLease(int ttl_seconds,
                                           std::string* out_token) {
  if (out_token == nullptr) {
    return absl::InvalidArgumentError("out_token must not be null");
  }
  out_token->clear();
  if (ttl_seconds <= 0) {
    return absl::InvalidArgumentError("ttl_seconds must be positive");
  }
  if (path_.empty()) {
    return absl::FailedPreconditionError("no editor lock is acquired");
  }
  if (IsLeaseActive()) {
    return absl::FailedPreconditionError(
        "an active editor lock lease is already yielded");
  }

  const time_t now_sec = std::time(nullptr);
  const int64_t now_ms = NowEpochMs();
  const int64_t expires_ms =
      now_ms + static_cast<int64_t>(ttl_seconds) * 1000LL;
  const time_t expires_sec = now_sec + static_cast<time_t>(ttl_seconds);

  EditorLockLease lease;
  lease.token = GenerateLeaseToken(pid_);
  lease.owner = owner_.empty() ? CurrentOwner() : owner_;
  lease.pid = pid_;
  lease.ttl_seconds = ttl_seconds;
  lease.granted_at = UtcIsoForTime(now_sec);
  lease.expires_at = UtcIsoForTime(expires_sec);
  lease.expires_epoch_ms = expires_ms;

  const fs::path sidecar = LeaseSidecarPath(path_);
  const absl::Status status =
      WriteTextAtomic(sidecar, SerializeLease(lease), pid_);
  if (!status.ok()) {
    return status;
  }
  active_lease_token_ = lease.token;
  active_lease_deadline_ =
      std::chrono::steady_clock::now() + std::chrono::seconds(ttl_seconds);
  *out_token = lease.token;
  return absl::OkStatus();
}

absl::Status ProjectEditorLock::ReacquireLease(std::string_view token) {
  if (path_.empty()) {
    return absl::FailedPreconditionError("no editor lock is acquired");
  }
  if (token.empty()) {
    return absl::InvalidArgumentError("lease token must not be empty");
  }
  const fs::path sidecar = LeaseSidecarPath(path_);
  auto text = ReadText(sidecar);
  if (!text.ok()) {
    if (!active_lease_token_.empty() && active_lease_token_ == token) {
      active_lease_token_.clear();
      active_lease_deadline_ = {};
      return absl::DeadlineExceededError("editor lock lease has expired");
    }
    return absl::NotFoundError("no active editor lock lease to reacquire");
  }
  auto parsed = ParseLease(*text);
  if (!parsed.ok()) {
    return parsed.status();
  }
  if (parsed->token != token) {
    return absl::PermissionDeniedError("editor lock lease token mismatch");
  }
  const bool expired =
      parsed->expires_epoch_ms <= NowEpochMs() ||
      (!active_lease_token_.empty() &&
       std::chrono::steady_clock::now() >= active_lease_deadline_);
  std::error_code ec;
  const bool removed = fs::remove(sidecar, ec);
  if (ec && ec != std::errc::no_such_file_or_directory) {
    return absl::UnavailableError(
        absl::StrFormat("Could not remove editor lock lease %s: %s",
                        sidecar.string(), ec.message()));
  }
  if (!removed && !ec) {
    return absl::UnavailableError(absl::StrFormat(
        "Could not remove editor lock lease %s", sidecar.string()));
  }
  active_lease_token_.clear();
  active_lease_deadline_ = {};
  if (expired) {
    return absl::DeadlineExceededError("editor lock lease had already expired");
  }
  return absl::OkStatus();
}

void ProjectEditorLock::Release() {
  if (!path_.empty()) {
    const fs::path sidecar = LeaseSidecarPath(path_);
    if (auto text = ReadText(sidecar); text.ok()) {
      auto lease = ParseLease(*text);
      if (lease.ok() && lease->pid == pid_) {
        std::error_code ec;
        fs::remove(sidecar, ec);
      }
    }
  }
  active_lease_token_.clear();
  active_lease_deadline_ = {};
  if (owns_file_ && !path_.empty()) {
    if (auto text = ReadText(path_); text.ok()) {
      auto record = ParseEditorLock(*text);
      if (record.ok() && record->pid == pid_) {
        std::error_code ec;
        fs::remove(path_, ec);
      }
    }
  }
  path_.clear();
  owner_.clear();
  pid_ = 0;
  owns_file_ = false;
}

}  // namespace yaze::core
