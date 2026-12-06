#include <gtest/gtest.h>

#include <iostream>
#include <string>

#include "absl/debugging/failure_signal_handler.h"
#include "absl/debugging/symbolize.h"
#include "app/gfx/resource/arena.h"
#include "test_runner_common.h"

namespace {

class HeadlessArenaQueueCleaner : public ::testing::EmptyTestEventListener {
 public:
  void OnTestEnd(const ::testing::TestInfo&) override {
    yaze::gfx::Arena::Get().ClearTextureQueue();
  }
};

}  // namespace

int main(int argc, char* argv[]) {
  absl::InitializeSymbolizer(argv[0]);
  absl::FailureSignalHandlerOptions signal_options;
  absl::InstallFailureSignalHandler(signal_options);

  ::testing::InitGoogleTest(&argc, argv);

  int shard_index = 0;
  int shard_count = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      std::cout << "YAZE Headless Test Runner\n\n"
                << "Usage: <binary> [--shard=K/N] [--gtest_filter=...]\n"
                << std::endl;
      return 0;
    }
    if (yaze::test::ParseShardSpec(arg, &shard_index, &shard_count)) {
      continue;
    }
    if ((arg == "--rom" || arg == "--rom-path") && i + 1 < argc) {
      yaze::test::SetTestEnv("YAZE_TEST_ROM_PATH", argv[++i]);
    } else if (arg.rfind("--rom=", 0) == 0) {
      yaze::test::SetTestEnv("YAZE_TEST_ROM_PATH", arg.substr(6).c_str());
    } else if (arg.rfind("--rom-path=", 0) == 0) {
      yaze::test::SetTestEnv("YAZE_TEST_ROM_PATH", arg.substr(11).c_str());
    } else if (arg.rfind("--rom-oos=", 0) == 0) {
      yaze::test::SetTestEnv("YAZE_TEST_ROM_OOS", arg.substr(10).c_str());
    } else if (arg == "--skip-rom-tests") {
      yaze::test::SetTestEnv("YAZE_SKIP_ROM_TESTS", "1");
    }
  }

  yaze::test::SetupIsolatedAppDataDir();

  auto& listeners = ::testing::UnitTest::GetInstance()->listeners();
  listeners.Append(new HeadlessArenaQueueCleaner());
  listeners.Append(new yaze::test::IsolatedSettingsResetter());
  listeners.Append(new yaze::test::FailedCaseRerunHint(argv[0]));

  if (shard_count > 1) {
    const std::string user_filter = ::testing::GTEST_FLAG(filter);
    const int fixtures =
        yaze::test::ApplyFixtureShard(shard_index, shard_count, user_filter);
    listeners.Append(new yaze::test::FixtureShardNote(shard_index, shard_count,
                                                      fixtures, user_filter));
  }

  return RUN_ALL_TESTS();
}
