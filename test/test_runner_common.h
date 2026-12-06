#ifndef YAZE_TEST_RUNNER_COMMON_H
#define YAZE_TEST_RUNNER_COMMON_H

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <unordered_set>
#include <utility>

#include "settings_isolation.h"

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace yaze::test {

inline std::filesystem::path& IsolatedAppDataDirStorage() {
  static std::filesystem::path path;
  return path;
}

inline int CurrentProcessId() {
#ifdef _WIN32
  return _getpid();
#else
  return static_cast<int>(getpid());
#endif
}

// Sets an environment variable in the C runtime's table, which is what
// std::getenv reads. SDL_setenv is not enough on Windows: it calls
// SetEnvironmentVariable, which the CRT's copy of the environment never sees.
inline void SetTestEnv(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}

inline void RemoveIsolatedAppDataDir() {
  auto& dir = IsolatedAppDataDirStorage();
  if (dir.empty()) {
    return;
  }
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

// Gives every test process its own settings/app-data root so concurrent ctest
// shards never touch ~/Documents/Yaze/settings.json or collide on locks.
inline void SetupIsolatedAppDataDir() {
  std::error_code ec;
  auto temp_dir = std::filesystem::temp_directory_path(ec);
  if (ec) {
    temp_dir = std::filesystem::current_path(ec);
    if (ec) {
      temp_dir = ".";
    }
  }

  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::seed_seq seed{std::random_device{}(),
                     static_cast<unsigned>(CurrentProcessId()),
                     static_cast<unsigned>(stamp)};
  std::mt19937 rng(seed);
  auto& root = IsolatedAppDataDirStorage();
  bool created = false;
  for (int attempt = 0; attempt < 64 && !created; ++attempt) {
    char hex[8];
    std::to_chars(hex, hex + sizeof(hex), rng() | 0x10000000u, 16);
    root = temp_dir / ("yt-" + std::string(hex, sizeof(hex)));
    created = std::filesystem::create_directory(root, ec);
  }
  if (!created) {
    root =
        temp_dir / ("yaze-test-appdata-" + std::to_string(CurrentProcessId()) +
                    "-" + std::to_string(stamp));
    std::filesystem::create_directories(root, ec);
  }
  std::atexit(RemoveIsolatedAppDataDir);

  const auto app_data = root / "appdata";
  std::filesystem::create_directories(app_data, ec);
  SetTestEnv("YAZE_APP_DATA_DIR", app_data.string().c_str());
  const auto documents = root / "documents";
  std::filesystem::create_directories(documents, ec);
  SetTestEnv("YAZE_USER_DOCUMENTS_DIR", documents.string().c_str());
}

// Resets shared isolated settings files after every case so cases in one
// process do not leak preferences across tests.
class IsolatedSettingsResetter : public ::testing::EmptyTestEventListener {
 public:
  void OnTestEnd(const ::testing::TestInfo&) override {
    const auto& root = IsolatedAppDataDirStorage();
    std::error_code ec;
    if (const char* docs = std::getenv("YAZE_USER_DOCUMENTS_DIR");
        docs && *docs && IsPathUnder(docs, root)) {
      const std::filesystem::path settings =
          std::filesystem::path(docs) / "settings.json";
      std::filesystem::remove(settings, ec);
      std::filesystem::remove(settings.string() + ".bak", ec);
    }
    if (const char* app_data = std::getenv("YAZE_APP_DATA_DIR");
        app_data && *app_data && IsPathUnder(app_data, root)) {
      std::filesystem::remove(
          std::filesystem::path(app_data) / "yaze_settings.ini", ec);
    }
  }
};

// Prints a targeted re-run command when any case in a shard fails.
class FailedCaseRerunHint : public ::testing::EmptyTestEventListener {
 public:
  explicit FailedCaseRerunHint(std::string program)
      : program_(std::move(program)) {}

  void OnTestProgramEnd(const ::testing::UnitTest& unit_test) override {
    std::string filter;
    for (int i = 0; i < unit_test.total_test_suite_count(); ++i) {
      const ::testing::TestSuite* suite = unit_test.GetTestSuite(i);
      for (int j = 0; j < suite->total_test_count(); ++j) {
        const ::testing::TestInfo* info = suite->GetTestInfo(j);
        if (!info->should_run() || !info->result()->Failed()) {
          continue;
        }
        if (!filter.empty()) {
          filter += ':';
        }
        filter += std::string(info->test_suite_name()) + "." + info->name();
      }
    }
    if (filter.empty()) {
      return;
    }
    std::cout << "Re-run only the failed cases:\n  " << program_
              << " --gtest_filter='" << filter << "'" << std::endl;
  }

 private:
  std::string program_;
};

// Whole-fixture shard key: keeps all cases of a fixture (including
// parameterized/typed instantiations) in one shard.
inline std::string FixtureKey(const std::string& suite_name) {
  const size_t first = suite_name.find('/');
  if (first == std::string::npos) {
    return suite_name;
  }
  const size_t second = suite_name.find('/', first + 1);
  if (second != std::string::npos) {
    return suite_name.substr(first + 1, second - first - 1);
  }
  const std::string tail = suite_name.substr(first + 1);
  const bool typed = !tail.empty() &&
                     std::all_of(tail.begin(), tail.end(), [](unsigned char c) {
                       return std::isdigit(c) != 0;
                     });
  return typed ? suite_name.substr(0, first) : tail;
}

inline uint32_t Fnv1a(const std::string& text) {
  uint32_t hash = 2166136261u;
  for (const unsigned char c : text) {
    hash = (hash ^ c) * 16777619u;
  }
  return hash;
}

inline int ApplyFixtureShard(int index, int count,
                             const std::string& user_filter) {
  const ::testing::UnitTest& unit_test = *::testing::UnitTest::GetInstance();
  std::unordered_set<std::string> fixtures_here;
  std::string mine;
  std::string others;
  for (int i = 0; i < unit_test.total_test_suite_count(); ++i) {
    const std::string suite = unit_test.GetTestSuite(i)->name();
    const std::string fixture = FixtureKey(suite);
    const bool here = Fnv1a(fixture) % static_cast<uint32_t>(count) ==
                      static_cast<uint32_t>(index);
    if (here) {
      fixtures_here.insert(fixture);
    }
    std::string& patterns = here ? mine : others;
    patterns += (patterns.empty() ? "" : ":") + suite + ".*";
  }

  std::string filter;
  if (user_filter.empty() || user_filter == "*") {
    filter = mine.empty() ? "-*" : mine;
  } else {
    const size_t dash = user_filter.find('-');
    const std::string positive = user_filter.substr(0, dash);
    const std::string negative =
        dash == std::string::npos ? "" : user_filter.substr(dash + 1);
    filter = (positive.empty() ? "*" : positive) + "-" + negative +
             (negative.empty() || others.empty() ? "" : ":") + others;
  }
  ::testing::GTEST_FLAG(filter) = filter;
  return static_cast<int>(fixtures_here.size());
}

class FixtureShardNote : public ::testing::EmptyTestEventListener {
 public:
  FixtureShardNote(int index, int count, int fixtures, std::string user_filter)
      : index_(index),
        count_(count),
        fixtures_(fixtures),
        user_filter_(std::move(user_filter)) {}

  void OnTestProgramStart(const ::testing::UnitTest& unit_test) override {
    ::testing::GTEST_FLAG(filter) = user_filter_;
    std::cout << "Note: yaze test shard " << index_ << " of " << count_
              << " (--shard=" << index_ << "/" << count_ << "): " << fixtures_
              << " fixtures, " << unit_test.test_to_run_count() << " cases."
              << std::endl;
  }

 private:
  int index_;
  int count_;
  int fixtures_;
  std::string user_filter_;
};

inline bool ParseShardSpec(const std::string& arg, int* shard_index,
                           int* shard_count) {
  constexpr const char* kPrefix = "--shard=";
  if (arg.rfind(kPrefix, 0) != 0) {
    return false;
  }
  const std::string spec = arg.substr(8);
  const size_t slash = spec.find('/');
  int index = -1;
  int count = 0;
  const bool parsed =
      slash != std::string::npos &&
      std::from_chars(spec.data(), spec.data() + slash, index).ec ==
          std::errc() &&
      std::from_chars(spec.data() + slash + 1, spec.data() + spec.size(), count)
              .ec == std::errc();
  if (!parsed || count < 1 || index < 0 || index >= count) {
    std::cerr << "Invalid " << arg << "; expected --shard=K/N with 0 <= K < N"
              << std::endl;
    std::exit(2);
  }
  *shard_index = index;
  *shard_count = count;
  return true;
}

}  // namespace yaze::test

#endif  // YAZE_TEST_RUNNER_COMMON_H
