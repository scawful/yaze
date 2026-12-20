#include "app/editor/menu/run_freshness.h"
#include "app/editor/system/session/oracle_run.h"

#include <gtest/gtest.h>

namespace yaze::editor::run_freshness {
TEST(RunFreshnessTest, OnlyVerifiedSavedEditsShowIncluded) {
  for (int n = 0; n < 64; ++n) {
    SCOPED_TRACE(n);
    const auto status = Describe("v0.9.0-b109", n & 1, n & 2, n & 4, n & 8,
                                 n & 16, n & 32 ? "blocked" : "");
    // Clean, idle, output present, both identities match, Run allowed.
    EXPECT_EQ(status.included, n == (8 | 16));
    EXPECT_FALSE(status.detail.empty());
    if (status.included)
      EXPECT_EQ(status.label, "Run b109  |  Edits included");
  }
}

TEST(RunFreshnessTest, ReadsMovedMessageAndRejectsBadCommandLength) {
  std::string rom(0x100000, 0);
  rom[0x7536B + 0x75] = 1;
  rom[0x7536B + 0x67] = 2;
  rom.replace(0xE0000, 199, std::string(199, 0x7F));
  // Command argument 0x7F must not be mistaken for a message terminator.
  rom.replace(0xE0000 + 199, 18,
              "\x67\x7F\x75\x88\x88\x88\x2F\x34\x41\x3D\x41\x34\x40\x1B\x35\x34"
              "\x3D\x76",
              18);
  EXPECT_EQ(ReadVersion(rom), "v0.9.0-b109");
  rom[0x7536B + 0x67] = 0;
  EXPECT_TRUE(ReadVersion(rom).empty());
  EXPECT_TRUE(ReadVersion("").empty());
}
}  // namespace yaze::editor::run_freshness

namespace yaze::editor::oracle_run {
TEST(OracleRunTest, ThreeWayTiles) {
  for (uint16_t base : {0, 1, 2}) {
    for (uint16_t mine : {0, 1, 2}) {
      for (uint16_t disk : {0, 1, 2}) {
        const auto choice = ResolveCell(base, mine, disk);
        if (mine != base && disk != base && mine != disk)
          EXPECT_EQ(choice, Cell::kConflict);
        else if (disk != base && mine == base)
          EXPECT_EQ(choice, Cell::kIncoming);
        else
          EXPECT_EQ(choice, Cell::kLocal);
      }
    }
  }
}

TEST(OracleRunTest, OnlyLaunchOnceAfterOwnSuccessfulAttempt) {
  int owner, other;
  const Intent click{&owner, 7, "project", 42};
  auto request = click;
  request.Observe(&owner, 7, "project");
  EXPECT_FALSE(request.Take(41, true));
  EXPECT_TRUE(request.Take(42, true));
  EXPECT_FALSE(request.Take(42, true));
  request = click;
  EXPECT_FALSE(request.Take(42, false));
  EXPECT_FALSE(request.Take(42, true));
  request = click;
  request.Observe(&other, 7, "project");
  EXPECT_FALSE(request.Take(42, true));
  request = click;
  request.Observe(&owner, 8, "project");
  EXPECT_FALSE(request.Take(42, true));
  request = click;
  request.Observe(&owner, 7, "other");
  EXPECT_FALSE(request.Take(42, true));
}

TEST(OracleRunTest, RemoteAndCompletionCannotAutosaveOrBuildAgain) {
  EXPECT_FALSE(strict);
  {
    StrictRun completion;
    {
      StrictRun remote;
      EXPECT_TRUE(strict);
    }
    EXPECT_TRUE(strict);
  }
  EXPECT_FALSE(strict);
}
}  // namespace yaze::editor::oracle_run
