#include "app/editor/menu/run_freshness.h"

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
