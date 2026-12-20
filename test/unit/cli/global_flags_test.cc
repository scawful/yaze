#include "cli/global_flags.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/flags/reflection.h"
#include "absl/status/status.h"
#include "util/build_identity.h"

ABSL_DECLARE_FLAG(std::string, rom);
ABSL_DECLARE_FLAG(bool, quiet);
ABSL_DECLARE_FLAG(std::string, ai_provider);
ABSL_DECLARE_FLAG(std::string, gemini_api_key);
ABSL_DECLARE_FLAG(std::string, openai_base_url);
ABSL_DECLARE_FLAG(bool, use_function_calling);

namespace yaze::cli {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

class GlobalFlagsTest : public ::testing::Test {
 protected:
  static absl::StatusOr<GlobalOptions> Parse(std::vector<std::string> args) {
    return ParseGlobalFlags(args);
  }

 private:
  absl::FlagSaver flag_saver_;
};

TEST_F(GlobalFlagsTest, SinglePathOnlyInspectsTheNamedFile) {
  auto project = Parse({"My Game.yazeproj/"});
  ASSERT_TRUE(project.ok()) << project.status();
  EXPECT_THAT(project->positional,
              ElementsAre("project-bundle-verify",
                          "--project=My Game.yazeproj/", "--check-rom-hash"));
  auto rom = Parse({"My Game.SFC"});
  ASSERT_TRUE(rom.ok()) << rom.status();
  EXPECT_THAT(rom->positional, ElementsAre("rom-info"));
  EXPECT_EQ(absl::GetFlag(FLAGS_rom), "My Game.SFC");
  auto command = Parse({"game.sfc", "--write"});
  ASSERT_TRUE(command.ok());
  EXPECT_THAT(command->positional, ElementsAre("game.sfc", "--write"));
}

TEST_F(GlobalFlagsTest, ForwardsCommandAndCommandSpecificFlags) {
  const std::string rom_before = absl::GetFlag(FLAGS_rom);

  auto options = Parse({"rom-diff", "--rom_a=a.sfc", "--format=json"});

  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_THAT(options->positional,
              ElementsAre("rom-diff", "--rom_a=a.sfc", "--format=json"));
  EXPECT_EQ(absl::GetFlag(FLAGS_rom), rom_before);
}

TEST_F(GlobalFlagsTest, ConsumesGlobalFlagsAnywhere) {
  auto options =
      Parse({"--rom=base.sfc", "dungeon-list", "--ai-provider", "mock", "-q"});

  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_THAT(options->positional, ElementsAre("dungeon-list"));
  EXPECT_EQ(absl::GetFlag(FLAGS_rom), "base.sfc");
  EXPECT_EQ(absl::GetFlag(FLAGS_ai_provider), "mock");
  EXPECT_TRUE(absl::GetFlag(FLAGS_quiet));
}

TEST_F(GlobalFlagsTest, DashAndUnderscoreSpellingsAreEquivalent) {
  auto options = Parse({"--ai_provider=gemini", "--gemini-api-key", "key"});

  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_THAT(options->positional, IsEmpty());
  EXPECT_EQ(absl::GetFlag(FLAGS_ai_provider), "gemini");
  EXPECT_EQ(absl::GetFlag(FLAGS_gemini_api_key), "key");
}

TEST_F(GlobalFlagsTest, DocumentedOpenAiBaseUrlIsGlobal) {
  auto options =
      Parse({"agent", "simple-chat", "--openai-base-url=http://localhost:1"});

  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_THAT(options->positional, ElementsAre("agent", "simple-chat"));
  EXPECT_EQ(absl::GetFlag(FLAGS_openai_base_url), "http://localhost:1");
}

TEST_F(GlobalFlagsTest, BareBoolFlagTakesOnlyALiteralValue) {
  auto explicit_value = Parse({"--use_function_calling", "false", "agent"});
  ASSERT_TRUE(explicit_value.ok()) << explicit_value.status();
  EXPECT_FALSE(absl::GetFlag(FLAGS_use_function_calling));
  EXPECT_THAT(explicit_value->positional, ElementsAre("agent"));

  auto bare = Parse({"--use-function-calling", "agent"});
  ASSERT_TRUE(bare.ok()) << bare.status();
  EXPECT_TRUE(absl::GetFlag(FLAGS_use_function_calling));
  EXPECT_THAT(bare->positional, ElementsAre("agent"));
}

TEST_F(GlobalFlagsTest, RejectsInvalidValues) {
  auto options = Parse({"--quiet=maybe"});

  EXPECT_EQ(options.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(options.status().message(), HasSubstr("--quiet"));
}

TEST_F(GlobalFlagsTest, RequiresValueForStringFlag) {
  auto options = Parse({"rom-info", "--rom"});

  EXPECT_EQ(options.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(options.status().message(), "--rom flag requires a value");
}

TEST_F(GlobalFlagsTest, DoubleDashForwardsEverythingAfterIt) {
  const std::string rom_before = absl::GetFlag(FLAGS_rom);

  auto options = Parse({"rom-info", "--", "--rom=x.sfc", "--help"});

  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_THAT(options->positional,
              ElementsAre("rom-info", "--rom=x.sfc", "--help"));
  EXPECT_FALSE(options->show_help);
  EXPECT_EQ(absl::GetFlag(FLAGS_rom), rom_before);
}

TEST_F(GlobalFlagsTest, ParsesHelpForms) {
  auto bare = Parse({"rom-info", "-h"});
  ASSERT_TRUE(bare.ok());
  EXPECT_TRUE(bare->show_help);
  EXPECT_THAT(bare->positional, ElementsAre("rom-info"));

  auto targeted = Parse({"--help", "dungeon"});
  ASSERT_TRUE(targeted.ok());
  EXPECT_EQ(targeted->help_target, "dungeon");
  EXPECT_FALSE(targeted->show_help);

  auto assigned = Parse({"--help=rom-read"});
  ASSERT_TRUE(assigned.ok());
  EXPECT_EQ(assigned->help_target, "rom-read");

  auto followed_by_flag = Parse({"--help", "--rom=x.sfc"});
  ASSERT_TRUE(followed_by_flag.ok());
  EXPECT_TRUE(followed_by_flag->show_help);
  EXPECT_FALSE(followed_by_flag->help_target.has_value());
}

TEST_F(GlobalFlagsTest, ParsesActionFlags) {
  auto options = Parse({"-v", "--list", "--export_schemas", "--selftest"});

  ASSERT_TRUE(options.ok());
  EXPECT_TRUE(options->show_version);
  EXPECT_TRUE(options->list_commands);
  EXPECT_TRUE(options->export_schemas);
  EXPECT_FALSE(options->export_editor_control_schema);
  EXPECT_TRUE(options->self_test);
  EXPECT_THAT(options->positional, IsEmpty());
}

TEST_F(GlobalFlagsTest, ParsesEditorControlSchemaFlagSeparately) {
  auto options = Parse({"--export-editor-control-schema"});

  ASSERT_TRUE(options.ok());
  EXPECT_TRUE(options->export_editor_control_schema);
  EXPECT_FALSE(options->export_schemas);
  EXPECT_THAT(options->positional, IsEmpty());
}

TEST_F(GlobalFlagsTest, RejectsRemovedTuiFlag) {
  EXPECT_EQ(Parse({"--tui"}).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(GlobalFlagsTest, ForwardsGlobalFlagThatIsNotLinked) {
  if (absl::FindCommandLineFlag("http_port") != nullptr) {
    GTEST_SKIP() << "HTTP API flags are linked into this binary";
  }

  auto options = Parse({"--http-port=8080", "rom-info"});

  ASSERT_TRUE(options.ok()) << options.status();
  EXPECT_THAT(options->positional, ElementsAre("--http-port=8080", "rom-info"));
}

struct ScopedBuildTestDir {
  std::filesystem::path path;
  explicit ScopedBuildTestDir(const std::string& tag) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           ("yaze_build_id_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
  }
  ~ScopedBuildTestDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

TEST(BuildIdentityTest, FormatsSummaryWithBuildInfoAndEnvChannelFallback) {
  ScopedBuildTestDir tmp("info");
  const auto bundle_bin = tmp.path / "yaze.app" / "Contents" / "MacOS" / "yaze";
  std::filesystem::create_directories(bundle_bin.parent_path());
  {
    std::ofstream bin(bundle_bin, std::ios::binary);
    bin << "stub";
  }
  const auto build_info = tmp.path / "BUILD_INFO.txt";
  {
    std::ofstream info(build_info, std::ios::binary);
    info << "commit=abcdef1234567890\n"
         << "build_preset=mac-main\n"
         << "branch=master\n"
         << "staged_at=2026-11-27T01:02:03Z\n";
  }

  util::BuildIdentityOptions opts;
  opts.executable_path = bundle_bin;
  const util::BuildIdentity id = util::ResolveBuildIdentity(opts);
  EXPECT_FALSE(id.version.empty());
  EXPECT_FALSE(id.git_sha.empty());
  EXPECT_FALSE(id.built_at.empty());
  EXPECT_EQ(id.build_info_path, build_info.string());
  EXPECT_EQ(id.branch, "master");

  const std::string summary = id.FormatSummary();
  EXPECT_NE(summary.find(id.version + "+g" + id.git_sha), std::string::npos);
  EXPECT_NE(summary.find(id.channel), std::string::npos);
  EXPECT_NE(summary.find(id.built_at), std::string::npos);

  opts.env_channel = "nightly-override";
  const util::BuildIdentity overridden = util::ResolveBuildIdentity(opts);
  EXPECT_EQ(overridden.channel, "nightly-override");
  EXPECT_NE(overridden.FormatChip().find("nightly-override"),
            std::string::npos);
}

TEST(BuildIdentityTest, ReadsChangesTxtFromBundleResourcesAndFallsBack) {
  ScopedBuildTestDir tmp("changes");
  const auto resources_dir = tmp.path / "yaze.app" / "Contents" / "Resources";
  const auto exe_path = tmp.path / "yaze.app" / "Contents" / "MacOS" / "yaze";
  std::filesystem::create_directories(resources_dir);
  std::filesystem::create_directories(exe_path.parent_path());
  {
    std::ofstream notes(resources_dir / "CHANGES.txt", std::ios::binary);
    notes << "- Added live gateway reload\r\n- Surfaced build identity\r\n";
  }

  util::BuildIdentityOptions opts;
  opts.executable_path = exe_path;
  const util::BuildChangelog found = util::ReadBuildChangelog(opts);
  EXPECT_TRUE(found.found);
  EXPECT_EQ(found.source_path, (resources_dir / "CHANGES.txt").string());
  EXPECT_NE(found.text.find("Added live gateway reload"), std::string::npos);
  EXPECT_EQ(found.text.find('\r'), std::string::npos);

  ScopedBuildTestDir empty_tmp("no_changes");
  util::BuildIdentityOptions missing_opts;
  missing_opts.executable_path = empty_tmp.path / "bin" / "yaze";
  const util::BuildChangelog fallback = util::ReadBuildChangelog(missing_opts);
  EXPECT_FALSE(fallback.found);
  EXPECT_NE(fallback.text.find("No CHANGES.txt notes file was bundled"),
            std::string::npos);
}

}  // namespace
}  // namespace yaze::cli
