#include "core/palette_catalog.h"

#include <chrono>
#include <filesystem>
#include <fstream>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"

namespace yaze::core {
namespace {
using nlohmann::json;
json Document() {
  return {
      {"schema_version", 1},
      {"game_id", "oracle"},
      {"entries",
       json::array(
           {{{"key", "oracle.sprites.lw"},
             {"name", "Light World sprites"},
             {"group", "global_sprites"},
             {"index", 0},
             {"world", "light_world"},
             {"use", "mixed"},
             {"description", "Four OBJ rows"},
             {"provenance", "Palettes_Load_SpriteMain $1B:EC9E"},
             {"ownership", "rom"},
             {"usages",
              json::array({{{"name", "Impa"},
                            {"context", "Follower $01, Light World"},
                            {"use", "npcs"},
                            {"obj_row", 4},
                            {"sprite_sheets", {0x64}},
                            {"source", "Base sheet $64; Follower_Draw"}}})}},
            {{"key", "oracle.sprites.dw"},
             {"name", "Dark World sprites"},
             {"group", "global_sprites"},
             {"index", 1},
             {"world", "dark_world"},
             {"use", "mixed"},
             {"description", "Four OBJ rows"},
             {"provenance", "Palettes_Load_SpriteMain $1B:EC9E"},
             {"ownership", "rom"},
             {"usages", json::array()}}})}};
}

TEST(PaletteCatalogTest, FiltersActorContextAndKeepsSheetNumberingExplicit) {
  auto parsed = PaletteCatalog::Parse(Document().dump());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->Filter("IMPA").size(), 1);
  EXPECT_EQ(parsed->Filter("Impa", "dark_world").size(), 0);
  EXPECT_EQ(parsed->Filter("", "light_world", "npcs").size(), 1);
  EXPECT_EQ(parsed->Filter("", "dark_world", "mixed").size(), 1);
  const auto& usage = parsed->entries()[0].usages[0];
  EXPECT_EQ(usage.obj_row, 4);
  EXPECT_EQ(usage.sprite_sheets, std::vector<int>({0x64}));
  EXPECT_EQ(usage.sprite_sheets[0] + 0x73, 0xD7);
}

TEST(PaletteCatalogTest, RefusesUnsupportedSchemaFieldsAndBadIdentities) {
  const auto original = Document();
  for (const auto* field : {"schema_version", "game_id", "entries"}) {
    auto bad = original;
    bad.erase(field);
    EXPECT_FALSE(PaletteCatalog::Parse(bad.dump()).ok()) << field;
  }
  auto bad = original;
  bad["schema_version"] = 2;
  EXPECT_FALSE(PaletteCatalog::Parse(bad.dump()).ok());
  bad = original;
  bad["silent_future_behavior"] = true;
  EXPECT_FALSE(PaletteCatalog::Parse(bad.dump()).ok());
  for (const auto& mutation : json::array({{{"group", "typo"}},
                                           {{"index", 2}},
                                           {{"index", -1}},
                                           {{"world", "unknown"}},
                                           {{"ownership", "writable"}},
                                           {{"use", "unknown"}},
                                           {{"extra", 0}},
                                           {{"provenance", ""}}})) {
    bad = original;
    bad["entries"][0].update(mutation);
    EXPECT_FALSE(PaletteCatalog::Parse(bad.dump()).ok()) << mutation;
  }
  bad = original;
  bad["entries"].push_back(bad["entries"][0]);
  EXPECT_FALSE(PaletteCatalog::Parse(bad.dump()).ok());
  bad = original;
  bad["entries"][1]["key"] = bad["entries"][0]["key"];
  EXPECT_FALSE(PaletteCatalog::Parse(bad.dump()).ok());
}

TEST(PaletteCatalogTest, RefusesContextlessRowsAndAmbiguousSheetFields) {
  for (const auto& mutation : json::array({{{"obj_row", 8}},
                                           {{"obj_row", -1}},
                                           {{"context", ""}},
                                           {{"use", "unknown"}},
                                           {{"sprite_sheets", {0x6C}}},
                                           {{"sprite_sheets", {-1}}},
                                           {{"gfx_sheets", {0xD7}}},
                                           {{"sprite_sheets", "64"}}})) {
    auto bad = Document();
    bad["entries"][0]["usages"][0].update(mutation);
    EXPECT_FALSE(PaletteCatalog::Parse(bad.dump()).ok()) << mutation;
  }
}

TEST(PaletteCatalogTest, BoundsInputSize) {
  EXPECT_FALSE(PaletteCatalog::Parse(std::string(1024 * 1024 + 1, ' ')).ok());
  EXPECT_FALSE(PaletteCatalog::Parse("not JSON").ok());
}

TEST(PaletteCatalogTest, AcceptsNativeAbsolutePathsAndContainsResolvedCatalog) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze_palette_catalog_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "project");
  const auto catalog = root / "project/catalog.json";
  const auto text = Document().dump();
  std::ofstream(catalog) << text;
  const auto project = (root / "project/game.yaze").string();
  EXPECT_TRUE(PaletteCatalog::LoadForProject(project, "catalog.json").ok());
  // The normalized descriptor uses /... on POSIX and C:\... on Windows.
  ASSERT_TRUE(fs::path(catalog.string()).is_absolute());
  EXPECT_TRUE(PaletteCatalog::LoadForProject(project, catalog.string()).ok());
  EXPECT_FALSE(PaletteCatalog::LoadForProject(project, "../catalog.json").ok());
  std::ofstream(root / "outside.json") << text;
  EXPECT_FALSE(
      PaletteCatalog::LoadForProject(project, (root / "outside.json").string())
          .ok());
  std::error_code symlink_error;
  fs::create_symlink(root / "outside.json", root / "project/escape.json",
                     symlink_error);
  if (!symlink_error)
    EXPECT_FALSE(PaletteCatalog::LoadForProject(project, "escape.json").ok());
  EXPECT_FALSE(
      PaletteCatalog::LoadForProject(project, "C:\\outside.json").ok());
  {
    std::ifstream stream(catalog);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(stream), {}), text);
  }
  fs::remove_all(root);
}

TEST(PaletteCatalogTest, ParsesOptionalDirectSheetsField) {
  auto doc = Document();
  doc["entries"][0]["usages"][0]["sheets"] = {"0xDF", 225};
  auto parsed = PaletteCatalog::Parse(doc.dump());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->entries()[0].usages[0].sheets.size(), 2u);
  EXPECT_EQ(parsed->entries()[0].usages[0].sheets[0], 0xDF);
  EXPECT_EQ(parsed->entries()[0].usages[0].sheets[1], 225);
}

TEST(PaletteCatalogTest, ResolvesSensibleDefaultsAcrossAllGroupsAndRows) {
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "ow_main", 0),
            "Light World Main");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "ow_main", 1),
            "Dark World Main");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "ow_main", 21),
            "Overworld Main $15");
  EXPECT_EQ(PaletteCatalog::ResolveSubpaletteLabel(nullptr, "ow_main", 0, 0),
            "BG2 Terrain & Cliffs");
  EXPECT_EQ(PaletteCatalog::ResolveSubpaletteLabel(nullptr, "ow_main", 0, 4),
            "BG6 Grass & Foliage");

  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "ow_aux", 0),
            "Light World Aux $00 (Default)");
  EXPECT_EQ(PaletteCatalog::ResolveSubpaletteLabel(nullptr, "ow_aux", 0, 2),
            "Aux Bank 2 (Accents / Trim)");

  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "ow_animated", 7),
            "Light World Water Animated $07");
  EXPECT_EQ(
      PaletteCatalog::ResolveSubpaletteLabel(nullptr, "ow_animated", 7, 0),
      "CGRAM Row 7 (Water / Lava / Glow)");

  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "dungeon_main", 2),
            "Eastern Palace");
  EXPECT_EQ(
      PaletteCatalog::ResolveSubpaletteLabel(nullptr, "dungeon_main", 2, 1),
      "CGRAM Row 3 (Upper Walls)");

  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "global_sprites", 0),
            "Global Sprites (Light World)");
  EXPECT_EQ(
      PaletteCatalog::ResolveSubpaletteLabel(nullptr, "global_sprites", 0, 3),
      "OBJ4 (Green / Followers & Guards)");

  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "sprites_aux1", 0),
            "Sprites Aux 1 ($00)");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "sprites_aux2", 3),
            "Sprites Aux 2 ($03)");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "sprites_aux3", 10),
            "Sprites Aux 3 ($0A)");

  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "armors", 0),
            "Green Mail");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "swords", 1),
            "Master Sword");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "shields", 2),
            "Mirror Shield");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "hud", 0), "HUD Main");
  EXPECT_EQ(PaletteCatalog::ResolveSubpaletteLabel(nullptr, "hud", 0, 1),
            "HUD Row 1 (Item Icons & Text)");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "grass", 0),
            "Grass Colors (LW / DW / Special)");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "3d_object", 0),
            "Triforce");
  EXPECT_EQ(PaletteCatalog::ResolvePaletteLabel(nullptr, "ow_mini_map", 1),
            "Dark World Mini-Map");
  EXPECT_EQ(
      PaletteCatalog::ResolveSubpaletteLabel(nullptr, "ow_mini_map", 0, 7),
      "Mini-Map Bank 7 (CGRAM Row 7)");
}

TEST(PaletteCatalogTest, EditsLabelsAndRoundTripsSubpaletteLabelsThroughJson) {
  auto parsed = PaletteCatalog::Parse(Document().dump());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  PaletteCatalog catalog = std::move(*parsed);

  // Override existing entry label and add subpalette row labels.
  ASSERT_TRUE(
      catalog.SetPaletteLabel("global_sprites", 0, "  Kalyxo Sprites  ").ok());
  EXPECT_EQ(catalog.GetPaletteLabel("global_sprites", 0), "Kalyxo Sprites");
  EXPECT_TRUE(catalog.HasCustomPaletteLabel("global_sprites", 0));

  ASSERT_TRUE(
      catalog.SetSubpaletteLabel("global_sprites", 0, 3, "Impa & Guards").ok());
  EXPECT_TRUE(catalog.HasCustomSubpaletteLabel("global_sprites", 0, 3));
  EXPECT_EQ(catalog.GetSubpaletteLabel("global_sprites", 0, 3),
            "Impa & Guards");
  EXPECT_FALSE(catalog.HasCustomSubpaletteLabel("global_sprites", 0, 1));
  EXPECT_EQ(catalog.GetSubpaletteLabel("global_sprites", 0, 1),
            "OBJ2 (Blue / Soldiers & NPCs)");

  // Add labels on previously uncatalogued groups including extended OW and HUD/Shields.
  ASSERT_TRUE(catalog.SetPaletteLabel("ow_main", 21, "Eon Abyss Special").ok());
  ASSERT_TRUE(
      catalog.SetSubpaletteLabel("ow_main", 21, 2, "Willow Foliage").ok());
  ASSERT_TRUE(
      catalog.SetSubpaletteLabel("dungeon_main", 2, 0, "Windmill Wood Floor")
          .ok());
  ASSERT_TRUE(catalog.SetPaletteLabel("hud", 0, "Oracle HUD").ok());
  ASSERT_TRUE(catalog.SetSubpaletteLabel("hud", 0, 1, "Shields & Icons").ok());
  ASSERT_TRUE(
      catalog.SetPaletteLabel("shields", 2, "Oracle Mirror Shield").ok());

  // Filter matches subpalette label and hex index.
  EXPECT_EQ(catalog.Filter("Willow Foliage").size(), 1u);
  EXPECT_EQ(catalog.Filter("$15").size(), 1u);

  const std::string serialized = catalog.Serialize();
  auto reloaded = PaletteCatalog::Parse(serialized);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(reloaded->game_id(), "oracle");
  EXPECT_EQ(reloaded->GetPaletteLabel("global_sprites", 0), "Kalyxo Sprites");
  EXPECT_EQ(reloaded->GetSubpaletteLabel("global_sprites", 0, 3),
            "Impa & Guards");
  EXPECT_EQ(reloaded->GetPaletteLabel("ow_main", 21), "Eon Abyss Special");
  EXPECT_EQ(reloaded->GetSubpaletteLabel("ow_main", 21, 2), "Willow Foliage");
  EXPECT_EQ(reloaded->GetPaletteLabel("dungeon_main", 2), "Eastern Palace");
  EXPECT_EQ(reloaded->GetSubpaletteLabel("dungeon_main", 2, 0),
            "Windmill Wood Floor");
  EXPECT_EQ(reloaded->GetPaletteLabel("hud", 0), "Oracle HUD");
  EXPECT_EQ(reloaded->GetSubpaletteLabel("hud", 0, 1), "Shields & Icons");
  EXPECT_EQ(reloaded->GetPaletteLabel("shields", 2), "Oracle Mirror Shield");

  // Clearing auto-created subpalette-only entry removes it cleanly; clearing
  // curated entry preserves usages.
  ASSERT_TRUE(reloaded->ClearSubpaletteLabel("dungeon_main", 2, 0).ok());
  EXPECT_EQ(reloaded->FindEntry("dungeon_main", 2), nullptr);
  ASSERT_TRUE(reloaded->ClearPaletteLabel("global_sprites", 0).ok());
  ASSERT_NE(reloaded->FindEntry("global_sprites", 0), nullptr);
  EXPECT_EQ(reloaded->FindEntry("global_sprites", 0)->usages.size(), 1u);
}

TEST(PaletteCatalogTest, RejectsInvalidMutationsAndMalformedSubpaletteLabels) {
  PaletteCatalog catalog;
  EXPECT_FALSE(catalog.SetPaletteLabel("missing_group", 0, "Bad").ok());
  EXPECT_FALSE(
      catalog.SetPaletteLabel("global_sprites", 2, "Out of range").ok());
  EXPECT_FALSE(catalog.SetSubpaletteLabel("hud", 0, -1, "Neg").ok());
  EXPECT_FALSE(catalog.SetSubpaletteLabel("hud", 0, 64, "Too high").ok());
  EXPECT_FALSE(
      catalog.SetPaletteLabel("hud", 0, std::string_view("a\0b", 3)).ok());

  for (const auto& bad_sub : json::array(
           {json("not_an_object"), json({{"00", "Leading zero"}}),
            json({{"-1", "Negative"}}), json({{"64", "Too big"}}),
            json({{"0", ""}}), json({{"0", "   "}}), json({{"0", 123}})})) {
    auto bad = Document();
    bad["entries"][0]["subpalette_labels"] = bad_sub;
    EXPECT_FALSE(PaletteCatalog::Parse(bad.dump()).ok()) << bad_sub;
  }
}

TEST(PaletteCatalogTest, SavesAtomicallyInsideProjectAndBlocksEscapes) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze_palette_save_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "project");
  const auto project = (root / "project/game.yaze").string();

  PaletteCatalog catalog;
  catalog.set_game_id("oracle");
  ASSERT_TRUE(catalog.SetPaletteLabel("swords", 3, "Gilded Blade").ok());
  ASSERT_TRUE(
      catalog.SetSubpaletteLabel("ow_main", 0, 4, "Emerald Grass").ok());

  // Creates nested directory inside project when missing on disk.
  ASSERT_TRUE(
      catalog.SaveForProject(project, "Data/graphics/palette_catalog.json")
          .ok());
  auto loaded = PaletteCatalog::LoadForProject(
      project, "Data/graphics/palette_catalog.json");
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->GetPaletteLabel("swords", 3), "Gilded Blade");
  EXPECT_EQ(loaded->GetSubpaletteLabel("ow_main", 0, 4), "Emerald Grass");

  // Blocks traversal and out-of-project escapes on write.
  EXPECT_FALSE(catalog.SaveForProject(project, "../escape.json").ok());
  EXPECT_FALSE(
      catalog.SaveForProject(project, (root / "outside.json").string()).ok());
  EXPECT_FALSE(catalog.SaveForProject(project, "C:\\outside.json").ok());

  fs::remove_all(root);
}

TEST(PaletteCatalogTest,
     FormatsDisplayLabelsGroupNamesAndExtendedOverworldEntries) {
  // Null catalog safely falls back to defaults and hex formatting.
  EXPECT_EQ(PaletteCatalog::FormatPaletteLabel(nullptr, "ow_main", 0),
            "$00 Light World Main");
  EXPECT_EQ(PaletteCatalog::FormatSubpaletteLabel(nullptr, "ow_main", 0, 4),
            "Row 5: BG6 Grass & Foliage");
  EXPECT_EQ(PaletteCatalog::DefaultGroupDisplayName("ow_mini_map"), "Mini Map");
  EXPECT_EQ(PaletteCatalog::DefaultGroupDisplayName("3d_object"), "3D Objects");
  EXPECT_EQ(PaletteCatalog::DefaultGroupDisplayName("custom_unknown"),
            "custom_unknown");
  EXPECT_EQ(PaletteCatalog::DefaultSubpaletteCount("ow_main"), 5);
  EXPECT_EQ(PaletteCatalog::DefaultSubpaletteCount("dungeon_main"), 6);
  EXPECT_EQ(PaletteCatalog::DefaultSubpaletteCount("global_sprites"), 4);

  PaletteCatalog catalog;
  catalog.set_game_id("oracle");
  // Extended ZSCustomOverworld slots (indices >= legacy table) + special world
  // groups survive JSON Serialize -> Parse round-trip.
  ASSERT_TRUE(catalog.SetPaletteLabel("ow_main", 0x20, "Lyra Sea Deep").ok());
  ASSERT_TRUE(
      catalog.SetSubpaletteLabel("ow_main", 0x20, 0, "Coral Reef").ok());
  ASSERT_TRUE(catalog.SetPaletteLabel("ow_aux", 0x24, "Eon Cliff Aux").ok());
  ASSERT_TRUE(
      catalog.SetPaletteLabel("ow_animated", 0x18, "Abyss Tide Glow").ok());

  EXPECT_EQ(catalog.FormatPaletteDisplayLabel("ow_main", 0x20),
            "$20 Lyra Sea Deep");
  EXPECT_EQ(catalog.FormatSubpaletteDisplayLabel("ow_main", 0x20, 0),
            "Row 1: Coral Reef");

  const std::string json_text = catalog.Serialize();
  auto reloaded = PaletteCatalog::Parse(json_text);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(reloaded->GetPaletteLabel("ow_main", 0x20), "Lyra Sea Deep");
  EXPECT_EQ(reloaded->GetSubpaletteLabel("ow_main", 0x20, 0), "Coral Reef");
  EXPECT_EQ(reloaded->GetPaletteLabel("ow_aux", 0x24), "Eon Cliff Aux");
  EXPECT_EQ(reloaded->GetPaletteLabel("ow_animated", 0x18), "Abyss Tide Glow");

  // Whitespace-only label clears the custom override back to default.
  ASSERT_TRUE(reloaded->SetPaletteLabel("ow_aux", 0x24, "   ").ok());
  EXPECT_FALSE(reloaded->HasCustomPaletteLabel("ow_aux", 0x24));
  EXPECT_EQ(reloaded->FindEntry("ow_aux", 0x24), nullptr);
}
}  // namespace
}  // namespace yaze::core
