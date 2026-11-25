#include "core/sheet_associations.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/project.h"
#include "gtest/gtest.h"

namespace yaze::core {
namespace {

class SheetAssociationsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    root_ = std::filesystem::temp_directory_path() /
            ("yaze_sheet_assoc_" + std::to_string(stamp));
    std::filesystem::create_directories(root_ / "Data" / "graphics");
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  void WriteFile(const std::filesystem::path& rel, const std::string& content) {
    const auto abs = root_ / rel;
    std::filesystem::create_directories(abs.parent_path());
    std::ofstream out(abs, std::ios::binary);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
  }

  std::filesystem::path root_;
};

TEST_F(SheetAssociationsTest, ParsesHexAndIntIdsPaletteAndLinks) {
  const std::string json_text = R"json({
    "schema_version": 1,
    "unknown_top_level": true,
    "sheets": [
      {
        "sheet_id": "0xE0",
        "label": "Custom Mask Icons",
        "kind": "sprite_sheet",
        "source_file": "Masks/gfx/mask_icons.png",
        "default_palette": {
          "group": "global_sprites",
          "index": 0,
          "row": 2,
          "half_offset": 0,
          "label": "Sprite Row 2",
          "pal_file": "Data/graphics/mask_icons.pal",
          "extra_ignored": 42
        },
        "linked_maps": [
          {"id": "0x40", "name": "West Harbor"},
          18
        ],
        "linked_rooms": [
          {"id": "$12A", "hex": "0x12A", "name": "Shrine Entry"}
        ],
        "linked_sprites": [
          {"id": 91, "name": "Guide NPC"}
        ],
        "planning_targets": ["overworld:0x40", "room:0x12A"],
        "ignored_entry_field": "ok"
      },
      {
        "sheet_id": 225,
        "label": "HUD Widget Sheet",
        "default_palette": {
          "pal_file": "Data/graphics/hud_widget.pal"
        }
      }
    ]
  })json";

  auto parsed = SheetAssociations::Parse(json_text, root_);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->entries().size(), 2u);

  const auto* e0 = parsed->Find(0xE0);
  ASSERT_NE(e0, nullptr);
  EXPECT_EQ(e0->label, "Custom Mask Icons");
  EXPECT_EQ(e0->kind, "sprite_sheet");
  EXPECT_EQ(e0->source_file, "Masks/gfx/mask_icons.png");
  ASSERT_TRUE(e0->default_palette.has_value());
  EXPECT_EQ(e0->default_palette->group, "global_sprites");
  EXPECT_EQ(e0->default_palette->index, 0);
  EXPECT_EQ(e0->default_palette->row, 2);
  EXPECT_EQ(e0->default_palette->label, "Sprite Row 2");
  EXPECT_EQ(e0->default_palette->pal_file, "Data/graphics/mask_icons.pal");
  EXPECT_EQ(
      parsed->ResolveAssetPath(e0->default_palette->pal_file),
      (root_ / "Data" / "graphics" / "mask_icons.pal").lexically_normal());

  ASSERT_EQ(e0->linked_maps.size(), 2u);
  EXPECT_EQ(e0->linked_maps[0].id, 0x40);
  EXPECT_EQ(e0->linked_maps[0].hex, "0x40");
  EXPECT_EQ(e0->linked_maps[0].name, "West Harbor");
  EXPECT_EQ(e0->linked_maps[1].id, 18);
  EXPECT_EQ(e0->linked_maps[1].hex, "0x12");

  ASSERT_EQ(e0->linked_rooms.size(), 1u);
  EXPECT_EQ(e0->linked_rooms[0].id, 0x12A);
  EXPECT_EQ(e0->linked_rooms[0].name, "Shrine Entry");

  ASSERT_EQ(e0->linked_sprites.size(), 1u);
  EXPECT_EQ(e0->linked_sprites[0].id, 91);
  ASSERT_EQ(e0->planning_targets.size(), 2u);
  EXPECT_EQ(e0->planning_targets[0], "overworld:0x40");

  const auto* e1 = parsed->Find(225);
  ASSERT_NE(e1, nullptr);
  ASSERT_TRUE(e1->default_palette.has_value());
  EXPECT_TRUE(e1->default_palette->group.empty());
  EXPECT_EQ(e1->default_palette->pal_file, "Data/graphics/hud_widget.pal");

  EXPECT_EQ(parsed->Find(0xFE), nullptr);
}

TEST_F(SheetAssociationsTest, RejectsTraversalAndAbsolutePaths) {
  const char* bad_paths[] = {
      "../escape.pal",
      "Data/../../escape.pal",
      "/etc/passwd",
      "C:\\outside\\palette.pal",
  };
  for (const char* bad_path : bad_paths) {
    const std::string json_text =
        std::string(
            R"({"sheets":[{"sheet_id":"0xE0","default_palette":{"pal_file":")") +
        bad_path + R"("}}]})";
    EXPECT_FALSE(SheetAssociations::Parse(json_text, root_).ok()) << bad_path;

    const std::string src_json =
        std::string(R"({"sheets":[{"sheet_id":"0xE0","source_file":")") +
        bad_path + R"("}]})";
    EXPECT_FALSE(SheetAssociations::Parse(src_json, root_).ok()) << bad_path;
  }

  const auto outside = root_.parent_path() / "outside_escape.pal";
  {
    std::ofstream out(outside, std::ios::binary);
    out << std::string(32, '\0');
  }
  std::error_code sym_ec;
  std::filesystem::create_symlink(
      outside, root_ / "Data" / "graphics" / "sym_escape.pal", sym_ec);
  if (!sym_ec) {
    const std::string sym_json =
        R"({"sheets":[{"sheet_id":"0xE0","default_palette":{"pal_file":"Data/graphics/sym_escape.pal"}}]})";
    EXPECT_FALSE(SheetAssociations::Parse(sym_json, root_).ok());
  }
  std::filesystem::remove(outside, sym_ec);
}

TEST_F(SheetAssociationsTest, AutoDiscoversAndRespectsExplicitProjectFile) {
  project::YazeProject proj;
  proj.filepath = (root_ / "game.yaze").string();
  proj.code_folder = ".";

  // Absent on disk -> empty path and empty OK SheetAssociations.
  auto absent_path = SheetAssociations::ResolvePathForProject(proj);
  ASSERT_TRUE(absent_path.ok()) << absent_path.status();
  EXPECT_TRUE(absent_path->empty());
  auto absent_loaded = SheetAssociations::Load(proj);
  ASSERT_TRUE(absent_loaded.ok()) << absent_loaded.status();
  EXPECT_TRUE(absent_loaded->empty());

  // Auto-discovered under <code_folder>/Data/graphics/sheet_associations.json.
  WriteFile("Data/graphics/sheet_associations.json",
            R"({"sheets":[{"sheet_id":"0xE1","label":"Auto Sheet"}]})");
  auto auto_loaded = SheetAssociations::Load(proj);
  ASSERT_TRUE(auto_loaded.ok()) << auto_loaded.status();
  ASSERT_NE(auto_loaded->Find(0xE1), nullptr);
  EXPECT_EQ(auto_loaded->Find(0xE1)->label, "Auto Sheet");

  // Explicit project setting overrides auto-discovery and round-trips INI save.
  WriteFile("Data/graphics/custom_assoc.json",
            R"({"sheets":[{"sheet_id":"0xE2","label":"Configured Sheet"}]})");
  proj.graphics_sheets.sheet_associations_file =
      "Data/graphics/custom_assoc.json";
  auto cfg_loaded = SheetAssociations::Load(proj);
  ASSERT_TRUE(cfg_loaded.ok()) << cfg_loaded.status();
  EXPECT_EQ(cfg_loaded->Find(0xE1), nullptr);
  ASSERT_NE(cfg_loaded->Find(0xE2), nullptr);
  EXPECT_EQ(cfg_loaded->Find(0xE2)->label, "Configured Sheet");

  auto serialized = proj.SerializeToString();
  ASSERT_TRUE(serialized.ok()) << serialized.status();
  EXPECT_NE(serialized->find(
                "sheet_associations_file=Data/graphics/custom_assoc.json"),
            std::string::npos);

  project::YazeProject reloaded;
  reloaded.filepath = proj.filepath;
  ASSERT_TRUE(reloaded.ParseFromString(*serialized).ok());
  EXPECT_EQ(reloaded.graphics_sheets.sheet_associations_file,
            "Data/graphics/custom_assoc.json");
}

}  // namespace
}  // namespace yaze::core
