#ifndef YAZE_TEST_TEST_UTILS_SCOPED_ENV_H_
#define YAZE_TEST_TEST_UTILS_SCOPED_ENV_H_

#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>

namespace yaze::test {

inline std::optional<std::string> GetEnv(const char* name) {
  if (name == nullptr) {
    return std::nullopt;
  }
  const char* value = std::getenv(name);
  if (value == nullptr) {
    return std::nullopt;
  }
  return std::string(value);
}

inline int SetEnv(const char* name, const std::string& value) {
  if (name == nullptr) {
    return -1;
  }
#ifdef _WIN32
  return _putenv_s(name, value.c_str());
#else
  return setenv(name, value.c_str(), 1);
#endif
}

inline int UnsetEnv(const char* name) {
  if (name == nullptr) {
    return -1;
  }
#ifdef _WIN32
  return _putenv_s(name, "");
#else
  return unsetenv(name);
#endif
}

// RAII guard that saves the current value of an environment variable on
// construction and restores it (re-setting or unsetting) on destruction.
// Supports arbitrary nesting because each guard captures the value active at
// its own construction time and restores it in reverse (LIFO) order.
class ScopedEnvVar {
 public:
  // Saves `name` and sets it to `value`.
  ScopedEnvVar(std::string name, const std::string& value)
      : name_(std::move(name)), original_(GetEnv(name_.c_str())) {
    last_result_ = SetEnv(name_.c_str(), value);
  }

  // Saves `name` and unsets it.
  ScopedEnvVar(std::string name, std::nullopt_t)
      : name_(std::move(name)), original_(GetEnv(name_.c_str())) {
    last_result_ = UnsetEnv(name_.c_str());
  }

  ScopedEnvVar(std::string, std::nullptr_t) = delete;

  // Saves `name` and unsets it.
  static ScopedEnvVar Cleared(std::string name) {
    return ScopedEnvVar(std::move(name), std::nullopt);
  }

  // Saves `name` without modifying it; restores the saved value on destruction.
  static ScopedEnvVar Preserve(std::string name) {
    return ScopedEnvVar(std::move(name), PreserveTag{});
  }

  ~ScopedEnvVar() { (void)Restore(); }

  ScopedEnvVar(const ScopedEnvVar&) = delete;
  ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;
  ScopedEnvVar(ScopedEnvVar&&) = delete;
  ScopedEnvVar& operator=(ScopedEnvVar&&) = delete;

  // Updates the guarded variable while keeping the original saved value.
  int Set(const std::string& value) {
    active_ = true;
    last_result_ = SetEnv(name_.c_str(), value);
    return last_result_;
  }

  int Set(std::nullptr_t) = delete;

  // Unsets the guarded variable while keeping the original saved value.
  int Unset() {
    active_ = true;
    last_result_ = UnsetEnv(name_.c_str());
    return last_result_;
  }

  // Restores the originally saved state. Returns 0 on success (or if already
  // restored). Calling Set()/Unset() afterward re-arms destruction restore.
  int Restore() {
    if (!active_) {
      return 0;
    }
    active_ = false;
    if (original_.has_value()) {
      last_result_ = SetEnv(name_.c_str(), *original_);
    } else {
      last_result_ = UnsetEnv(name_.c_str());
    }
    return last_result_;
  }

  // True if the most recent set/unset/restore operation succeeded.
  bool ok() const { return last_result_ == 0; }

  const std::string& name() const { return name_; }
  const std::optional<std::string>& original() const { return original_; }

 private:
  struct PreserveTag {};

  ScopedEnvVar(std::string name, PreserveTag)
      : name_(std::move(name)), original_(GetEnv(name_.c_str())) {}

  std::string name_;
  std::optional<std::string> original_;
  int last_result_ = 0;
  bool active_ = true;
};

}  // namespace yaze::test

#endif  // YAZE_TEST_TEST_UTILS_SCOPED_ENV_H_
