#include "util/flag.h"

#include <cstdlib>
#include <string>
#include <vector>

#include "app/startup_flags.h"
#include "gtest/gtest.h"

namespace yaze {
namespace util {
namespace {

#if GTEST_HAS_DEATH_TEST
// Default mode: an unrecognized flag stays fatal. Headless, service and
// scripted runs depend on this to fail loudly on a typo.
TEST(FlagParserTest, UnknownFlagExitsByDefault) {
  const std::string saved_style = GTEST_FLAG_GET(death_test_style);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  auto parse_unknown_flag = []() {
    FlagRegistry registry;
    registry.RegisterFlag<bool>("--known", false, "");
    std::vector<std::string> tokens = {"yaze", "--bogus_flag=1"};
    FlagParser(&registry).Parse(&tokens);
    std::_Exit(0);
  };
  EXPECT_EXIT(parse_unknown_flag(), ::testing::ExitedWithCode(EXIT_FAILURE),
              "Unrecognized flag: --bogus_flag");
  GTEST_FLAG_SET(death_test_style, saved_style);
}
#endif

// GUI mode: a launcher newer than the build (2026-12-06, the Dev launcher
// passed --follow_agent_rom_updates to builds without it) must not stop the
// editor from opening.
TEST(FlagParserTest, IgnoreUnknownFlagsWarnsAndKeepsParsing) {
  FlagRegistry registry;
  auto* known = registry.RegisterFlag<bool>("--known", false, "");
  auto* rom = registry.RegisterFlag<std::string>("--rom_file", "", "");
  std::vector<std::string> tokens = {"yaze",           "--bogus_flag=1",
                                     "--known",        "--other_bogus",
                                     "dropped-value",  "--rom_file=a.sfc",
                                     "positional.sfc", "--trailing_bogus"};
  FlagParserOptions options;
  options.ignore_unknown_flags = true;
  FlagParser parser(&registry, options);

  testing::internal::CaptureStderr();
  parser.Parse(&tokens);
  const std::string err = testing::internal::GetCapturedStderr();

  EXPECT_TRUE(known->Get());
  EXPECT_EQ(rom->Get(), "a.sfc");
  EXPECT_EQ(parser.ignored_flags(),
            (std::vector<std::string>{"--bogus_flag", "--other_bogus",
                                      "--trailing_bogus"}));
  // An unknown flag takes the next non-flag token as its value, as a known
  // flag would.
  EXPECT_EQ(tokens, (std::vector<std::string>{"yaze", "positional.sfc"}));
  EXPECT_NE(err.find("Ignoring unrecognized flag: --bogus_flag (value \"1\")"),
            std::string::npos)
      << err;
  EXPECT_NE(err.find("Ignoring unrecognized flag: --other_bogus (value "
                     "\"dropped-value\")"),
            std::string::npos)
      << err;
  // A bare flag reports no value.
  EXPECT_NE(err.find("Ignoring unrecognized flag: --trailing_bogus; this yaze "
                     "build does not define it"),
            std::string::npos)
      << err;
}

TEST(FlagParserTest, KnownFlagsLeaveIgnoredListEmpty) {
  FlagRegistry registry;
  registry.RegisterFlag<int>("--count", 0, "");
  std::vector<std::string> tokens = {"yaze", "--count=3"};
  FlagParserOptions options;
  options.ignore_unknown_flags = true;
  FlagParser parser(&registry, options);
  parser.Parse(&tokens);
  EXPECT_TRUE(parser.ignored_flags().empty());
}

TEST(IsScriptedLaunchTest, GuiLaunchesAreNotScripted) {
  EXPECT_FALSE(IsScriptedLaunch({}));
  EXPECT_FALSE(IsScriptedLaunch({"--rom_file=Oracle.yazeproj"}));
  EXPECT_FALSE(IsScriptedLaunch({"--follow_agent_rom_updates=true"}));
  EXPECT_FALSE(IsScriptedLaunch({"--headless=false"}));
  EXPECT_FALSE(IsScriptedLaunch({"--headless", "0"}));
  EXPECT_FALSE(IsScriptedLaunch({"--service=off", "--server=no"}));
  EXPECT_FALSE(IsScriptedLaunch({"-psn_0_12345"}));
}

TEST(IsScriptedLaunchTest, HeadlessServiceServerAndExportAreScripted) {
  EXPECT_TRUE(IsScriptedLaunch({"--headless"}));
  EXPECT_TRUE(IsScriptedLaunch({"--headless=true"}));
  EXPECT_TRUE(IsScriptedLaunch({"--bogus", "--headless", "--rom_file=x"}));
  EXPECT_TRUE(IsScriptedLaunch({"--service"}));
  EXPECT_TRUE(IsScriptedLaunch({"--server=1"}));
  EXPECT_TRUE(IsScriptedLaunch({"--export_symbols_fast"}));
  EXPECT_TRUE(IsScriptedLaunch({"--export_symbols=out.mlb"}));
  EXPECT_TRUE(IsScriptedLaunch({"--export_symbols", "out.mlb"}));
}

}  // namespace
}  // namespace util
}  // namespace yaze
