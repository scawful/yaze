#pragma once
#include <crt_externs.h>
#include <dispatch/dispatch.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#include <atomic>
#include <future>
#include <thread>

#include "app/editor/overworld/saved_build_preview.h"
#include "app/editor/system/session/project_manager.h"
#include "util/platform_paths.h"

namespace yaze::editor {
using PageSelection = ProjectManager::ComparisonRequest;

class PageJob {
 public:
  using Result = absl::StatusOr<SavedBuildPreview>;
  explicit PageJob(PageSelection request) : selection(std::move(request)) {
    using Task = std::packaged_task<Result()>;
    auto task = std::make_unique<Task>(
        [input = selection, stop = stop_] { return Run(input, *stop); });
    result_ = task->get_future();
    // Dropping a packaged_task future never waits for the child.
    static auto queue =
        dispatch_queue_create("yaze.saved-page", DISPATCH_QUEUE_SERIAL);
    dispatch_async_f(queue, task.release(), [](void* context) {
      std::unique_ptr<Task> work(static_cast<Task*>(context));
      (*work)();
    });
  }
  ~PageJob() { stop_->store(true); }
  PageJob(const PageJob&) = delete;
  PageJob& operator=(const PageJob&) = delete;
  bool Ready() const {
    return result_.wait_for(std::chrono::seconds(0)) ==
           std::future_status::ready;
  }
  Result Take(const PageSelection& current) {
    if (!(selection == current))
      return absl::FailedPreconditionError("Build changed during comparison");
    if (!Ready()) return absl::UnavailableError("Comparison still running");
    try {
      auto page = result_.get();
      if (page.ok() && !page->Unchanged())
        return absl::FailedPreconditionError("Saved inputs changed");
      return page;
    } catch (...) {
      return absl::InternalError("Invalid comparison result");
    }
  }
  const PageSelection selection;

 private:
  std::future<Result> result_;
  std::shared_ptr<std::atomic<bool>> stop_ =
      std::make_shared<std::atomic<bool>>(false);
  static Result Run(PageSelection input, const std::atomic<bool>& stop) {
    if (stop.load()) return absl::CancelledError("Comparison canceled");
    const auto error = absl::FailedPreconditionError(
        "Cannot compare saved Build. Check Save and Build.");
    std::unique_ptr<FILE, decltype(&fclose)> file(tmpfile(), fclose);
    if (!file) return error;
    auto path = util::PlatformPaths::GetExecutablePath();
    if (!path.ok()) return path.status();
    std::string exe = path->string();
    char mode[] = "--internal-saved-page";
    auto map = std::to_string(input.map);
    auto length = std::to_string(input.size);
    char* args[] = {exe.data(),
                    mode,
                    input.descriptor.data(),
                    map.data(),
                    input.sha.data(),
                    input.fingerprint.data(),
                    input.source.data(),
                    input.target.data(),
                    input.binding.data(),
                    length.data(),
                    nullptr};
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions)) return error;
    pid_t pid;
    int rc = posix_spawn_file_actions_adddup2(&actions, fileno(file.get()), 9);
    if (!rc)
      rc = posix_spawn(&pid, exe.c_str(), &actions, nullptr, args,
                       *_NSGetEnviron());
    posix_spawn_file_actions_destroy(&actions);
    if (rc) return error;
    int status;
    pid_t waited;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(90);
    while (true) {
      waited = waitpid(pid, &status, WNOHANG);
      if (waited < 0 && errno == EINTR) continue;
      if (waited != 0) break;
      if (stop.load() || std::chrono::steady_clock::now() >= deadline) {
        // Only the read-only renderer we spawned. The UI never waits here.
        kill(pid, SIGKILL);
        do {
          waited = waitpid(pid, &status, 0);
        } while (waited < 0 && errno == EINTR);
        if (waited != pid) return error;
        if (stop.load()) return absl::CancelledError("Comparison canceled");
        return absl::DeadlineExceededError("Saved comparison timed out");
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (waited != pid || !WIFEXITED(status) || WEXITSTATUS(status))
      return error;
    if (fseek(file.get(), 0, SEEK_END)) return error;
    auto size = ftell(file.get());
    if (size <= 1048576 || size > 8388608) return error;
    rewind(file.get());
    SavedBuildPreview page;
    page.descriptor = input.descriptor;
    page.output_sha = input.sha;
    page.rgba.resize(1048576);
    std::string json(size - 1048576, ' ');
    if (fread(page.rgba.data(), 1, 1048576, file.get()) != 1048576 ||
        fread(json.data(), 1, json.size(), file.get()) != json.size())
      return error;
    if (!page.AcceptDependencies(json)) return error;
    return page;
  }
};
}  // namespace yaze::editor
