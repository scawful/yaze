#include "zelda3/resource_labels.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/dungeon/room_object_labels.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::zelda3 {

class ResourceLabelsTest : public ::testing::Test {
 protected:
  ResourceLabelProvider::ProjectLabels project_labels_;
  core::HackManifest manifest_;

  void SetUp() override {
    // Reset the provider before each test with stable backing storage (avoid
    // dangling pointers across tests).
    project_labels_.clear();
    auto& provider = GetResourceLabels();
    provider.SetProjectLabels(&project_labels_);
    provider.SetHackManifest(nullptr);
  }

  void TearDown() override {
    auto& provider = GetResourceLabels();
    provider.SetHackManifest(nullptr);
    provider.SetProjectLabels(nullptr);
  }
};

TEST_F(ResourceLabelsTest, ResolveLabelReportsProjectRenameAndDefault) {
  auto& provider = GetResourceLabels();
  const std::string default_name =
      provider.GetDefaultLabel(ResourceType::kSprite, 0x52);
  ASSERT_FALSE(default_name.empty());

  auto vanilla = provider.ResolveLabel(ResourceType::kSprite, 0x52);
  EXPECT_FALSE(vanilla.from_project);
  EXPECT_EQ(vanilla.name, default_name);
  EXPECT_EQ(vanilla.Display(), default_name);

  // Oracle reuses slot $52 for its Collectible sprite (hex key form).
  project_labels_["sprite"]["0x52"] = "Collectible";
  auto renamed = ResolveSpriteLabel(0x52);
  EXPECT_TRUE(renamed.from_project);
  EXPECT_EQ(renamed.name, "Collectible");
  EXPECT_EQ(renamed.default_name, default_name);
  EXPECT_EQ(renamed.Display(), "Collectible (vanilla: " + default_name + ")");
  EXPECT_EQ(ResolveSpriteName(0x52), std::string("Collectible"));
}

TEST_F(ResourceLabelsTest, EmbeddedVanillaLabelsAreNotRenames) {
  auto& provider = GetResourceLabels();
  // Projects saved with embedded labels repeat vanilla names verbatim.
  project_labels_["sprite"]["0"] =
      provider.GetVanillaLabel(ResourceType::kSprite, 0x00);
  EXPECT_FALSE(provider.ResolveLabel(ResourceType::kSprite, 0x00).from_project);
}

TEST_F(ResourceLabelsTest, ResolvesVanillaLabelsByDefault) {
  // Sprite 0 is "Raven" in vanilla ALTTP (US)
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kSprite, 0x00), "Raven");

  // Tag 0 is "Nothing" or similar
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoomTag, 0x00),
            "Nothing");
}

TEST_F(ResourceLabelsTest, ResolvesHackManifestLabels) {
  const std::string json = R"json(
  {
    "manifest_version": 2,
    "hack_name": "Test Hack",
    "room_tags": {
      "tags": [
        {"tag_id":"0x39","address":"0x000000","name":"Custom_Tag_Label"}
      ]
    }
  }
  )json";

  ASSERT_TRUE(manifest_.LoadFromString(json).ok());
  GetResourceLabels().SetHackManifest(&manifest_);

  // Should resolve from manifest
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoomTag, 0x39),
            "Custom_Tag_Label");

  // Should still fall back for non-existent IDs
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoomTag, 0x00),
            "Nothing");
}

TEST_F(ResourceLabelsTest, PriorityLabels) {
  const std::string json = R"json(
  {
    "manifest_version": 2,
    "room_tags": {
      "tags": [
        {"tag_id":"0x39","address":"0x000000","name":"ManifestLabel"}
      ]
    }
  }
  )json";
  ASSERT_TRUE(manifest_.LoadFromString(json).ok());

  project_labels_["room_tag"]["57"] = "ProjectOverride";  // 0x39 = 57

  GetResourceLabels().SetHackManifest(&manifest_);

  // Project labels take priority over manifest
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoomTag, 0x39),
            "ProjectOverride");
}

TEST_F(ResourceLabelsTest, ResolvesProjectLabelsWithHexPrefixedKeys) {
  project_labels_["room"]["0x33"] = "Shrine of Courage";

  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x33),
            "Shrine of Courage");
  EXPECT_TRUE(GetResourceLabels().HasProjectLabel(ResourceType::kRoom, 0x33));
}

TEST_F(ResourceLabelsTest, PrefersDecimalLabelsOverHexFallback) {
  project_labels_["room"]["51"] = "Decimal Room Label";  // 0x33 decimal
  project_labels_["room"]["0x33"] = "Hex Room Label";

  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x33),
            "Decimal Room Label");
}

TEST_F(ResourceLabelsTest, RoomOverrideOutranksRegistryAndLegacyRoomLabels) {
  const auto folder = test::UniqueTempPath("room_override_registry");
  absl::Cleanup cleanup = [&] {
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
  };
  const auto planning = folder / "Docs" / "Dev" / "Planning";
  std::filesystem::create_directories(planning);
  std::ofstream(planning / "dungeons.json") << R"json({"dungeons":[{
    "id":"D4","name":"Zora Temple","rooms":[{"id":"0x25","name":"Water Grate"}]
  }]})json";
  ASSERT_TRUE(manifest_.LoadProjectRegistry(folder.string()).ok());
  GetResourceLabels().SetHackManifest(&manifest_);
  project_labels_["room"]["37"] = "Legacy Room Label";
  project_labels_["room"]["38"] = "Legacy Only Room";

  // Registry still outranks legacy "room" labels without an override.
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x25),
            "Water Grate");

  project_labels_[kRoomOverrideLabelType]["37"] = "Lyra Native Rename";
  project_labels_[kRoomOverrideLabelType]["38"] = "Renamed Legacy Room";
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x25),
            "Lyra Native Rename");
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x26),
            "Renamed Legacy Room");
  EXPECT_EQ(GetRoomLabel(0x25), "Lyra Native Rename");

  // Resetting the override falls back to the registry, then legacy labels.
  project_labels_.erase(kRoomOverrideLabelType);
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x25),
            "Water Grate");
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x26),
            "Legacy Only Room");
}

TEST_F(ResourceLabelsTest, RoomOverrideOutranksVanillaAndEmptyFallsBack) {
  const std::string vanilla =
      GetResourceLabels().GetVanillaLabel(ResourceType::kRoom, 0x25);
  project_labels_[kRoomOverrideLabelType]["37"] = "Flooded Hall";

  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x25),
            "Flooded Hall");

  project_labels_[kRoomOverrideLabelType]["37"] = "";
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoom, 0x25), vanilla);
}

TEST_F(ResourceLabelsTest, ConvenienceFunctionsWork) {
  const std::string json = R"json(
  {
    "manifest_version": 2,
    "room_tags": {
      "tags": [
        {"tag_id":"0x40","address":"0x000000","name":"TestTag"}
      ]
    }
  }
  )json";
  ASSERT_TRUE(manifest_.LoadFromString(json).ok());
  GetResourceLabels().SetHackManifest(&manifest_);

  EXPECT_EQ(GetRoomTagLabel(0x40), "TestTag");
}

TEST_F(ResourceLabelsTest, ReceiptNamesIgnoreGenericItemLabels) {
  project_labels_["item"]["0x25"] = "Blue Potion";
  project_labels_["item"]["0xE0"] = "Generic High Item";
  EXPECT_EQ(GetItemLabel(0x25), "Blue Potion");
  EXPECT_EQ(GetItemReceiptLabel(0x25), "Compass");
  EXPECT_STREQ(GetItemReceiptLabelSource(0x25), "vanilla_receipt");
  EXPECT_EQ(GetItemReceiptLabel(0xE0), "Unknown item E0");
  EXPECT_STREQ(GetItemReceiptLabelSource(0xE0), "unknown");
}

TEST_F(ResourceLabelsTest, ReceiptLabelsUseDedicatedNamespaceAndKeyPriority) {
  project_labels_["item"]["37"] = "Blue Potion";
  project_labels_["item_receipt"]["0x25"] = "Big chest key";
  EXPECT_EQ(GetItemReceiptLabel(0x25), "Big chest key");
  EXPECT_STREQ(GetItemReceiptLabelSource(0x25), "project");
  project_labels_["item_receipt"]["37"] = "Decimal Receipt";
  EXPECT_EQ(GetItemReceiptLabel(0x25), "Decimal Receipt");
  project_labels_["item_receipt"]["0xE0"] = "Custom Treasure";
  EXPECT_EQ(GetItemReceiptLabel(0xE0), "Custom Treasure");
  EXPECT_STREQ(GetItemReceiptLabelSource(0xE0), "project");
  project_labels_["item_receipt"]["37"].clear();
  project_labels_["item_receipt"]["0x25"].clear();
  EXPECT_EQ(GetItemReceiptLabel(0x25), "Compass");
  EXPECT_STREQ(GetItemReceiptLabelSource(0x25), "vanilla_receipt");
}

TEST_F(ResourceLabelsTest, ExplicitReceiptContextDoesNotLeakAcrossSessions) {
  project_labels_["item_receipt"]["37"] = "Global session";
  ResourceLabelProvider::ProjectLabels first, second;
  first["item_receipt"]["37"] = "First session";
  second["item"]["37"] = "Blue Potion";
  second["item_receipt"]["0xF0"] = "Second session treasure";
  EXPECT_EQ(GetItemReceiptLabel(0x25, &first), "First session");
  EXPECT_EQ(GetItemReceiptLabel(0x25, &second), "Compass");
  EXPECT_EQ(GetItemReceiptLabel(0xF0, &second), "Second session treasure");
  EXPECT_STREQ(GetItemReceiptLabelSource(0xF0, &second), "project");
  EXPECT_EQ(GetItemReceiptLabel(0xF0, &first), "Unknown item F0");
  EXPECT_STREQ(GetItemReceiptLabelSource(0xF0, &first), "unknown");
  EXPECT_EQ(GetItemReceiptLabel(0x25, nullptr), "Compass");
  EXPECT_STREQ(GetItemReceiptLabelSource(0x25, nullptr), "vanilla_receipt");
  EXPECT_EQ(GetItemReceiptLabel(0xFF, nullptr), "Unknown item FF");
  EXPECT_STREQ(GetItemReceiptLabelSource(0xFF, nullptr), "unknown");
  EXPECT_EQ(GetItemReceiptLabel(0x25), "Global session");
}

TEST_F(ResourceLabelsTest, ZScreamChestNamesRoundTripInReceiptNamespace) {
  project_labels_["item_receipt"]["37"] = "Global session";
  ResourceLabelProvider::ProjectLabels imported;
  imported["item"]["37"] = "Blue Potion";
  imported["item"]["225"] = "Generic High Item";
  ResourceLabelProvider provider;
  provider.SetProjectLabels(&imported);
  ASSERT_TRUE(provider
                  .ImportFromZScreamFormat(
                      "[Chests Items]\n25 Big chest key\nE0 Custom Treasure\n")
                  .ok());
  EXPECT_EQ(imported.at("item_receipt").at("37"), "Big chest key");
  EXPECT_EQ(imported.at("item_receipt").at("224"), "Custom Treasure");
  EXPECT_EQ(imported.at("item").at("37"), "Blue Potion");
  const auto exported = provider.ExportToZScreamFormat();
  EXPECT_NE(exported.find("25 Big chest key\n"), std::string::npos);
  EXPECT_NE(exported.find("24 Small Key\n"), std::string::npos);
  EXPECT_NE(exported.find("E0 Custom Treasure\n"), std::string::npos);
  EXPECT_EQ(exported.find("E1 Generic High Item"), std::string::npos);
  EXPECT_EQ(exported.find("25 Global session"), std::string::npos);
  ResourceLabelProvider::ProjectLabels round_trip;
  ResourceLabelProvider reader;
  reader.SetProjectLabels(&round_trip);
  ASSERT_TRUE(reader.ImportFromZScreamFormat(exported).ok());
  EXPECT_EQ(GetItemReceiptLabel(0x25, &round_trip), "Big chest key");
  EXPECT_EQ(GetItemReceiptLabel(0xE0, &round_trip), "Custom Treasure");
  EXPECT_FALSE(round_trip.contains("item"));
}

TEST_F(ResourceLabelsTest, ZScreamDefaultChestNamesUseReceiptCatalog) {
  const auto exported = GetResourceLabels().ExportToZScreamFormat();
  EXPECT_NE(exported.find("00 Fighter Sword\n"), std::string::npos);
  EXPECT_NE(exported.find("25 Compass\n"), std::string::npos);
  EXPECT_NE(exported.find("32 Big Key\n"), std::string::npos);
  EXPECT_NE(exported.find("33 Map\n"), std::string::npos);
  EXPECT_EQ(exported.find("25 Blue Potion\n"), std::string::npos);
}

TEST_F(ResourceLabelsTest, RoomObjectLabelsUseCanonicalDungeonNames) {
  const auto& type1 = Zelda3Labels::GetType1RoomObjectNames();
  ASSERT_GT(type1.size(), 0xD6u);
  EXPECT_EQ(type1[0x47], GetObjectName(0x47));
  EXPECT_EQ(type1[0x48], "Waterfall B ↔");
  EXPECT_EQ(type1[0xD3], "Wall moved check A (logic)");

  const auto& type2 = Zelda3Labels::GetType2RoomObjectNames();
  ASSERT_GT(type2.size(), 0x36u);
  EXPECT_EQ(type2[0x2B], GetObjectName(0x12B));
  EXPECT_EQ(type2[0x2C], "Rightwards 6x3 decor");
  EXPECT_EQ(type2[0x35], "Water-hop stairs A");

  const auto& type3 = Zelda3Labels::GetType3RoomObjectNames();
  ASSERT_GT(type3.size(), 0x55u);
  EXPECT_EQ(type3[0x0D], GetObjectName(0xF8D));
  EXPECT_EQ(type3[0x37], "Unused (6x3, waterfall-face tiles B)");
  EXPECT_EQ(type3[0x55], "Utility 3x5 decor");
}

TEST_F(ResourceLabelsTest, Type3ObjectNamesMatchUsdasmDrawTable) {
  const auto& type3 = Zelda3Labels::GetType3RoomObjectNames();
  ASSERT_EQ(type3.size(), 128u);
  for (int id = 0xF80; id <= 0xFFF; ++id) {
    const std::string name = GetObjectName(id);
    EXPECT_FALSE(name.empty()) << "id=" << id;
    EXPECT_EQ(name, type3[id - 0xF80]) << "id=" << id;
  }

  // usdasm bank_01.asm .type1_subtype_3_routine:
  // $234-$239 (0xFB4-0xFB9) all reference obj1614 via
  // RoomDraw_ChestPlatformVerticalWall (3x2) or RoomDraw_DrawRightwards3x6
  // (6x3), never stairs, ladders, or repeatable 4x4 decor.
  const std::string fb4_name = GetObjectName(0xFB4);
  EXPECT_EQ(fb4_name, "Unused (3x2, waterfall-face tiles A)");
  EXPECT_EQ(fb4_name.find("stairs"), std::string::npos);
  EXPECT_EQ(fb4_name.find("Stairs"), std::string::npos);
  EXPECT_EQ(fb4_name.find("chest"), std::string::npos);

  EXPECT_EQ(GetObjectName(0xFB5), "Unused (3x2, waterfall-face tiles B)");
  EXPECT_EQ(GetObjectName(0xFB5).find("Ladder"), std::string::npos);
  EXPECT_EQ(GetObjectName(0xFB6), "Unused (6x3, waterfall-face tiles A)");
  EXPECT_EQ(GetObjectName(0xFB6).find("Ladder"), std::string::npos);
  EXPECT_EQ(GetObjectName(0xFB7), "Unused (6x3, waterfall-face tiles B)");
  EXPECT_EQ(GetObjectName(0xFB8), "Unused (3x2, waterfall-face tiles C)");
  EXPECT_EQ(GetObjectName(0xFB9), "Unused (3x2, waterfall-face tiles D)");

  // $22B (0xFAB) -> RoomDraw_WeirdGloveRequiredPot;
  // $230 (0xFB0) -> RoomDraw_WeirdUglyPot.
  EXPECT_EQ(GetObjectName(0xFAB), "Liftable pot (glove)");
  EXPECT_EQ(GetObjectName(0xFB0), "Liftable pot (alt)");

  // Control: $21E (0xF9E) -> RoomDraw_StraightInterroomStairsGoingUpNorthUpper
  // remains a stair name, along with the other genuine Subtype-3 stair IDs.
  const std::string f9e_name = GetObjectName(0xF9E);
  EXPECT_EQ(f9e_name, "Interroom straight stairs up (north, top)");
  EXPECT_NE(f9e_name.find("stairs"), std::string::npos);
  for (int stair_id : {0xF9B, 0xF9C, 0xF9D, 0xF9E, 0xF9F, 0xFA0, 0xFA1, 0xFA6,
                       0xFA7, 0xFA8, 0xFA9, 0xFB3}) {
    EXPECT_NE(GetObjectName(stair_id).find("stairs"), std::string::npos)
        << "id=" << stair_id;
  }
}

TEST_F(ResourceLabelsTest, ResourceExportIncludesRoomObjectLabels) {
  const auto labels = Zelda3Labels::ToResourceLabels();

  ASSERT_TRUE(labels.contains("room_object"));
  EXPECT_EQ(labels.at("room_object").at(std::to_string(0x47)),
            GetObjectName(0x47));
  EXPECT_EQ(labels.at("room_object").at(std::to_string(0x12B)),
            GetObjectName(0x12B));
  EXPECT_EQ(labels.at("room_object").at(std::to_string(0xF8D)),
            GetObjectName(0xF8D));

  ASSERT_TRUE(labels.contains("room_object_type2"));
  EXPECT_EQ(labels.at("room_object_type2").at(std::to_string(0x35)),
            "Water-hop stairs A");
}

TEST_F(ResourceLabelsTest, DestroyedProjectReleasesItsLabelBindings) {
  {
    project::YazeProject project;
    GetResourceLabels().SetHackManifest(&project.hack_manifest);
    GetResourceLabels().SetProjectLabels(&project.resource_labels);
  }

  EXPECT_EQ(GetResourceLabels().hack_manifest(), nullptr);
  EXPECT_EQ(GetResourceLabels().GetAllProjectLabels(), nullptr);
  EXPECT_EQ(GetResourceLabels().GetLabel(ResourceType::kRoomTag, 0x00),
            "Nothing");
}

TEST_F(ResourceLabelsTest, DestroyedProjectKeepsOtherLabelBindings) {
  GetResourceLabels().SetHackManifest(&manifest_);
  { project::YazeProject unrelated; }

  EXPECT_EQ(GetResourceLabels().hack_manifest(), &manifest_);
  EXPECT_EQ(GetResourceLabels().GetAllProjectLabels(), &project_labels_);
}

TEST(TileTypeNamesTest, VanillaTableHasAll256TypesIndexedByValue) {
  const auto& names = Zelda3Labels::GetTileTypeNames();
  ASSERT_EQ(names.size(), 256u);
  EXPECT_EQ(names[0x00], "Nothing (standard floor)");
  EXPECT_EQ(names[0x0D], "Spike floor");
  EXPECT_EQ(names[0x0E], "GT ice");
  EXPECT_EQ(names[0x20], "Pit");
  EXPECT_EQ(names[0xB0], "Somaria ─");
  EXPECT_EQ(names[0xFF], "Door X top? (unused?)");
  EXPECT_EQ(&Zelda3Labels::GetTileTypeNames(TileTypeNameSet::kVanilla), &names);
}

TEST(TileTypeNamesTest, CustomHookNamesReplaceOnlyCustomAllocations) {
  const auto& vanilla = Zelda3Labels::GetTileTypeNames();
  const auto& oracle =
      Zelda3Labels::GetTileTypeNames(TileTypeNameSet::kCustomHook);
  ASSERT_EQ(oracle.size(), 256u);

  const std::pair<uint8_t, const char*> kExpected[] = {
      {0x0E, "Ice rod frozen floor"},
      {0x64, "Minish portal"},
      {0x65, "Minish tile"},
      {0xB0, "Minecart track LR"},
      {0xB1, "Minecart track UD"},
      {0xB2, "Minecart track corner TL"},
      {0xB3, "Minecart track corner BL"},
      {0xB4, "Minecart track corner TR"},
      {0xB5, "Minecart track corner BR"},
      {0xB6, "Minecart track intersection"},
      {0xB7, "Minecart stop S"},
      {0xB8, "Minecart stop N"},
      {0xB9, "Minecart stop E"},
      {0xBA, "Minecart stop W"},
      {0xBB, "Minecart T-junction N"},
      {0xBC, "Minecart T-junction S"},
      {0xBD, "Minecart T-junction E"},
      {0xBE, "Minecart T-junction W"},
      {0xD0, "Minecart track switch TL"},
      {0xD3, "Minecart track switch BR"},
      {0xD4, "Wind N"},
      {0xD5, "Wind S"},
      {0xD6, "Wind E"},
      {0xD7, "Wind W"},
      {0xDD, "Weight plate"},
      {0xDE, "Hot floor"},
      {0xE8, "Quicksand"},
      {0xE9, "Quicksand"},
      {0xEC, "Climbable vines"},
  };
  int oracle_count = 0;
  for (int value = 0; value < 256; ++value) {
    const char* name =
        Zelda3Labels::GetCustomHookTileTypeName(static_cast<uint8_t>(value));
    if (name == nullptr) {
      EXPECT_EQ(oracle[value], vanilla[value]) << "type " << value;
    } else {
      EXPECT_EQ(oracle[value], name) << "type " << value;
      ++oracle_count;
    }
  }
  EXPECT_EQ(oracle_count, 31);  // 0E, 64-65, B0-BE, D0-D7, DD-DE, E8-E9, EC
  for (const auto& [value, name] : kExpected) {
    EXPECT_EQ(oracle[value], name) << "type " << static_cast<int>(value);
  }
  // Unallocated values keep their vanilla names.
  EXPECT_EQ(oracle[0x20], "Pit");
  EXPECT_EQ(oracle[0xD8], vanilla[0xD8]);
  EXPECT_EQ(oracle[0xEA], vanilla[0xEA]);
}

// Agents once called the 0x121 barrels in Oracle room $AF "ice pillars"
// because the object list printed ids without names.
TEST(RoomObjectNameTest, ResolvesVanillaCatalogNamesAcrossSubtypes) {
  const auto barrel = ResolveRoomObjectName(0x121);
  EXPECT_EQ(barrel.name, "Barrel");
  EXPECT_EQ(barrel.source, RoomObjectNameSource::kVanilla);
  EXPECT_TRUE(barrel.vanilla_name.empty());
  EXPECT_EQ(ResolveRoomObjectName(0x12D).name, "Interroom stairs (up)");
  EXPECT_EQ(ResolveRoomObjectName(0x11C).name, "Large brazier");
  // Type 1 and Type 3 samples.
  EXPECT_EQ(ResolveRoomObjectName(0x000).name, "Ceiling ↔");
  EXPECT_EQ(ResolveRoomObjectName(0xF80).name, "Waterfall face (empty)");
  EXPECT_EQ(ResolveRoomObjectName(0xFAB).name, "Liftable pot (glove)");
  EXPECT_STREQ(FindVanillaObjectName(0x121), "Barrel");
  EXPECT_STREQ(RoomObjectNameSourceString(RoomObjectNameSource::kVanilla),
               "vanilla");
  EXPECT_STREQ(RoomObjectNameSourceString(RoomObjectNameSource::kCustom),
               "custom");
}

TEST(RoomObjectNameTest, OutOfRangeIdsAreUnknownNotGuessed) {
  // 0xF8-0xFF are Type 3 marker bytes, 0x140+ is past the Type 2 table and
  // 0x200-0xF7F is not a decoded object id.
  for (const int id : {0x0F8, 0x140, 0x150, 0x200, 0x7FF, -1}) {
    EXPECT_EQ(FindVanillaObjectName(id), nullptr) << id;
    EXPECT_EQ(ResolveRoomObjectName(id).source, RoomObjectNameSource::kUnknown)
        << id;
  }
  EXPECT_EQ(ResolveRoomObjectName(0x150).name, "Unknown 0x150");
  EXPECT_EQ(ResolveRoomObjectName(0x0F8).name, "Unknown 0x0F8");
  EXPECT_STREQ(RoomObjectNameSourceString(RoomObjectNameSource::kUnknown),
               "unknown");
}

TEST(RoomObjectNameTest, TableObjectsAndExpandedRecordsAreNotCatalogIds) {
  RoomObject torch(0x150, 4, 4, 0, 0);
  torch.set_options(ObjectOption::Torch);
  EXPECT_EQ(ResolveRoomObjectName(torch, nullptr).name, "Lightable torch");
  RoomObject block(0xE00, 4, 4, 0, 0);
  block.set_options(ObjectOption::Block);
  EXPECT_EQ(ResolveRoomObjectName(block, nullptr).name, "Pushable block");

  // A $F7 record without a catalog must not report the vanilla 0xF7 name.
  RoomObject expanded(0xF7, 4, 4, 0, 0);
  expanded.is_expanded_ = true;
  expanded.expanded_id_ = 0x012;
  const auto name = ResolveRoomObjectName(expanded, nullptr);
  EXPECT_EQ(name.name, "Unknown expanded 0x012");
  EXPECT_EQ(name.source, RoomObjectNameSource::kUnknown);
}

TEST(RoomObjectLabelTableTest, LoadsProjectNamesForRepurposedIds) {
  auto table = RoomObjectLabelTable::LoadFromString(R"({
    "schema_version": 1,
    "objects": [
      {"id": "0x11C", "name": "Minish pot", "note": "portal"},
      {"id": 3971, "name": "Decimal id"}
    ]})");
  ASSERT_TRUE(table.ok()) << table.status();
  ASSERT_NE(table->Find(0x11C), nullptr);
  EXPECT_EQ(*table->Find(0x11C), "Minish pot");
  ASSERT_NE(table->Find(0xF83), nullptr);
  EXPECT_EQ(table->Find(0x121), nullptr);
  EXPECT_EQ(table->size(), 2u);
}

TEST(RoomObjectLabelTableTest, RejectsMalformedTables) {
  for (const char* text : {
           R"({"objects": [{"id": "0x11C"}]})",
           R"({"objects": [{"id": "0x300", "name": "Not decoded"}]})",
           R"({"objects": [{"id": "0x11C", "name": ""}]})",
           R"({"objects": [{"id": "0x11C", "name": "A"},
                           {"id": "0x11C", "name": "B"}]})",
           R"({"schema_version": 2, "objects": []})",
           R"({"labels": []})",
           "not json",
       }) {
    EXPECT_FALSE(RoomObjectLabelTable::LoadFromString(text).ok()) << text;
  }
}

}  // namespace yaze::zelda3
