#include <algorithm>
#include <filesystem>
#include <string>

#include "app/editor/system/session/project_manager.h"
#include "core/project.h"
#include "gtest/gtest.h"

namespace yaze::project {
namespace {

TEST(ProjectCapabilityProfileTest, InfersAndAppliesAllThreeTiersAndCustom) {
  core::FeatureFlags::Flags flags;

  ApplyCapabilityTier(ProjectCapabilityTier::kVanilla, &flags);
  EXPECT_EQ(InferCapabilityTier(flags), ProjectCapabilityTier::kVanilla);
  EXPECT_FALSE(flags.overworld.kLoadCustomOverworld);
  EXPECT_FALSE(flags.overworld.kEnableSpecialWorldExpansion);
  EXPECT_FALSE(flags.kEnableExpandedGraphicsSheets);
  EXPECT_FALSE(flags.kEnableExpandedEntrances);
  EXPECT_FALSE(flags.kEnableExpandedTransports);
  EXPECT_FALSE(flags.kEnableCompiledWallKits);

  ApplyCapabilityTier(ProjectCapabilityTier::kZScreamCompatible, &flags);
  EXPECT_EQ(InferCapabilityTier(flags),
            ProjectCapabilityTier::kZScreamCompatible);
  EXPECT_TRUE(flags.overworld.kLoadCustomOverworld);
  EXPECT_FALSE(flags.kEnableExpandedGraphicsSheets);

  ApplyCapabilityTier(ProjectCapabilityTier::kYazeExpanded, &flags);
  EXPECT_EQ(InferCapabilityTier(flags), ProjectCapabilityTier::kYazeExpanded);
  EXPECT_TRUE(flags.overworld.kLoadCustomOverworld);
  EXPECT_TRUE(flags.overworld.kEnableSpecialWorldExpansion);
  EXPECT_TRUE(flags.kEnableExpandedGraphicsSheets);
  EXPECT_TRUE(flags.kEnableExpandedEntrances);
  EXPECT_TRUE(flags.kEnableExpandedTransports);
  EXPECT_TRUE(flags.kEnableCompiledWallKits);
  EXPECT_TRUE(flags.kEnableCustomObjects);

  // Toggling off one modular flag transitions cleanly into Custom tier.
  flags.kEnableExpandedTransports = false;
  EXPECT_EQ(InferCapabilityTier(flags), ProjectCapabilityTier::kCustom);
}

TEST(ProjectCapabilityProfileTest, TemplatesExposeYazeExpandedAlongsideLegacy) {
  const auto core_templates = ProjectManager::GetProjectTemplates();
  const auto has_core = [&](const std::string& name) {
    return std::any_of(core_templates.begin(), core_templates.end(),
                       [&](const auto& t) { return t.name == name; });
  };
  EXPECT_TRUE(has_core("Vanilla ROM Hack"));
  EXPECT_TRUE(has_core("ZSCustomOverworld v3 (Recommended)"));
  EXPECT_TRUE(has_core("Yaze Expanded"));

  const auto zso_templates = editor::ProjectManager::GetZsoTemplates();
  const auto it =
      std::find_if(zso_templates.begin(), zso_templates.end(),
                   [](const auto& t) { return t.name == "Yaze Expanded"; });
  ASSERT_NE(it, zso_templates.end());
  EXPECT_EQ(InferCapabilityTier(it->template_project.feature_flags),
            ProjectCapabilityTier::kYazeExpanded);
}

TEST(ProjectCapabilityProfileTest, PersistsModularFlagsInYazeFileRoundTrip) {
  const auto proj_path =
      std::filesystem::temp_directory_path() / "yaze_test_capability_tier.yaze";
  std::error_code ec;
  std::filesystem::remove(proj_path, ec);

  YazeProject saved;
  saved.name = "Expanded Tier Test";
  saved.filepath = proj_path.string();
  ApplyCapabilityTier(ProjectCapabilityTier::kYazeExpanded,
                      &saved.feature_flags);
  saved.feature_flags.kEnableExpandedEntrances =
      false;  // Verify false persists
  ASSERT_TRUE(saved.Save().ok());

  YazeProject loaded;
  ASSERT_TRUE(loaded.Open(proj_path.string()).ok());
  std::filesystem::remove(proj_path, ec);

  EXPECT_TRUE(loaded.feature_flags.overworld.kLoadCustomOverworld);
  EXPECT_TRUE(loaded.feature_flags.overworld.kEnableSpecialWorldExpansion);
  EXPECT_TRUE(loaded.feature_flags.kEnableExpandedGraphicsSheets);
  EXPECT_FALSE(loaded.feature_flags.kEnableExpandedEntrances);
  EXPECT_TRUE(loaded.feature_flags.kEnableExpandedTransports);
  EXPECT_TRUE(loaded.feature_flags.kEnableCompiledWallKits);
  EXPECT_EQ(InferCapabilityTier(loaded.feature_flags),
            ProjectCapabilityTier::kCustom);
}

}  // namespace
}  // namespace yaze::project
