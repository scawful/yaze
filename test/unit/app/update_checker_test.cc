#include "app/net/update_checker.h"

#include <gtest/gtest.h>

namespace yaze::net {
namespace {

TEST(UpdateCheckerTest, ComparesSemVerAndPrereleases) {
  EXPECT_LT(CompareReleaseVersions("0.8.0", "0.9.0"), 0);
  EXPECT_GT(CompareReleaseVersions("0.9.1", "0.9.0"), 0);
  EXPECT_EQ(CompareReleaseVersions("v0.9.0", "0.9.0"), 0);
  EXPECT_EQ(CompareReleaseVersions("0.9.0+g1234567", "0.9.0"), 0);

  // Prerelease precedes stable; prerelease identifiers compare properly.
  EXPECT_LT(CompareReleaseVersions("0.9.0-beta.1", "0.9.0"), 0);
  EXPECT_LT(CompareReleaseVersions("0.9.0-beta.2", "0.9.0-beta.10"), 0);
  EXPECT_LT(CompareReleaseVersions("0.9.0-beta.10", "0.9.0-rc.1"), 0);
  EXPECT_LT(CompareReleaseVersions("0.9.0", "0.9.1-dev.1"), 0);
}

TEST(UpdateCheckerTest, ParsesGitHubReleasesRespectingChannelAndPlatform) {
  constexpr char kPayload[] = R"json([
    {
      "tag_name": "v0.9.1-dev.20261220",
      "name": "Yaze v0.9.1 Dev Preview",
      "draft": false,
      "prerelease": true,
      "html_url": "https://github.com/scawful/yaze/releases/tag/v0.9.1-dev.20261220",
      "body": "Preview changes",
      "assets": [
        {"name": "yaze-0.9.1-dev.20261220-macos.dmg", "browser_download_url": "https://example.invalid/dev.dmg"},
        {"name": "yaze-0.9.1-dev.20261220-windows-x64.exe", "browser_download_url": "https://example.invalid/dev.exe"},
        {"name": "yaze-0.9.1-dev.20261220-Linux.deb", "browser_download_url": "https://example.invalid/dev.deb"}
      ]
    },
    {
      "tag_name": "v0.9.0",
      "name": "Yaze v0.9.0",
      "draft": false,
      "prerelease": false,
      "html_url": "https://github.com/scawful/yaze/releases/tag/v0.9.0",
      "body": "Stable release",
      "assets": [
        {"name": "yaze-0.9.0-macos.dmg", "browser_download_url": "https://example.invalid/stable.dmg"},
        {"name": "yaze-0.9.0-windows-x64.zip", "browser_download_url": "https://example.invalid/stable.zip"}
      ]
    },
    {
      "tag_name": "v0.9.2",
      "name": "Unpublished Draft",
      "draft": true,
      "prerelease": false,
      "html_url": "https://github.com/scawful/yaze/releases/tag/v0.9.2",
      "assets": []
    }
  ])json";

  // Stable-only skips prerelease and draft.
  auto stable_or = ParseGitHubReleasesJson(
      kPayload, "0.9.0", /*include_prereleases=*/false, "macos");
  ASSERT_TRUE(stable_or.ok()) << stable_or.status();
  EXPECT_EQ(stable_or->tag_name, "v0.9.0");
  EXPECT_FALSE(stable_or->update_available);
  EXPECT_EQ(stable_or->platform_asset_name, "yaze-0.9.0-macos.dmg");

  // Including prereleases selects v0.9.1-dev.20261220 and matches Windows .exe.
  auto pre_or = ParseGitHubReleasesJson(
      kPayload, "0.9.0", /*include_prereleases=*/true, "windows");
  ASSERT_TRUE(pre_or.ok()) << pre_or.status();
  EXPECT_EQ(pre_or->tag_name, "v0.9.1-dev.20261220");
  EXPECT_TRUE(pre_or->is_prerelease);
  EXPECT_TRUE(pre_or->update_available);
  EXPECT_EQ(pre_or->platform_asset_name,
            "yaze-0.9.1-dev.20261220-windows-x64.exe");
}

}  // namespace
}  // namespace yaze::net
