#include "zelda3/screen/dungeon_map_labels.h"

#include "gtest/gtest.h"

namespace yaze::zelda3 {
namespace {

TEST(DungeonMapLabelsTest, DefaultsMatchOracleSlots) {
  EXPECT_EQ(ResolveDungeonMapSlotLabel(0), "SOC Shrine of Courage");
  EXPECT_EQ(ResolveDungeonMapSlotLabel(6), "D1 Mushroom Grotto");
  EXPECT_EQ(ResolveDungeonMapSlotLabel(11), "D4 Zora Temple");
  EXPECT_EQ(ResolveDungeonMapSlotLabel(13), "FOS Fortress of Secrets");
  EXPECT_EQ(ResolveDungeonMapSlotLabel(1), "Unused (vanilla Hyrule Castle)");
  EXPECT_EQ(ResolveDungeonMapSlotLabel(4), "Unused (vanilla Tower of Hera)");

  const auto& d4 = GetDungeonMapSlotInfo(11);
  EXPECT_STREQ(d4.registry_id, "D4");
  EXPECT_EQ(d4.dungeon_id_040c, 0x16);
  EXPECT_TRUE(d4.used);

  EXPECT_NE(FormatDungeonMapSlotIdentity(11).find("D4"), std::string::npos);
  EXPECT_NE(FormatDungeonMapSlotIdentity(11).find("$040C=$16"),
            std::string::npos);
  EXPECT_NE(FormatDungeonMapSlotIdentity(1).find("unused"), std::string::npos);
}

TEST(DungeonMapLabelsTest, RegistryOverridesDefaultName) {
  core::ProjectRegistry registry;
  core::DungeonEntry entry;
  entry.id = "D4";
  entry.name = "Custom Zora Name";
  registry.dungeons.push_back(entry);

  EXPECT_EQ(ResolveDungeonMapSlotLabel(11, &registry), "D4 Custom Zora Name");
  // Unrelated slots keep defaults.
  EXPECT_EQ(ResolveDungeonMapSlotLabel(6, &registry), "D1 Mushroom Grotto");
}

TEST(DungeonMapLabelsTest, ResolveAllFourteenLabels) {
  const auto labels = ResolveDungeonMapSlotLabels(nullptr);
  ASSERT_EQ(labels.size(), 14u);
  EXPECT_EQ(labels[0], "SOC Shrine of Courage");
  EXPECT_EQ(labels[13], "FOS Fortress of Secrets");
}

}  // namespace
}  // namespace yaze::zelda3
