#include "app/editor/message/message_context_index.h"
#include "app/editor/message/message_list_query.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "test_utils/expanded_entrance_fixture.h"

namespace yaze::editor {
namespace {

// Fixture ASM modeled on common ALTTP hack patterns. No project content.
constexpr char kSymbols[] = R"(
Sprite_ShowSolicitedMessageIfPlayerFacing = $05E1A7
Sprite_ShowMessageUnconditional = $05E219
Sprite_Merchant = $07
GameState = $7EF3C5
)";

constexpr char kMacros[] = R"(
macro ShowSolicitedMessage(message_id)
  LDY.b #(<message_id>)>>8
  LDA.b #<message_id>
  JSL Sprite_ShowSolicitedMessageIfPlayerFacing
endmacro

macro ShowMessageOnContact(message_id)
  LDY.b #(<message_id>)>>8
  LDA.b #<message_id>
  JSL $05E1F0 ; Sprite_ShowMessageOnContact
endmacro

macro TalkTwice(id)
  %ShowSolicitedMessage(<id>)
endmacro

macro PlainTalk()
  JSL Sprite_ShowMessageUnconditional
endmacro
)";

constexpr char kMerchant[] = R"(
!SPRID = Sprite_Merchant
!MerchantMsg_Greeting = $0123

Sprite_Merchant_Main:
{
  LDA $8A : CMP #$23 : BNE .not_here
  LDA.l GameState : CMP.b #$02 : BCC .not_here
  LDY.b #!MerchantMsg_Greeting>>8 : LDA.b #!MerchantMsg_Greeting&$FF
  JSL Sprite_ShowSolicitedMessageIfPlayerFacing
  .not_here
  RTS
}

Sprite_Merchant_Shop:
  %ShowSolicitedMessage($0107) ; shop prompt
  %ShowMessageOnContact($0034)
  %TalkTwice($0201)
  LDA.b #$D4
  JSL Sprite_ShowSolicitedMessageIfPlayerFacing
  LDY.b #$00 : LDA.b #$09
  %PlainTalk()
  RTS

Sprite_Merchant_Lookup:
  LDA.w .messages, Y
  JSL Sprite_ShowSolicitedMessageIfPlayerFacing
  RTS
)";

constexpr char kCutscene[] = R"(
!ArrivalVoiceMsg = $0145

Cutscene_Arrival:
  LDA $A0 : CMP.b #$12 : BNE +
  REP #$20
  LDA.w #$001F : STA.w $1CF0
  LDA.w #!ArrivalVoiceMsg : STA $1CF0
  SEP #$20
  LDA.b #$45 : STA.w $1CF0
  LDA.b #$01 : STA.w $1CF1
+ RTL

Quest_MsgTable:
  dw $00AD ; [00] parcel quest start
  dw $00AE, $FFFF
  dw $00AF ; [03] parcel quest done

Cutscene_Talk:
  LDA.l .message, X : STA.w $1CF0
  RTL
  .message
  dw $0300, $0301
)";

std::vector<AsmSourceFile> FixtureSources() {
  return {{"Core/symbols.asm", kSymbols},
          {"Core/macros.asm", kMacros},
          {"Sprites/merchant.asm", kMerchant},
          {"Story/cutscene.asm", kCutscene}};
}

class MessageContextIndexTest : public ::testing::Test {
 protected:
  void SetUp() override {
    index_.set_max_message_id(0x3FF);
    index_.AddAsmSources(FixtureSources());
  }

  std::vector<const MessageReference*> Refs(int id, MessageRefKind kind) {
    std::vector<const MessageReference*> out;
    for (const auto* ref : index_.ReferencesFor(id)) {
      if (ref->kind == kind)
        out.push_back(ref);
    }
    return out;
  }

  MessageContextIndex index_;
};

TEST_F(MessageContextIndexTest, FindsCallWithDefineExpressionsAndContext) {
  const auto refs = Refs(0x0123, MessageRefKind::kSprite);
  ASSERT_EQ(refs.size(), 1u);
  const auto& ref = *refs[0];
  EXPECT_EQ(ref.Location(), "Sprites/merchant.asm:10");
  EXPECT_EQ(ref.routine, "Sprite_Merchant_Main");
  EXPECT_EQ(ref.detail, "Sprite_ShowSolicitedMessageIfPlayerFacing");
  EXPECT_EQ(ref.sprite_id, 0x07);
  EXPECT_EQ(ref.sprite_expr, "Sprite_Merchant");
  EXPECT_FALSE(ref.high_byte_assumed);
  EXPECT_EQ(ref.overworld_areas, std::vector<int>{0x23});
  ASSERT_EQ(ref.gates.size(), 1u);
  EXPECT_EQ(ref.gates[0], "GameState ($7EF3C5) compared with $02");

  // The named constant is listed too.
  const auto defines = Refs(0x0123, MessageRefKind::kDefine);
  ASSERT_EQ(defines.size(), 1u);
  EXPECT_EQ(defines[0]->routine, "!MerchantMsg_Greeting");
  EXPECT_EQ(defines[0]->line, 3);
}

TEST_F(MessageContextIndexTest, ExpandsMessageMacrosIncludingNestedOnes) {
  const auto shop = Refs(0x0107, MessageRefKind::kSprite);
  ASSERT_EQ(shop.size(), 1u);
  EXPECT_EQ(shop[0]->detail, "%ShowSolicitedMessage");
  EXPECT_EQ(shop[0]->comment, "shop prompt");
  EXPECT_EQ(shop[0]->routine, "Sprite_Merchant_Shop");

  // JSL $05E1F0 resolves by address, not by name.
  ASSERT_EQ(Refs(0x0034, MessageRefKind::kSprite).size(), 1u);
  const auto nested = Refs(0x0201, MessageRefKind::kSprite);
  ASSERT_EQ(nested.size(), 1u);
  EXPECT_EQ(nested[0]->detail, "%TalkTwice");
}

TEST_F(MessageContextIndexTest, LowByteOnlyCallsAreFlagged) {
  const auto refs = Refs(0x00D4, MessageRefKind::kSprite);
  ASSERT_EQ(refs.size(), 1u);
  EXPECT_TRUE(refs[0]->high_byte_assumed);

  // A macro with no ID parameter uses the A/Y loads before it.
  const auto plain = Refs(0x0009, MessageRefKind::kSprite);
  ASSERT_EQ(plain.size(), 1u);
  EXPECT_EQ(plain[0]->detail, "%PlainTalk");
  EXPECT_FALSE(plain[0]->high_byte_assumed);
}

TEST_F(MessageContextIndexTest, SkipsNonImmediateLoads) {
  for (const auto& ref : index_.references()) {
    EXPECT_NE(ref.routine, "Sprite_Merchant_Lookup") << ref.Location();
  }
}

TEST_F(MessageContextIndexTest, FindsDirectMessageRamWrites) {
  const auto wide = Refs(0x001F, MessageRefKind::kCode);
  ASSERT_EQ(wide.size(), 1u);
  EXPECT_EQ(wide[0]->rooms, std::vector<int>{0x12});
  EXPECT_FALSE(wide[0]->high_byte_assumed);

  // A 16-bit load of a define, then low byte to $1CF0 with the high byte
  // written to $1CF1 right after.
  const auto named = Refs(0x0145, MessageRefKind::kCode);
  ASSERT_EQ(named.size(), 2u);
  EXPECT_EQ(named[0]->Location(), "Story/cutscene.asm:8");
  EXPECT_EQ(named[1]->Location(), "Story/cutscene.asm:10");
  EXPECT_FALSE(named[1]->high_byte_assumed);
  ASSERT_EQ(Refs(0x0145, MessageRefKind::kDefine).size(), 1u);
}

TEST_F(MessageContextIndexTest, ReadsMessageTablesWithIndexAndComment) {
  const auto start = Refs(0x00AD, MessageRefKind::kTable);
  ASSERT_EQ(start.size(), 1u);
  EXPECT_EQ(start[0]->routine, "Quest_MsgTable");
  EXPECT_EQ(start[0]->indices, std::vector<int>{0});
  EXPECT_EQ(start[0]->comment, "[00] parcel quest start");

  const auto done = Refs(0x00AF, MessageRefKind::kTable);
  ASSERT_EQ(done.size(), 1u);
  EXPECT_EQ(done[0]->indices, std::vector<int>{3});  // $FFFF still counts.

  const auto local = Refs(0x0301, MessageRefKind::kTable);
  ASSERT_EQ(local.size(), 1u);
  EXPECT_EQ(local[0]->routine, "Cutscene_Talk.message");
}

TEST(MessageContextIndexRomTest, AggregatesRomTableEntries) {
  std::vector<uint8_t> rom(0x100, 0xFF);
  const std::vector<MessageRomTableSpec> tables = {
      {MessageRefKind::kSign, "Signs", 0x10, 4},
      {MessageRefKind::kTelepathy, "Telepathy", 0x40, 2},
  };
  auto put = [&](size_t offset, int id) {
    rom[offset] = id & 0xFF;
    rom[offset + 1] = (id >> 8) & 0xFF;
  };
  put(0x10, 0x00A7);
  put(0x12, 0x0150);
  put(0x14, 0x00A7);
  // 0x16 stays $FFFF: no message.
  put(0x40, 0x0150);
  put(0x42, 0x0151);

  MessageContextIndex index;
  index.AddRomTables(rom.data(), rom.size(), tables);
  const auto signs = index.ReferencesFor(0x00A7);
  ASSERT_EQ(signs.size(), 1u);
  EXPECT_EQ(signs[0]->kind, MessageRefKind::kSign);
  EXPECT_EQ(signs[0]->indices, (std::vector<int>{0, 2}));
  EXPECT_EQ(signs[0]->Location(), "Signs @ PC 0x000010");
  EXPECT_TRUE(signs[0]->from_rom());

  const auto shared = index.ReferencesFor(0x0150);
  ASSERT_EQ(shared.size(), 2u);
  EXPECT_EQ(shared[0]->kind, MessageRefKind::kSign);
  EXPECT_EQ(shared[1]->kind, MessageRefKind::kTelepathy);

  // A table past the end of the ROM is skipped.
  index.AddRomTables(rom.data(), 0x41, tables);
  EXPECT_EQ(index.ReferencesFor(0x0151).size(), 1u);
}

TEST(MessageContextIndexRomTest, DefaultTablesFollowOverworldVersion) {
  const auto vanilla = DefaultMessageRomTables(false);
  ASSERT_EQ(vanilla.size(), 3u);
  EXPECT_EQ(vanilla[0].pc_offset, 0x03F51Du);
  EXPECT_EQ(vanilla[0].count, 0x80);
  EXPECT_EQ(DefaultMessageRomTables(true)[0].pc_offset, 0x1417F8u);
  EXPECT_EQ(vanilla[1].kind, MessageRefKind::kTelepathy);
  EXPECT_EQ(vanilla[1].count, zelda3::kLegacyDungeonRoomCount);
  EXPECT_EQ(vanilla[2].kind, MessageRefKind::kItem);
}

TEST(MessageContextIndexRomTest,
     ExpandedDungeonRoomTablesUseSplitMessageTable) {
  std::vector<uint8_t> rom(0x200000, 0xFF);
  yaze::test::InstallExpandedEntranceLoader(rom);
  yaze::test::InstallExpandedRoomMetadata(rom, /*room_count=*/320,
                                          /*ext_spr_ptr_snes=*/0x0009EABC,
                                          /*ext_msg_tbl_snes=*/0x000FFEA0,
                                          /*ext_ent_count=*/255);
  auto put = [&](size_t offset, int id) {
    rom[offset] = static_cast<uint8_t>(id & 0xFF);
    rom[offset + 1] = static_cast<uint8_t>((id >> 8) & 0xFF);
  };
  put(zelda3::kLegacyMessagesIdDungeonPc + 0x002 * 2, 0x0111);
  put(0x07FEA0 + (0x128 - zelda3::kLegacyDungeonRoomCount) * 2, 0x0123);
  put(0x07FEA0 + (0x13F - zelda3::kLegacyDungeonRoomCount) * 2, 0x0124);

  const auto layout = zelda3::ResolveDungeonRoomLayout(rom);
  ASSERT_TRUE(layout.ok()) << layout.status();
  const auto tables = DefaultMessageRomTables(true, *layout);
  ASSERT_EQ(tables.size(), 4u);

  MessageContextIndex index;
  index.AddRomTables(rom.data(), rom.size(), tables);
  const auto legacy_refs = index.ReferencesFor(0x0111);
  ASSERT_EQ(legacy_refs.size(), 1u);
  EXPECT_EQ(legacy_refs[0]->indices, (std::vector<int>{0x002}));

  const auto first_expanded = index.ReferencesFor(0x0123);
  ASSERT_EQ(first_expanded.size(), 1u);
  EXPECT_EQ(first_expanded[0]->indices, (std::vector<int>{0x128}));

  const auto last_expanded = index.ReferencesFor(0x0124);
  ASSERT_EQ(last_expanded.size(), 1u);
  EXPECT_EQ(last_expanded[0]->indices, (std::vector<int>{0x13F}));
}

TEST(MessageNotesTest, RoundTripsAndRejectsBadKeys) {
  const std::map<int, std::string> notes = {{0x00AD, "Check the name"},
                                            {0x0201, ""}};
  const std::string text = SerializeMessageNotes(notes);
  EXPECT_NE(text.find("\"0x00AD\": \"Check the name\""), std::string::npos);
  EXPECT_EQ(text.find("0x0201"), std::string::npos);

  auto parsed = ParseMessageNotes(text);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->size(), 1u);
  EXPECT_EQ(parsed->at(0x00AD), "Check the name");

  auto dollar = ParseMessageNotes(R"({"notes":{"$01CB":"x"}})");
  ASSERT_TRUE(dollar.ok());
  EXPECT_EQ(dollar->at(0x01CB), "x");

  EXPECT_FALSE(ParseMessageNotes(R"({"notes":{"elder":"x"}})").ok());
  EXPECT_FALSE(ParseMessageNotes("[]").ok());
}

TEST(MessageNotesTest, FileRoundTripAndMissingFile) {
  const auto dir =
      std::filesystem::temp_directory_path() /
      ("yaze_message_notes_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  const auto path = dir / kMessageNotesFileName;
  std::filesystem::remove(path);

  auto missing = LoadMessageNotesFile(path);
  ASSERT_TRUE(missing.ok()) << missing.status();
  EXPECT_TRUE(missing->empty());

  ASSERT_TRUE(
      SaveMessageNotesFile(path, {{0x022F, "Lady in the garden"}}).ok());
  EXPECT_FALSE(std::filesystem::exists(path.string() + ".tmp"));
  auto loaded = LoadMessageNotesFile(path);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->at(0x022F), "Lady in the garden");

  {
    std::ofstream bad(path, std::ios::trunc);
    bad << "{not json";
  }
  EXPECT_FALSE(LoadMessageNotesFile(path).ok());
  std::filesystem::remove_all(dir);
}

TEST(MessageContextIndexJsonTest,
     IndexesNpcRosterQuestsStoryEventsAndRegistry) {
  namespace fs = std::filesystem;
  const fs::path root =
      fs::temp_directory_path() /
      ("yaze_msg_ctx_json_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "Data" / "npcs");
  fs::create_directories(root / "Data" / "planning");
  fs::create_directories(root / "Data" / "dialogue");

  {
    std::ofstream out(root / "Data" / "npcs" / "npc_roster.json",
                      std::ios::binary);
    out << R"json({
      "format": "npc_roster_v1",
      "schema_version": 1,
      "sprite_id": "$30",
      "trade_steps": [
        {"step": 5, "hex": "$05", "key": "chateau_brew", "label": "Chateau Brew"}
      ],
      "npcs": [
        {
          "npc_id": "ranch_girl",
          "label": "Ranch Girl (Milk Stand)",
          "sprite_id": "$30",
          "subtype": 1,
          "npc_role": "quest_giver",
          "trade_step": 5,
          "message_ids": ["$01BE", "$0108"],
          "schedule": [
            {"area": "$23", "start_hour": 8, "end_hour": 18}
          ],
          "placements": [
            {"kind": "ow", "id": "$11"},
            {"kind": "room", "id": "$0101"}
          ],
          "quest_ids": ["side_ranch_milk"]
        }
      ]
    })json";
  }
  {
    std::ofstream out(root / "Data" / "npcs" / "quest_tracker.json",
                      std::ios::binary);
    out << R"json({
      "format": "quest_tracker_v1",
      "schema_version": 1,
      "quests": [
        {
          "quest_id": "side_ranch_milk",
          "label": "Ranch Milk & Song of Time",
          "category": "side",
          "status": "shipped",
          "sram_symbol": "SideQuestFlags",
          "sram_address": "$7EF3D0",
          "bitmask": "$04",
          "stages": [
            {
              "stage_id": "deliver_powder",
              "label": "Deliver Magic Powder",
              "npc_id": "ranch_girl",
              "location_kind": "ow",
              "location_id": "$23",
              "required_items": ["Magic Powder"],
              "sets_flag": {
                "symbol": "SideQuestFlags",
                "address": "$7EF3D0",
                "bit_const": "!Side_RanchHealed"
              },
              "message_ids": ["$01BE"]
            },
            {
              "stage_id": "barn_reward",
              "label": "Barn Ocarina Gift",
              "npc_id": "ranch_girl",
              "location_kind": "room",
              "location_id": "$0104",
              "message_ids": ["$0108"]
            }
          ]
        }
      ]
    })json";
  }
  {
    std::ofstream out(root / "Data" / "planning" / "story_events.json",
                      std::ios::binary);
    out << R"json({
      "events": [
        {
          "id": "EV-011",
          "name": "Wind Tribe Awakening",
          "flags": [{"name": "GameState", "value": "2"}],
          "locations": [
            {"name": "Western Grove", "overworld_id": "0x2A", "room_id": "0x0108"}
          ],
          "scripts": ["WindTribe_Awaken"],
          "text_ids": ["0x01BE"]
        }
      ]
    })json";
  }
  {
    std::ofstream out(root / "Data" / "dialogue" / "message_registry.json",
                      std::ios::binary);
    out << R"json({
      "ranges": [
        {
          "start": "0x1BE",
          "end": "0x1BE",
          "status": "occupied",
          "expected_content": "authored",
          "owner": "ranch-girl",
          "purpose": "Ranch Girl powder reveal and Ocarina gift"
        },
        {
          "start": "0x1CC",
          "end": "0x1D1",
          "status": "reserved-placeholder",
          "expected_content": "placeholder",
          "owner": "d3-prison",
          "purpose": "Unauthored prison sequence"
        }
      ]
    })json";
  }

  MessageContextIndex index;
  index.LoadProjectDataFiles(root);

  // Verify all 3 JSON ref kinds attached to $01BE.
  const auto refs_1be = index.ReferencesFor(0x01BE);
  ASSERT_EQ(refs_1be.size(), 3u);
  EXPECT_EQ(refs_1be[0]->kind, MessageRefKind::kNpcRoster);
  EXPECT_EQ(refs_1be[0]->npc_id, "ranch_girl");
  EXPECT_EQ(refs_1be[0]->sprite_id, 0x30);
  EXPECT_EQ(refs_1be[0]->subtype, 1);
  EXPECT_EQ(refs_1be[0]->trade_step, 5);
  EXPECT_EQ(refs_1be[0]->trade_step_label, "Chateau Brew");
  EXPECT_EQ(refs_1be[0]->overworld_areas, (std::vector<int>{0x23, 0x11}));
  EXPECT_EQ(refs_1be[0]->rooms, (std::vector<int>{0x0101}));
  EXPECT_FALSE(refs_1be[0]->from_rom());
  EXPECT_TRUE(refs_1be[0]->from_json());

  EXPECT_EQ(refs_1be[1]->kind, MessageRefKind::kQuest);
  EXPECT_EQ(refs_1be[1]->quest_id, "side_ranch_milk");
  EXPECT_EQ(refs_1be[1]->stage_label, "Deliver Magic Powder");
  EXPECT_EQ(refs_1be[1]->sprite_id, 0x30);
  EXPECT_EQ(refs_1be[1]->required_items,
            (std::vector<std::string>{"Magic Powder"}));
  ASSERT_EQ(refs_1be[1]->gates.size(), 1u);
  EXPECT_NE(refs_1be[1]->gates[0].find("!Side_RanchHealed"), std::string::npos);

  EXPECT_EQ(refs_1be[2]->kind, MessageRefKind::kStoryEvent);
  EXPECT_EQ(refs_1be[2]->event_id, "EV-011");
  EXPECT_EQ(refs_1be[2]->event_name, "Wind Tribe Awakening");
  EXPECT_EQ(refs_1be[2]->scripts,
            (std::vector<std::string>{"WindTribe_Awaken"}));
  EXPECT_EQ(refs_1be[2]->overworld_areas, (std::vector<int>{0x2A}));
  EXPECT_EQ(refs_1be[2]->rooms, (std::vector<int>{0x0108}));

  // Registry lookup & placeholder detection.
  const auto* reg_1be = index.RegistryEntryFor(0x01BE);
  ASSERT_NE(reg_1be, nullptr);
  EXPECT_EQ(reg_1be->owner, "ranch-girl");
  EXPECT_EQ(reg_1be->status, "occupied");
  EXPECT_FALSE(index.IsRegistryPlaceholder(0x01BE));

  const auto* reg_1ce = index.RegistryEntryFor(0x01CE);
  ASSERT_NE(reg_1ce, nullptr);
  EXPECT_EQ(reg_1ce->owner, "d3-prison");
  EXPECT_TRUE(index.IsRegistryPlaceholder(0x01CE));

  // Reverse lookups.
  EXPECT_EQ(index.MessagesForArea(0x23), (std::vector<int>{0x0108, 0x01BE}));
  EXPECT_EQ(index.MessagesForArea(0x2A), (std::vector<int>{0x01BE}));
  EXPECT_EQ(index.MessagesForRoom(0x0101), (std::vector<int>{0x0108, 0x01BE}));
  EXPECT_EQ(index.MessagesForRoom(0x0104), (std::vector<int>{0x0108}));
  EXPECT_EQ(index.MessagesForRoom(0x0108), (std::vector<int>{0x01BE}));
  EXPECT_EQ(index.MessagesForSprite(0x30), (std::vector<int>{0x0108, 0x01BE}));

  const auto quests_npc = index.QuestsForNpc("ranch_girl");
  ASSERT_EQ(quests_npc.size(), 1u);
  EXPECT_EQ(quests_npc[0]->quest_id, "side_ranch_milk");

  const auto quests_spr = index.QuestsForSprite(0x30);
  ASSERT_EQ(quests_spr.size(), 1u);
  EXPECT_EQ(quests_spr[0]->label, "Ranch Milk & Song of Time");

  // Searchable summary covers speaker, NPC, quest, story event, and registry.
  const std::string summary = index.SearchableSummaryFor(0x01BE);
  EXPECT_NE(summary.find("Ranch Girl"), std::string::npos);
  EXPECT_NE(summary.find("Song of Time"), std::string::npos);
  EXPECT_NE(summary.find("Wind Tribe"), std::string::npos);
  EXPECT_NE(summary.find("EV-011"), std::string::npos);
  EXPECT_NE(summary.find("Ocarina gift"), std::string::npos);

  EXPECT_TRUE(index.HasSpriteOrNpcRef(0x01BE));
  EXPECT_TRUE(index.HasQuestOrStoryRef(0x01BE));
  EXPECT_TRUE(index.HasAnyRef(0x01BE));
  EXPECT_FALSE(index.HasAnyRef(0x01FF));

  fs::remove_all(root);
}

TEST(MessageContextIndexJsonTest,
     OrderIndependentQuestBackfillAndMissingFiles) {
  namespace fs = std::filesystem;
  const fs::path empty_dir =
      fs::temp_directory_path() /
      ("yaze_msg_ctx_empty_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(empty_dir);

  MessageContextIndex index;
  index.LoadProjectDataFiles(empty_dir);
  EXPECT_TRUE(index.references().empty());
  EXPECT_TRUE(index.quests().empty());
  EXPECT_TRUE(index.registry_entries().empty());

  // Load quest tracker BEFORE npc roster: sprite link must still backfill!
  index.AddQuestTrackerJson(R"json({
    "quests": [{
      "quest_id": "q_maple",
      "label": "Maple Brew",
      "stages": [{
        "stage_id": "s1",
        "label": "Talk to Maple",
        "npc_id": "maple_witch",
        "message_ids": ["$0195"]
      }]
    }]
  })json");
  index.AddNpcRosterJson(R"json({
    "npcs": [{
      "npc_id": "maple_witch",
      "label": "Maple",
      "sprite_id": "$47",
      "message_ids": []
    }]
  })json");

  EXPECT_EQ(index.MessagesForSprite(0x47), (std::vector<int>{0x0195}));
  ASSERT_EQ(index.QuestsForSprite(0x47).size(), 1u);
  EXPECT_EQ(index.QuestsForSprite(0x47)[0]->quest_id, "q_maple");

  fs::remove_all(empty_dir);
}

TEST(MessageTextValidatorTest,
     NormalizesSmartPunctuationAndFindsUnsupportedChars) {
  const std::string raw =
      "\xE2\x80\x9C"
      "Wait"
      "\xE2\x80\x94"
      "don"
      "\xE2\x80\x99"
      "t go"
      "\xE2\x80\xA6"
      "\xE2\x80\x9D"
      "[2]It"
      "\xE2\x80\x98"
      "s a long"
      "\xE2\x80\x93"
      "way home![K]";
  const auto issues = FindUnsupportedMessageChars(raw);
  ASSERT_EQ(issues.size(), 7u);
  EXPECT_EQ(issues[0].line, 1);
  EXPECT_EQ(issues[0].suggestion, "\"");
  EXPECT_EQ(issues[1].suggestion, "-");
  EXPECT_EQ(issues[2].suggestion, "'");
  EXPECT_EQ(issues[3].suggestion, "[...]");
  EXPECT_EQ(issues[4].suggestion, "\"");
  EXPECT_EQ(issues[5].line, 2);
  EXPECT_EQ(issues[5].suggestion, "'");
  EXPECT_EQ(issues[6].suggestion, "-");

  const std::string normalized = NormalizeAlttpPunctuation(raw);
  EXPECT_EQ(normalized, "\"Wait-don't go[...]\"[2]It's a long-way home![K]");
  EXPECT_TRUE(FindUnsupportedMessageChars(normalized).empty());

  // Unsupported ASCII punctuation outside tokens is reported without a
  // smart-punctuation suggestion, while [W:02] tokens stay valid.
  const auto ascii_issues =
      FindUnsupportedMessageChars("[W:02]Score: 100 @ barn;");
  ASSERT_EQ(ascii_issues.size(), 3u);
  EXPECT_EQ(ascii_issues[0].sequence, ":");
  EXPECT_TRUE(ascii_issues[0].suggestion.empty());
  EXPECT_EQ(ascii_issues[1].sequence, "@");
  EXPECT_EQ(ascii_issues[2].sequence, ";");
}

TEST(MessageListContextFilterTest, UsageFilterAndContextSearch) {
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kAll, false, false,
                                        false, false, false));
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kHasSpriteOrNpc,
                                        true, false, false, false, true));
  EXPECT_FALSE(MessageUsageFilterMatches(MessageUsageFilter::kHasSpriteOrNpc,
                                         false, true, false, false, true));
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kHasQuestOrStory,
                                        false, true, false, false, true));
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kHasSharedNote,
                                        false, false, true, false, false));
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kPlaceholders,
                                        false, false, false, true, false));
  EXPECT_TRUE(MessageUsageFilterMatches(MessageUsageFilter::kUnreferenced,
                                        false, false, false, false, false));
  EXPECT_FALSE(MessageUsageFilterMatches(MessageUsageFilter::kUnreferenced,
                                         true, false, false, false, true));

  EXPECT_TRUE(MessageListQueryMatches(
      0x01BE, 0x100000, "Come back later!",
      "Ranch Girl Song of Time EV-011 Wind Tribe", "Maple note", true,
      MessageBankFilter::kExpanded, "song of time"));
  EXPECT_TRUE(MessageListQueryMatches(
      0x01BE, 0x100000, "Come back later!",
      "Ranch Girl Song of Time EV-011 Wind Tribe", "Maple note", true,
      MessageBankFilter::kExpanded, "ev-011"));
  EXPECT_TRUE(MessageListQueryMatches(0x01BE, 0x100000, "Come back later!", "",
                                      "Maple note", true,
                                      MessageBankFilter::kExpanded, "maple"));
  EXPECT_FALSE(MessageListQueryMatches(0x01BE, 0x100000, "Come back later!",
                                       "Ranch Girl", "Maple note", true,
                                       MessageBankFilter::kVanilla, "ranch"));
}

}  // namespace
}  // namespace yaze::editor
