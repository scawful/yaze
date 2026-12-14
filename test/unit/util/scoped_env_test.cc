#include "test_utils/scoped_env.h"

#include <optional>
#include <string>

#include <gtest/gtest.h>

namespace yaze::test {
namespace {

constexpr char kTestEnvVar[] = "YAZE_SCOPED_ENV_UNIT_TEST_VAR";

TEST(ScopedEnvTest, RestoresPreviouslySetVariable) {
  ScopedEnvVar baseline(kTestEnvVar, "initial-value");
  ASSERT_TRUE(baseline.ok());
  ASSERT_EQ(GetEnv(kTestEnvVar), "initial-value");

  {
    ScopedEnvVar override_var(kTestEnvVar, "override-value");
    ASSERT_TRUE(override_var.ok());
    EXPECT_EQ(override_var.original(), "initial-value");
    EXPECT_EQ(GetEnv(kTestEnvVar), "override-value");
  }
  EXPECT_EQ(GetEnv(kTestEnvVar), "initial-value");

  {
    ScopedEnvVar cleared(kTestEnvVar, std::nullopt);
    ASSERT_TRUE(cleared.ok());
    EXPECT_EQ(cleared.original(), "initial-value");
    EXPECT_EQ(GetEnv(kTestEnvVar), std::nullopt);
  }
  EXPECT_EQ(GetEnv(kTestEnvVar), "initial-value");
}

TEST(ScopedEnvTest, RestoresPreviouslyUnsetVariable) {
  auto baseline = ScopedEnvVar::Cleared(kTestEnvVar);
  ASSERT_TRUE(baseline.ok());
  ASSERT_EQ(GetEnv(kTestEnvVar), std::nullopt);

  {
    ScopedEnvVar temp_var(kTestEnvVar, "temporary-value");
    ASSERT_TRUE(temp_var.ok());
    EXPECT_EQ(temp_var.original(), std::nullopt);
    EXPECT_EQ(GetEnv(kTestEnvVar), "temporary-value");
  }
  EXPECT_EQ(GetEnv(kTestEnvVar), std::nullopt);

  {
    auto still_unset = ScopedEnvVar::Cleared(kTestEnvVar);
    ASSERT_TRUE(still_unset.ok());
    EXPECT_EQ(still_unset.original(), std::nullopt);
    EXPECT_EQ(GetEnv(kTestEnvVar), std::nullopt);
  }
  EXPECT_EQ(GetEnv(kTestEnvVar), std::nullopt);
}

TEST(ScopedEnvTest, NestedGuardsRestoreInReverseOrder) {
  ScopedEnvVar baseline(kTestEnvVar, "outer-base");
  ASSERT_TRUE(baseline.ok());

  {
    ScopedEnvVar level1(kTestEnvVar, "level-1");
    ASSERT_TRUE(level1.ok());
    EXPECT_EQ(GetEnv(kTestEnvVar), "level-1");
    {
      ScopedEnvVar level2(kTestEnvVar, "level-2");
      ASSERT_TRUE(level2.ok());
      EXPECT_EQ(GetEnv(kTestEnvVar), "level-2");
      {
        auto level3 = ScopedEnvVar::Cleared(kTestEnvVar);
        ASSERT_TRUE(level3.ok());
        EXPECT_EQ(GetEnv(kTestEnvVar), std::nullopt);
      }
      EXPECT_EQ(GetEnv(kTestEnvVar), "level-2");
    }
    EXPECT_EQ(GetEnv(kTestEnvVar), "level-1");
  }
  EXPECT_EQ(GetEnv(kTestEnvVar), "outer-base");

  {
    auto unset_base = ScopedEnvVar::Cleared(kTestEnvVar);
    ASSERT_EQ(GetEnv(kTestEnvVar), std::nullopt);
    {
      ScopedEnvVar inner_a(kTestEnvVar, "nested-a");
      EXPECT_EQ(GetEnv(kTestEnvVar), "nested-a");
      {
        ScopedEnvVar inner_b(kTestEnvVar, "nested-b");
        EXPECT_EQ(GetEnv(kTestEnvVar), "nested-b");
      }
      EXPECT_EQ(GetEnv(kTestEnvVar), "nested-a");
    }
    EXPECT_EQ(GetEnv(kTestEnvVar), std::nullopt);
  }
  EXPECT_EQ(GetEnv(kTestEnvVar), "outer-base");
}

TEST(ScopedEnvTest, PreserveAndExplicitMutationsRestoreOriginal) {
  ScopedEnvVar baseline(kTestEnvVar, "original");
  ASSERT_TRUE(baseline.ok());

  {
    auto guard = ScopedEnvVar::Preserve(kTestEnvVar);
    EXPECT_EQ(GetEnv(kTestEnvVar), "original");
    EXPECT_EQ(guard.Set("mutated"), 0);
    EXPECT_EQ(GetEnv(kTestEnvVar), "mutated");
    EXPECT_EQ(guard.Unset(), 0);
    EXPECT_EQ(GetEnv(kTestEnvVar), std::nullopt);
    EXPECT_EQ(guard.Restore(), 0);
    EXPECT_EQ(GetEnv(kTestEnvVar), "original");
    EXPECT_EQ(guard.Restore(), 0);
    EXPECT_EQ(guard.Set("rearmed"), 0);
    EXPECT_EQ(GetEnv(kTestEnvVar), "rearmed");
  }
  EXPECT_EQ(GetEnv(kTestEnvVar), "original");

  {
    auto guard = ScopedEnvVar::Preserve(kTestEnvVar);
    ASSERT_EQ(SetEnv(kTestEnvVar, "external-mutation"), 0);
    EXPECT_EQ(GetEnv(kTestEnvVar), "external-mutation");
  }
  EXPECT_EQ(GetEnv(kTestEnvVar), "original");
}

}  // namespace
}  // namespace yaze::test
