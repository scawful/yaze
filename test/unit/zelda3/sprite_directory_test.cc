#include "zelda3/sprite/sprite_directory.h"

#include <filesystem>
#include <fstream>

#include "gtest/gtest.h"

namespace yaze::zelda3 {
namespace {
namespace fs = std::filesystem;

constexpr char kCatalog[] = R"json({
  "format": "oracle_sprite_catalog_v1",
  "sprites": {
    "$03": {"id_hex": "$03", "id_dec": 3, "primary_name": "Sprite_Portal",
            "yaze_label": "Portal (Auto / Orange / Blue)",
            "group": "portal_sprite",
            "paths": ["Sprites/Objects/portal_sprite.asm"],
            "asm_names": ["Sprite_Portal"],
            "variants": [
              {"subtype": 0, "display_label": "Portal (Auto)",
               "subtype_const": "!Sub_Portal_Auto", "world_scope": "Any",
               "room_scope": "Any", "notes": "bolt",
               "placement_notes": "Spawned by the Portal Rod"},
              {"subtype": 1, "display_label": "Portal (Orange)"}
            ]},
    "$F5": {"id_dec": 245, "primary_name": "Sprite_Example"}
  }
})json";

std::array<std::string, 256> Names() {
  std::array<std::string, 256> names;
  for (int i = 0; i < 256; ++i)
    names[i] = "XX Thing";
  names[0x03] = "03 No Pointer (Empty";
  names[0x05] = "05 Pull Switch (unused";
  names[0x0B] = "0B Chicken";
  names[0xF5] = "F5";
  return names;
}

TEST(SpriteDirectoryTest, CleansVanillaNames) {
  EXPECT_EQ(CleanVanillaSpriteName("0B Chicken"), "Chicken");
  EXPECT_EQ(CleanVanillaSpriteName("04 Pull Switch (good"),
            "Pull Switch (good)");
  EXPECT_EQ(CleanVanillaSpriteName("F5"), "");
  EXPECT_TRUE(IsUnusedVanillaSpriteName(""));
  EXPECT_TRUE(IsUnusedVanillaSpriteName("Pull Switch (unused)"));
  EXPECT_FALSE(IsUnusedVanillaSpriteName("Chicken"));
}

TEST(SpriteDirectoryTest, BuildsOneEntryPerIdWithStatus) {
  auto project = ParseProjectSpriteCatalog(kCatalog);
  ASSERT_TRUE(project.ok()) << project.status();
  ASSERT_EQ(project->size(), 2u);

  const auto directory = BuildSpriteDirectory(Names(), *project);
  ASSERT_EQ(directory.size(), 256u);
  for (int id = 0; id < 256; ++id)
    EXPECT_EQ(directory[id].id, id);

  const auto& chicken = directory[0x0B];
  EXPECT_EQ(chicken.status, SpriteIdStatus::kVanilla);
  EXPECT_EQ(chicken.DisplayName(), "Chicken");

  // $03 carries a vanilla name, so project code there overrides it.
  const auto& portal = directory[0x03];
  EXPECT_EQ(portal.status, SpriteIdStatus::kOverridden);
  EXPECT_EQ(portal.DisplayName(), "Portal (Auto / Orange / Blue)");
  EXPECT_EQ(portal.vanilla_name, "No Pointer (Empty)");
  ASSERT_EQ(portal.variants.size(), 2u);
  EXPECT_EQ(portal.variants[0].subtype_const, "!Sub_Portal_Auto");
  EXPECT_EQ(portal.variants[0].placement_notes, "Spawned by the Portal Rod");
  EXPECT_EQ(portal.variants[1].label, "Portal (Orange)");
  ASSERT_EQ(portal.source_paths.size(), 1u);

  // $F5 is a bare vanilla row, so project code there is a new sprite.
  EXPECT_EQ(directory[0xF5].status, SpriteIdStatus::kNew);
  EXPECT_EQ(directory[0xF5].DisplayName(), "Sprite_Example");
  EXPECT_EQ(directory[0x05].status, SpriteIdStatus::kVanilla);
  EXPECT_EQ(directory[0x05].DisplayName(), "Pull Switch (unused)");
}

TEST(SpriteDirectoryTest, RejectsUnknownFormatAndBadIds) {
  EXPECT_FALSE(ParseProjectSpriteCatalog("{}").ok());
  EXPECT_FALSE(ParseProjectSpriteCatalog("not json").ok());
  EXPECT_FALSE(ParseProjectSpriteCatalog(
                   R"({"format":"oracle_sprite_catalog_v1",
                       "sprites":{"$1FF":{}}})")
                   .ok());
}

TEST(SpriteDirectoryTest, MissingCatalogFileIsEmpty) {
  auto entries =
      LoadProjectSpriteCatalog(fs::temp_directory_path() / "no_such.json");
  ASSERT_TRUE(entries.ok());
  EXPECT_TRUE(entries->empty());
}

TEST(SpriteNotesTest, RoundTripsNotesAndIdeas) {
  SpriteNotesMap notes;
  notes[0x73].note = "Uncle stand-in";
  SpriteIdea idea;
  idea.kind = SpriteIdeaKind::kHintNpc;
  idea.title = "Swamp hint";
  idea.text = "The frogs know a way.";
  idea.author = "Ridoyie";
  idea.message_id = 0x234;
  notes[0x73].ideas.push_back(idea);
  notes[0x10] = SpriteNotes{};  // Empty entries are dropped.

  const std::string text = SerializeSpriteNotes(notes);
  EXPECT_NE(text.find("\"0x73\""), std::string::npos);
  EXPECT_NE(text.find("\"0x0234\""), std::string::npos);
  EXPECT_EQ(text.find("\"0x10\""), std::string::npos);

  auto parsed = ParseSpriteNotes(text);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->size(), 1u);
  const auto& entry = parsed->at(0x73);
  EXPECT_EQ(entry.note, "Uncle stand-in");
  ASSERT_EQ(entry.ideas.size(), 1u);
  EXPECT_EQ(entry.ideas[0].kind, SpriteIdeaKind::kHintNpc);
  EXPECT_EQ(entry.ideas[0].title, "Swamp hint");
  EXPECT_EQ(entry.ideas[0].author, "Ridoyie");
  EXPECT_EQ(entry.ideas[0].message_id, 0x234);
}

TEST(SpriteNotesTest, RejectsBadDocuments) {
  EXPECT_FALSE(ParseSpriteNotes("[]").ok());
  EXPECT_FALSE(ParseSpriteNotes(R"({"sprites":[]})").ok());
  EXPECT_FALSE(ParseSpriteNotes(R"({"sprites":{"zz":{}}})").ok());
  EXPECT_FALSE(ParseSpriteNotes(R"({"sprites":{"0x10":{"ideas":3}}})").ok());
}

TEST(SpriteNotesTest, SavesThroughTempFileAndReloads) {
  const fs::path dir = fs::temp_directory_path() / "yaze_sprite_notes_test";
  fs::create_directories(dir);
  const fs::path path = dir / kSpriteNotesFileName;
  fs::remove(path);

  auto missing = LoadSpriteNotesFile(path);
  ASSERT_TRUE(missing.ok());
  EXPECT_TRUE(missing->empty());

  SpriteNotesMap notes;
  notes[0xF5].note = "New Oracle ID";
  ASSERT_TRUE(SaveSpriteNotesFile(path, notes).ok());
  EXPECT_FALSE(fs::exists(fs::path(path.string() + ".tmp")));
  auto loaded = LoadSpriteNotesFile(path);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->at(0xF5).note, "New Oracle ID");
  fs::remove_all(dir);
}

}  // namespace
}  // namespace yaze::zelda3
