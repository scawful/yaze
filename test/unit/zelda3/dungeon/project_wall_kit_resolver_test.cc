#include "zelda3/dungeon/project_wall_kit_resolver.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/game_data.h"
#include "zelda3/palette_constants.h"

namespace yaze::zelda3 {
namespace {

class TempCodeFolder {
 public:
  TempCodeFolder()
      : root_(std::filesystem::temp_directory_path() /
              ("yaze-proj-wallkit-" +
               std::to_string(std::chrono::steady_clock::now()
                                  .time_since_epoch()
                                  .count()))) {
    std::filesystem::create_directories(root_ / "Dungeons" / "Data" /
                                        "wall_profiles");
    std::filesystem::create_directories(root_ / "Dungeons" / "Data" / "kits");
    std::filesystem::create_directories(root_ / "Data" / "graphics" / "marble");
  }
  ~TempCodeFolder() {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  const std::filesystem::path& path() const { return root_; }

  void WriteFile(const std::filesystem::path& rel, const std::string& content) {
    const auto full = root_ / rel;
    std::filesystem::create_directories(full.parent_path());
    std::ofstream out(full, std::ios::binary);
    out << content;
    ASSERT_TRUE(out.good());
  }

 private:
  std::filesystem::path root_;
};

std::string MakeUniformTextGrid(char ch) {
  std::string out;
  for (int row = 0; row < 32; ++row) {
    out.append(128, ch);
    out.push_back('\n');
  }
  return out;
}

TEST(ProjectWallKitResolverTest, ReturnsNulloptWhenManifestAbsent) {
  TempCodeFolder folder;
  auto res = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(res.ok()) << res.status();
  EXPECT_FALSE(res->has_value());
}

TEST(ProjectWallKitResolverTest,
     ResolvesSheetsWindowRemapsCharMapAndPalettesWithoutAbyssGroups) {
  TempCodeFolder folder;

  folder.WriteFile("Dungeons/Data/wall_profiles/wall_profiles.json", R"({
    "profiles": [
      {"id": 1, "name": "sample_timber", "words": "sample_timber.words.json", "kit": "sample_timber"},
      {"id": 2, "name": "sample_marble", "words": "sample_marble.words.json", "kit": "sample_marble"},
      {"id": 3, "name": "sample_high", "words": "sample_high.words.json", "kit": "sample_high"},
      {"id": 4, "name": "sample_abyss_only", "words": "sample_abyss.words.json"}
    ],
    "groups": [
      {"name": "zone_timber", "profile": "sample_timber", "rooms": ["078", "088"]},
      {"name": "zone_marble", "profile": "sample_marble", "rooms": ["093"]},
      {"name": "zone_high", "profile": "sample_high", "rooms": ["09E"]},
      {"name": "zone_abyss", "profile": "sample_abyss_only", "world": "abyss", "rooms": ["102"]}
    ]
  })");

  folder.WriteFile("Dungeons/Data/wall_profiles/sample_timber.words.json", R"({
    "profile": "sample_timber",
    "classes": {
      "001": ["$1450", "$1451", "$1452", "$1453", "$1454", "$1455", "$1456", "$1457"]
    }
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/sample_marble.words.json", R"({
    "profile": "sample_marble",
    "classes": {
      "001": ["$0840", "$0841", "$0842", "$0843", "$0844", "$0845", "$0846", "$0847"]
    }
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/sample_high.words.json", R"({
    "profile": "sample_high",
    "classes": {
      "001": ["$1442", "$1442", "$1442", "$1442", "$1442", "$1442", "$1442", "$1442"]
    }
  })");
  folder.WriteFile("Dungeons/Data/wall_profiles/sample_abyss.words.json", R"({
    "profile": "sample_abyss_only",
    "classes": {}
  })");

  std::string timber_grid = MakeUniformTextGrid('3');
  timber_grid[0] = '.';
  timber_grid[1] = '7';
  folder.WriteFile("Dungeons/Data/kits/sample_timber.slot0.txt", timber_grid);
  folder.WriteFile("Dungeons/Data/kits/sample_timber.kit.json", R"({
    "kit": "sample_timber",
    "sync_style": "0x83",
    "sheets": [
      {"slot": 0, "sheet": null, "remap_from": "0x02", "copy_of": "0x02", "source": "sample_timber.slot0.txt"}
    ],
    "palette": {
      "id": "0x24",
      "copy_of": "0x0E",
      "copy_offset": "0x02D0",
      "splices": [
        {"first": 15, "words": ["$1234", "$5678"]}
      ]
    }
  })");

  folder.WriteFile("Data/graphics/marble/slot1.txt", MakeUniformTextGrid('5'));
  folder.WriteFile("Dungeons/Data/kits/sample_marble.kit.json", R"({
    "kit": "sample_marble",
    "sync_style": "0x88",
    "sheets": [],
    "oosg_remaps": [
      {"slot": 1, "remap_from": "0x01", "oosg_sheet": "0xEF", "world": 3, "source": "Data/graphics/marble/slot1.txt"}
    ],
    "palette": null,
    "expanded_palette": {
      "copy_of": "0x04",
      "copy_offset": "0x0168",
      "splices": [
        {"first": 4, "words": ["$25B0"]}
      ]
    }
  })");

  folder.WriteFile("Dungeons/Data/kits/sample_high.slot6.txt",
                   MakeUniformTextGrid('6'));
  folder.WriteFile("Dungeons/Data/kits/sample_high.kit.json", R"({
    "kit": "sample_high",
    "sheets": [
      {
        "slot": 6,
        "sheet": "0xF4",
        "copy_of": "0x1D",
        "source": "sample_high.slot6.txt",
        "high_palette_chars": ["184", "1AF"]
      }
    ],
    "char_map": {"042": "184"},
    "palette": null
  })");

  std::vector<uint8_t> rom_bytes(0x200000, 0);
  auto write_word = [&](size_t pc, uint16_t val) {
    rom_bytes[pc] = static_cast<uint8_t>(val & 0xFF);
    rom_bytes[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
  };
  for (size_t i = 0; i < DungeonWallKitMetadata::kExpandedPaletteWordCount;
       ++i) {
    write_word(PaletteAddress::kDungeonMain + 0x02D0 + i * 2,
               static_cast<uint16_t>(0x1000 + i));
    write_word(PaletteAddress::kDungeonMain + 0x0168 + i * 2,
               static_cast<uint16_t>(0x2000 + i));
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  auto resolver_or = ProjectWallKitResolver::LoadFromCodeFolder(folder.path());
  ASSERT_TRUE(resolver_or.ok()) << resolver_or.status();
  ASSERT_TRUE(resolver_or->has_value());
  const ProjectWallKitResolver& resolver = **resolver_or;

  EXPECT_TRUE(resolver.HasRoom(0x78));
  EXPECT_TRUE(resolver.HasRoom(0x88));
  EXPECT_TRUE(resolver.HasRoom(0x93));
  EXPECT_TRUE(resolver.HasRoom(0x9E));
  EXPECT_FALSE(resolver.HasRoom(0x102));
  EXPECT_EQ(resolver.ProfileNameForRoom(0x78), "sample_timber");
  EXPECT_EQ(resolver.KitNameForRoom(0x78), "sample_timber");

  auto timber = resolver.ResolveForRoom(0x78, rom);
  ASSERT_TRUE(timber.ok()) << timber.status();
  ASSERT_TRUE(timber->has_value());
  EXPECT_EQ((*timber)->profile_id, 1);
  EXPECT_EQ((*timber)->blockset, DungeonWallKitMetadata::kNoOverride);
  EXPECT_EQ((*timber)->palette, DungeonWallKitMetadata::kNoOverride);
  EXPECT_EQ((*timber)->sync_style, 0x83);
  ASSERT_EQ((*timber)->sheet_overrides.count(0x02), 1u);
  EXPECT_EQ((*timber)->sheet_overrides.at(0x02).size(), 4096u);
  EXPECT_EQ((*timber)->sheet_overrides.at(0x02)[0], 0);
  EXPECT_EQ((*timber)->sheet_overrides.at(0x02)[1], 7);
  EXPECT_EQ((*timber)->sheet_overrides.at(0x02)[2], 3);
  ASSERT_EQ((*timber)->expanded_palette_words.size(), 90u);
  EXPECT_EQ((*timber)->expanded_palette_words[0], 0x1000);
  EXPECT_EQ((*timber)->expanded_palette_words[15], 0x1234);
  EXPECT_EQ((*timber)->expanded_palette_words[16], 0x5678);

  auto marble = resolver.ResolveForRoom(0x93, rom);
  ASSERT_TRUE(marble.ok()) << marble.status();
  ASSERT_TRUE(marble->has_value());
  EXPECT_EQ((*marble)->sync_style, 0x88);
  ASSERT_EQ((*marble)->sheet_overrides.count(0x01), 1u);
  EXPECT_EQ((*marble)->sheet_overrides.at(0x01)[0], 5);
  ASSERT_EQ((*marble)->expanded_palette_words.size(), 90u);
  EXPECT_EQ((*marble)->expanded_palette_words[4], 0x25B0);
  EXPECT_EQ((*marble)->expanded_palette_words[5], 0x2005);

  auto high = resolver.ResolveForRoom(0x9E, rom);
  ASSERT_TRUE(high.ok()) << high.status();
  ASSERT_TRUE(high->has_value());
  ASSERT_EQ((*high)->class_words.at(0x001)[0], 0x1584);
  EXPECT_EQ((*high)->sheet_overrides.count(0xF4), 1u);
  EXPECT_EQ((*high)->sheet_overrides.count(0x1D), 1u);
  EXPECT_EQ((*high)->slot6_high_palette, (uint64_t{1} << (0x184 - 0x180)) |
                                             (uint64_t{1} << (0x1AF - 0x180)));

  auto abyss_room = resolver.ResolveForRoom(0x102, rom);
  ASSERT_TRUE(abyss_room.ok()) << abyss_room.status();
  EXPECT_FALSE(abyss_room->has_value());
}

}  // namespace
}  // namespace yaze::zelda3
