#include "zelda3/sprite/sprite_directory.h"

#include <cstdlib>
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

TEST(SpriteDirectoryTest, AreaRolesNeedExactTilesOrAnExplicitWholeMapRule) {
  auto parsed = ParseProjectSpriteCatalog(R"json({
    "format":"oracle_sprite_catalog_v1","sprites":{"$2F":{
      "variants":[{"display_label":"Ground","subtype":0},
                  {"display_label":"Cloud","subtype":4},
                  {"display_label":"Inside","subtype":5,"world_scope":"UW"},
                  {"display_label":"Outside","subtype":6,"world_scope":"OW"}],
      "overworld_roles":[{"map":134,"x":29,"y":15,"subtype":4},
                          {"map":141,"subtype":6}]}}})json");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& actor = parsed->at(0x2F);
  ASSERT_NE(actor.OverworldVariant(0x86, 29, 15), nullptr);
  EXPECT_EQ(actor.OverworldVariant(0x86, 29, 15)->label, "Cloud");
  EXPECT_EQ(actor.OverworldVariant(0x86, 28, 15), nullptr);
  EXPECT_EQ(actor.OverworldVariant(0x85, 29, 15), nullptr);
  ASSERT_NE(actor.OverworldVariant(0x8D, 1, 2), nullptr);
  EXPECT_EQ(actor.OverworldVariant(0x8D, 1, 2)->label, "Outside");
  EXPECT_EQ(actor.OverworldVariant(0x8D, -1, 2), nullptr);
  EXPECT_EQ(actor.VariantSummary(true).find("Outside"), std::string::npos);
  EXPECT_EQ(actor.VariantSummary(false).find("Inside"), std::string::npos);
  EXPECT_NE(actor.VariantSummary(false).find("Ground"), std::string::npos);
}

TEST(SpriteDirectoryTest, RejectsAmbiguousIncompleteAndMissingRoles) {
  for (const auto* role :
       {R"({"map":0,"x":2,"subtype":0})",
        R"({"map":0,"x":32,"y":2,"subtype":0})", R"({"map":192,"subtype":0})",
        R"({"map":0,"subtype":1})", R"({"map":0,"subtype":2})",
        R"({"map":0,"subtype":0},{"map":0,"x":1,"y":1,"subtype":0})",
        R"({"map":0,"subtype":0,"state":1})"}) {
    const std::string doc =
        std::string(R"({"format":"oracle_sprite_catalog_v1","sprites":{"$12":{
      "variants":[{"display_label":"Ground","subtype":0},
                  {"display_label":"Inside","subtype":1,"world_scope":"UW"}],
      "overworld_roles":[)") +
        role + "]}}}";
    EXPECT_FALSE(ParseProjectSpriteCatalog(doc).ok()) << role;
  }
  auto plain = ParseProjectSpriteCatalog(kCatalog);
  ASSERT_TRUE(plain.ok());
  EXPECT_EQ(plain->at(3).OverworldVariant(0, 0, 0), nullptr);
}

TEST(SpriteDirectoryTest, RealProjectLoomiRidersAndVillagers) {
  const char* file = std::getenv("YAZE_TEST_ROLE_CATALOG");
  if (!file || !*file)
    GTEST_SKIP()
        << "Set YAZE_TEST_ROLE_CATALOG to the generated Oracle catalog";
  auto loaded = LoadProjectSpriteCatalog(file);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_TRUE(loaded->contains(0x2F));
  const auto& actor = loaded->at(0x2F);
  ASSERT_EQ(actor.overworld_roles.size(), 10u);
  for (const auto& role : actor.overworld_roles) {
    auto* v = actor.OverworldVariant(role.map, role.x < 0 ? 0 : role.x,
                                     role.y < 0 ? 0 : role.y);
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(v->subtype, role.subtype);
  }
  ASSERT_NE(actor.OverworldVariant(0x86, 3, 21), nullptr);
  EXPECT_EQ(actor.OverworldVariant(0x86, 3, 21)->subtype, 5);
  ASSERT_NE(actor.OverworldVariant(0x86, 15, 18), nullptr);
  EXPECT_EQ(actor.OverworldVariant(0x86, 15, 18)->subtype, 3);
  EXPECT_EQ(actor.OverworldVariant(0x86, 3, 20), nullptr);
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

TEST(SpriteDirectoryTest, ParsesNpcRosterAndLooksUpTradeSteps) {
  constexpr char kRoster[] = R"json({
    "format": "oracle_npc_roster_v1",
    "schema_version": 1,
    "default_palette": "lw_sp4_universal",
    "default_palette_rom_pc": "0x1BD272",
    "sprite_id": "$30",
    "trade_steps": [
      {"step": 1, "hex": "$01", "key": "bottle", "const": "!Trade_Bottle",
       "label": "Empty Bottle"}
    ],
    "npcs": [
      {
        "npc_id": "donor_villager",
        "label": "Town Donor",
        "sprite_id": "$30",
        "subtype": 4,
        "subtype_hex": "$04",
        "subtype_const": "!Sub_TownDonor",
        "active": true,
        "pack_id": 2,
        "asset_id": "npc_town_donor",
        "editable_png": "Data/graphics/npcs/town_donor_editable.png",
        "compiled_4bpp": "Data/graphics/npcs/town_donor.4bpp",
        "bank": "$6B",
        "donor_source": "mc_pack_04.png",
        "size_px": [16, 24],
        "oam_slots": 4,
        "npc_role": "trade",
        "trade_step": 1,
        "trade_give_step": 2,
        "message_ids": ["0x0210", 529],
        "schedule": [
          {"area": "$23", "start_hour": 6, "end_hour": 18,
           "flags_req": "$00", "facing": 1, "x": "$0400", "y": "$0500"}
        ],
        "notes": "Stands by the fountain."
      },
      {
        "npc_id": "inactive_catalog",
        "label": "Catalog Donor",
        "sprite_id": "$30",
        "subtype": -1,
        "active": false,
        "pack_id": -1,
        "asset_id": "npc_catalog_donor",
        "editable_png": "Data/graphics/npcs/catalog_editable.png",
        "npc_role": "ambient",
        "trade_step": -1,
        "trade_give_step": -1
      }
    ]
  })json";

  const auto parsed = ParseProjectNpcRoster(kRoster);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->schema_version, 1);
  EXPECT_EQ(parsed->default_sprite_id, 0x30);
  EXPECT_EQ(parsed->TradeStepLabel(1), "Empty Bottle");
  EXPECT_EQ(parsed->TradeStepLabel(99), "");
  const auto for_30 = parsed->NpcsForSprite(0x30);
  ASSERT_EQ(for_30.size(), 2u);
  EXPECT_TRUE(for_30[0]->active);
  EXPECT_EQ(for_30[0]->bank, "$6B");
  EXPECT_EQ(for_30[0]->width_px, 16);
  EXPECT_EQ(for_30[0]->height_px, 24);
  EXPECT_EQ(for_30[0]->message_ids, (std::vector<int>{0x0210, 529}));
  ASSERT_EQ(for_30[0]->schedule.size(), 1u);
  EXPECT_EQ(for_30[0]->schedule[0].start_hour, 6);
  EXPECT_FALSE(for_30[1]->active);
  EXPECT_EQ(for_30[1]->subtype, -1);

  EXPECT_FALSE(
      ParseProjectNpcRoster(R"({"format":"bad","schema_version":1})").ok());
  EXPECT_FALSE(ParseProjectNpcRoster(
                   R"({"format":"oracle_npc_roster_v1","schema_version":2})")
                   .ok());
  EXPECT_FALSE(ParseProjectNpcRoster(
                   R"({"format":"oracle_npc_roster_v1","schema_version":1,
              "npcs":[{"npc_id":"x","sprite_id":"$10",
                       "schedule":[{"start_hour":24}]}]})")
                   .ok());
  auto missing =
      LoadProjectNpcRoster(fs::temp_directory_path() / "no_such_roster.json");
  ASSERT_TRUE(missing.ok());
  EXPECT_TRUE(missing->empty());
}

}  // namespace
}  // namespace yaze::zelda3
