#ifndef YAZE_APP_EDITOR_SYSTEM_BACKGROUND_COMMAND_TASK_H_
#define YAZE_APP_EDITOR_SYSTEM_BACKGROUND_COMMAND_TASK_H_

#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "absl/status/status.h"

namespace yaze::editor {

// kContainedChildTree keeps the owned child tree alive for the task lifetime
// (Windows job kill-on-close). kDetachedLauncher waits only for the launcher
// process exit so intentionally detached emulator children can survive.
enum class BackgroundCommandLifetime {
  kContainedChildTree,
  kDetachedLauncher,
};

enum class BackgroundCommandShell {
  kLogin,
  kNonLogin,
};

class BackgroundCommandTask {
 public:
  struct Snapshot {
    bool started = false;
    bool running = false;
    bool finished = false;
    bool cancel_requested = false;
    bool can_cancel = false;
    int exit_code = -1;
    std::string command;
    std::string directory;
    std::string output;
    std::string output_tail;
    absl::Status status = absl::UnknownError("Task not started");
  };

  BackgroundCommandTask() = default;
  ~BackgroundCommandTask();

  BackgroundCommandTask(const BackgroundCommandTask&) = delete;
  BackgroundCommandTask& operator=(const BackgroundCommandTask&) = delete;

  // Overrides affect only the child. An empty value replaces any inherited
  // value with an empty string.
  absl::Status Start(
      const std::string& command, const std::string& directory,
      const std::map<std::string, std::string>& environment = {},
      BackgroundCommandLifetime lifetime =
          BackgroundCommandLifetime::kContainedChildTree,
      BackgroundCommandShell shell = BackgroundCommandShell::kLogin);
  void Cancel();
  Snapshot GetSnapshot() const;
  absl::Status Wait();

 private:
  void WorkerMain(std::string command, std::string directory,
                  std::vector<std::string> environment,
                  BackgroundCommandLifetime lifetime,
                  BackgroundCommandShell shell);
#ifdef _WIN32
  void WorkerMainWindows(std::string command, std::string directory,
                         std::vector<std::string> environment,
                         BackgroundCommandLifetime lifetime);
#endif
  void AppendOutput(const char* data, size_t size);
  void Finalize(absl::Status status, int exit_code);
  void JoinIfNeeded();

  static std::string ComputeOutputTail(const std::string& output);

  mutable std::mutex mutex_;
  std::thread worker_;
  bool started_ = false;
  bool running_ = false;
  bool finished_ = false;
  bool cancel_requested_ = false;
  int exit_code_ = -1;
  int child_pid_ = -1;
  std::string command_;
  std::string directory_;
  std::string output_;
  std::string output_tail_;
  absl::Status status_ = absl::UnknownError("Task not started");
  BackgroundCommandLifetime lifetime_ =
      BackgroundCommandLifetime::kContainedChildTree;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SYSTEM_BACKGROUND_COMMAND_TASK_H_
