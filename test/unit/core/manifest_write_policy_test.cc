#include "core/manifest_write_policy.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "core/hack_manifest.h"
#include "core/project.h"

namespace yaze::core {
namespace {

// One hook region at SNES $008000-$008004, which is PC 0x000000-0x000004.
HackManifest MakeManifest(const std::string& hack_name) {
  const std::string json = R"json({
  "manifest_version": 2,
  "hack_name": ")json" + hack_name +
                           R"json(",
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      {"start":"0x008000","end":"0x008004","size":4,"hook_count":1,"module":"Core"}
    ]
  }
})json";
  HackManifest manifest;
  const auto status = manifest.LoadFromString(json);
  EXPECT_TRUE(status.ok()) << status;
  return manifest;
}

TEST(ManifestWritePolicyTest, BlockPolicyRefusesProtectedWrite) {
  const HackManifest manifest = MakeManifest("Test Hack");

  const auto decision = EvaluateManifestWrites(
      manifest, project::RomWritePolicy::kBlock, {{0x000000, 0x000002}});

  EXPECT_TRUE(decision.has_conflicts());
  EXPECT_TRUE(decision.blocked());
  EXPECT_FALSE(decision.warns());
  EXPECT_TRUE(absl::StrContains(FormatWriteConflict(decision.conflicts.front()),
                                "(Module: Core)"));
}

TEST(ManifestWritePolicyTest, WarnAndAllowPoliciesDoNotBlock) {
  const HackManifest manifest = MakeManifest("Test Hack");

  const auto warn = EvaluateManifestWrites(
      manifest, project::RomWritePolicy::kWarn, {{0x000000, 0x000002}});
  const auto allow = EvaluateManifestWrites(
      manifest, project::RomWritePolicy::kAllow, {{0x000000, 0x000002}});

  EXPECT_TRUE(warn.warns());
  EXPECT_FALSE(warn.blocked());
  EXPECT_TRUE(allow.has_conflicts());
  EXPECT_FALSE(allow.warns());
  EXPECT_FALSE(allow.blocked());
}

TEST(ManifestWritePolicyTest, UnownedRangeAndUnloadedManifestHaveNoConflicts) {
  const HackManifest manifest = MakeManifest("Test Hack");
  const HackManifest unloaded;

  EXPECT_FALSE(EvaluateManifestWrites(manifest, project::RomWritePolicy::kBlock,
                                      {{0x000100, 0x000104}})
                   .has_conflicts());
  EXPECT_FALSE(EvaluateManifestWrites(unloaded, project::RomWritePolicy::kBlock,
                                      {{0x000000, 0x000002}})
                   .has_conflicts());
}

TEST(ManifestWritePolicyTest, SummaryCountsConflictsPastTheLimit) {
  std::vector<WriteConflict> conflicts;
  for (uint32_t i = 0; i < 4; ++i) {
    conflicts.push_back({0x008000 + i, AddressOwnership::kHookPatched, ""});
  }

  const std::string summary = FormatWriteConflictSummary(conflicts, 3);

  EXPECT_TRUE(absl::StartsWith(summary, "$008000 ("));
  EXPECT_TRUE(absl::EndsWith(summary, "(+1 more)"));
  EXPECT_EQ(FormatWriteConflictSummary({}, 3), "");
}

TEST(ManifestWritePolicyTest, OracleBlockPolicyRefusesExpandedMessageRomWrite) {
  project::YazeProject oracle;
  oracle.hack_manifest = MakeManifest("oracle of secrets (dev)");
  oracle.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project::YazeProject oracle_warn = oracle;
  oracle_warn.rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project::YazeProject other;
  other.hack_manifest = MakeManifest("Another Hack");
  other.rom_metadata.write_policy = project::RomWritePolicy::kBlock;

  EXPECT_TRUE(RefusesExpandedMessageRomWrite(oracle));
  EXPECT_FALSE(RefusesExpandedMessageRomWrite(oracle_warn));
  EXPECT_FALSE(RefusesExpandedMessageRomWrite(other));
}

}  // namespace
}  // namespace yaze::core
