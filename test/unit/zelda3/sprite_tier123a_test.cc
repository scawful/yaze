#include "app/editor/sprite/sprite_talk_npc_wizard.h"
#include "zelda3/sprite/sprite_capabilities.h"
#include "zelda3/sprite/sprite_oam_reslicer.h"
#include "zelda3/sprite/sprite_rom_properties.h"
#include "zelda3/sprite/sprite_state_graph.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"

namespace yaze::zelda3 {
namespace {
namespace fs = std::filesystem;

Rom MakeSyntheticRom() {
  Rom rom;
  std::vector<uint8_t> data(0x100000, 0x00);
  Rom::LoadOptions opts;
  opts.strip_header = false;
  opts.load_resource_labels = false;
  EXPECT_TRUE(rom.LoadFromData(data, opts).ok());
  return rom;
}

bool HasBadge(const std::vector<std::string>& badges, std::string_view target) {
  return std::find(badges.begin(), badges.end(), target) != badges.end();
}

const SpriteStateTransition* FindEdge(const SpriteStateGraph& graph, int from,
                                      int to, std::string_view trigger_substr) {
  for (const auto& edge : graph.edges) {
    if (edge.from_state == from && edge.to_state == to &&
        edge.trigger_label.find(trigger_substr) != std::string::npos) {
      return &edge;
    }
  }
  return nullptr;
}

TEST(SpriteTier123aTest, Tier1ExtractsCapabilitiesAndSubtypeTable) {
  SpriteDirectoryEntry entry;
  entry.id = 0x34;
  entry.project_name = "Town Smith";
  entry.status = SpriteIdStatus::kNew;
  entry.variants = {
      {0, "Town Smith (Forge)", "!Sub_Smith_Forge", "Overworld", "Any",
       "Hammering at anvil", "Place near hearth"},
      {1, "Town Smith (Rest)", "!Sub_Smith_Rest", "Interior", "Room $022",
       "Evening dialogue", "Facing south"},
  };

  NpcRoster roster;
  NpcRosterEntry npc;
  npc.npc_id = "town_smith";
  npc.label = "Town Smith";
  npc.sprite_id = 0x34;
  npc.subtype = 0;
  npc.schedule.push_back({"$12", 8, 17, "$00", 0, "$0480", "$0360"});
  roster.npcs.push_back(npc);

  const std::vector<std::string> asm_sources = {
      R"(
Sprite_TownSmith_Main:
  LDA.w SprAction, X
  JSL JumpTableLocal
  dw .Idle
  dw .Talk

.Idle
  JSL Sprite_DrawMultiple
  JSL Sprite_PlayerCantPassThrough
  JSL Sprite_Move
  JSL Sprite_CheckDamageToPlayer
  %ShowSolicitedMessage($0042)
  RTS
)"};

  const auto report =
      InspectSpriteCapabilitiesFromSources(entry, asm_sources, &roster);
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kTalkNpc));
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kBlocksPlayer));
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kMovable));
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kCombatDamage));
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kDrawMultipleOam));
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kMultiSubtype));
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kScheduled));
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kJumpTableFsm));

  const auto labels = SpriteCapabilityLabels(report.flags);
  EXPECT_EQ(labels.size(), 8u);

  ASSERT_EQ(report.subtypes.size(), 2u);
  EXPECT_EQ(report.subtypes[0].subtype, 0);
  EXPECT_EQ(report.subtypes[0].subtype_const, "!Sub_Smith_Forge");
  EXPECT_EQ(report.subtypes[0].world_scope, "Overworld");
  EXPECT_EQ(report.subtypes[0].placement_notes, "Place near hearth");
  EXPECT_EQ(report.subtypes[1].subtype, 1);
  EXPECT_EQ(report.subtypes[1].room_scope, "Room $022");
}

TEST(SpriteTier123aTest, Tier1RejectsPathTraversalWhenReadingAsm) {
  const fs::path base = fs::temp_directory_path() / "yaze_sprite_cap_test_root";
  fs::remove_all(base);
  const fs::path source_root = base / "project";
  fs::create_directories(source_root / "Sprites");

  {
    std::ofstream secret(base / "outside.asm", std::ios::binary);
    secret << "%ShowSolicitedMessage($9999)\n";
  }
  {
    std::ofstream valid(source_root / "Sprites" / "guard.asm",
                        std::ios::binary);
    valid << "JSL Sprite_PlayerCantPassThrough\n%ShowSolicitedMessage($0010)\n";
  }

  EXPECT_FALSE(ReadContiguousSpriteAsmFile(source_root, "../outside.asm").ok());
  EXPECT_FALSE(ReadContiguousSpriteAsmFile(source_root, "/etc/passwd").ok());
  const auto valid_text =
      ReadContiguousSpriteAsmFile(source_root, "Sprites/guard.asm");
  ASSERT_TRUE(valid_text.ok()) << valid_text.status();

  SpriteDirectoryEntry entry;
  entry.id = 0x35;
  entry.source_paths = {"Sprites/guard.asm", "../outside.asm"};
  const auto report = InspectSpriteCapabilities(entry, source_root);
  EXPECT_EQ(report.source_files_scanned.size(), 1u);
  EXPECT_EQ(report.unreadable_sources.size(), 1u);
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kTalkNpc));
  EXPECT_TRUE(report.Has(SpriteCapabilityFlag::kBlocksPlayer));

  fs::remove_all(base);
}

TEST(SpriteTier123aTest, Tier1Schedule24HourAndOvernightWrap) {
  NpcScheduleEntry day_slot{"$12", 6,       18,     "VillageFlags $01",
                            0,     "$0400", "$0300"};
  EXPECT_FALSE(IsScheduleSlotActiveAtHour(day_slot, 5));
  EXPECT_TRUE(IsScheduleSlotActiveAtHour(day_slot, 6));
  EXPECT_TRUE(IsScheduleSlotActiveAtHour(day_slot, 12));
  EXPECT_TRUE(IsScheduleSlotActiveAtHour(day_slot, 18));
  EXPECT_FALSE(IsScheduleSlotActiveAtHour(day_slot, 19));

  NpcScheduleEntry night_slot{"0x2A", 20, 5, "$00", 1, "$0210", "$0180"};
  EXPECT_FALSE(IsScheduleSlotActiveAtHour(night_slot, 19));
  EXPECT_TRUE(IsScheduleSlotActiveAtHour(night_slot, 20));
  EXPECT_TRUE(IsScheduleSlotActiveAtHour(night_slot, 23));
  EXPECT_TRUE(IsScheduleSlotActiveAtHour(night_slot, 0));
  EXPECT_TRUE(IsScheduleSlotActiveAtHour(night_slot, 3));
  EXPECT_TRUE(IsScheduleSlotActiveAtHour(night_slot, 5));
  EXPECT_FALSE(IsScheduleSlotActiveAtHour(night_slot, 6));

  EXPECT_FALSE(IsScheduleSlotActiveAtHour(night_slot, -1));
  EXPECT_FALSE(IsScheduleSlotActiveAtHour(night_slot, 24));

  EXPECT_EQ(ParseScheduleAreaId("$12"), 0x12);
  EXPECT_EQ(ParseScheduleAreaId("0x2A"), 0x2A);
  EXPECT_EQ(ParseScheduleAreaId("$FF"), -1);

  NpcRoster roster;
  NpcRosterEntry day_npc;
  day_npc.npc_id = "day_baker";
  day_npc.sprite_id = 0x30;
  day_npc.schedule.push_back(day_slot);
  NpcRosterEntry night_npc;
  night_npc.npc_id = "night_watch";
  night_npc.sprite_id = 0x31;
  night_npc.schedule.push_back(night_slot);
  roster.npcs = {day_npc, night_npc};

  const auto at_23 = FilterActiveNpcSchedules(roster, 23);
  ASSERT_EQ(at_23.size(), 1u);
  EXPECT_EQ(at_23[0].npc->npc_id, "night_watch");
  EXPECT_EQ(at_23[0].area_id, 0x2A);

  const auto at_12_filtered = FilterActiveNpcSchedules(roster, 12, 0x31);
  EXPECT_TRUE(at_12_filtered.empty());
  const auto at_12_baker = FilterActiveNpcSchedules(roster, 12, 0x30);
  ASSERT_EQ(at_12_baker.size(), 1u);
  EXPECT_EQ(at_12_baker[0].npc->npc_id, "day_baker");
}

TEST(SpriteTier123aTest, Tier2VanillaRomPropertiesBitfieldRoundTrip) {
  EXPECT_EQ(SnesToPc(kSpritePropOamHarmSnes), kSpritePropOamHarmPc);
  EXPECT_EQ(SnesToPc(kSpritePropHealthSnes), kSpritePropHealthPc);
  EXPECT_EQ(SnesToPc(kSpritePropBumpSnes), kSpritePropBumpPc);
  EXPECT_EQ(SnesToPc(kSpritePropOamPropSnes), kSpritePropOamPropPc);
  EXPECT_EQ(SnesToPc(kSpritePropHitboxSnes), kSpritePropHitboxPc);
  EXPECT_EQ(SnesToPc(kSpritePropTileInteractionSnes),
            kSpritePropTileInteractionPc);
  EXPECT_EQ(SnesToPc(kSpritePropPrizePackSnes), kSpritePropPrizePackPc);
  EXPECT_EQ(SnesToPc(kSpritePropDeflectionSnes), kSpritePropDeflectionPc);

  Rom rom = MakeSyntheticRom();
  ASSERT_TRUE(rom.is_loaded());

  // Pattern A: alternating fields and lower/odd flags on sprite $41.
  SpriteRomProperties a;
  a.sprite_id = 0x41;
  a.oam_tile_count = 19;
  a.oam_harm_bit5 = true;
  a.fast = false;
  a.harmless = true;
  a.hp = 137;
  a.damage_subclass = 11;
  a.bump_high_flags = 5;
  a.name_table = 1;
  a.palette = 6;
  a.shadow = true;
  a.small_shadow = false;
  a.impervious = true;
  a.custom_death = false;
  a.hitbox_id = 23;
  a.persist = true;
  a.statis = false;
  a.collision_layer = true;
  a.can_fall = true;
  a.is_boss = false;
  a.tile_interaction_bit2 = true;
  a.deflect_arrows = false;
  a.tile_interaction_high = 9;
  a.prize_pack = 14;
  a.damage_sound = true;
  a.blockable = false;
  a.water_sprite = true;
  a.interaction = false;
  a.deflection_bit0 = true;
  a.impervious_arrow = false;
  a.impervious_melee = true;
  a.deflection_bit3 = false;
  a.deflect_projectiles = true;
  a.statue = false;
  a.deflection_bit6 = true;
  a.deflection_bit7 = false;

  ASSERT_TRUE(WriteSpriteRomProperties(rom, 0x41, a).ok());
  const auto read_a = ReadSpriteRomProperties(rom, 0x41);
  ASSERT_TRUE(read_a.ok()) << read_a.status();
  EXPECT_EQ(*read_a, a);

  // Neighbor ID $42 remains untouched.
  const auto neighbor = ReadSpriteRomProperties(rom, 0x42);
  ASSERT_TRUE(neighbor.ok());
  EXPECT_EQ(neighbor->hp, 0);
  EXPECT_EQ(neighbor->oam_tile_count, 0);

  // Verify exact packed ROM bytes written to all 8 bank $0D tables.
  EXPECT_EQ(*rom.ReadByte(kSpritePropOamHarmPc + 0x41), 0x80 | 0x20 | 19);
  EXPECT_EQ(*rom.ReadByte(kSpritePropHealthPc + 0x41), 137);
  EXPECT_EQ(*rom.ReadByte(kSpritePropBumpPc + 0x41), (5 << 4) | 11);
  EXPECT_EQ(*rom.ReadByte(kSpritePropOamPropPc + 0x41),
            0x40 | 0x10 | (6 << 1) | 1);
  EXPECT_EQ(*rom.ReadByte(kSpritePropHitboxPc + 0x41), 0x80 | 0x20 | 23);
  EXPECT_EQ(*rom.ReadByte(kSpritePropTileInteractionPc + 0x41),
            (9 << 4) | 0x04 | 0x01);
  EXPECT_EQ(*rom.ReadByte(kSpritePropPrizePackPc + 0x41), 0x40 | 0x10 | 14);
  EXPECT_EQ(*rom.ReadByte(kSpritePropDeflectionPc + 0x41),
            0x40 | 0x10 | 0x04 | 0x01);

  // Pattern B: complement every bit/field on max valid vanilla ID $F2.
  SpriteRomProperties b;
  b.sprite_id = kMaxVanillaSpritePropertyId;
  b.oam_tile_count = 31;
  b.oam_harm_bit5 = false;
  b.fast = true;
  b.harmless = false;
  b.hp = 255;
  b.damage_subclass = 4;
  b.bump_high_flags = 10;
  b.name_table = 0;
  b.palette = 1;
  b.shadow = false;
  b.small_shadow = true;
  b.impervious = false;
  b.custom_death = true;
  b.hitbox_id = 8;
  b.persist = false;
  b.statis = true;
  b.collision_layer = false;
  b.can_fall = false;
  b.is_boss = true;
  b.tile_interaction_bit2 = false;
  b.deflect_arrows = true;
  b.tile_interaction_high = 6;
  b.prize_pack = 3;
  b.damage_sound = false;
  b.blockable = true;
  b.water_sprite = false;
  b.interaction = true;
  b.deflection_bit0 = false;
  b.impervious_arrow = true;
  b.impervious_melee = false;
  b.deflection_bit3 = true;
  b.deflect_projectiles = false;
  b.statue = true;
  b.deflection_bit6 = false;
  b.deflection_bit7 = true;

  ASSERT_TRUE(
      WriteSpriteRomProperties(rom, kMaxVanillaSpritePropertyId, b).ok());
  const auto read_b = ReadSpriteRomProperties(rom, kMaxVanillaSpritePropertyId);
  ASSERT_TRUE(read_b.ok()) << read_b.status();
  EXPECT_EQ(*read_b, b);

  // Out-of-range ID ($F3, where SpritePrep_LoadProperties begins) must fail.
  EXPECT_FALSE(ReadSpriteRomProperties(rom, 0xF3).ok());
  EXPECT_FALSE(WriteSpriteRomProperties(rom, 0xF3, b).ok());
}

TEST(SpriteTier123aTest, Tier2OamReslicerGreedyCoverMirrorAndExport) {
  {
    OamSliceSpec spec;
    spec.width_px = 16;
    spec.height_px = 16;
    spec.anchor = OamAnchorMode::kBottomCenter;
    const auto plan = BuildOamFootprintPlan(spec);
    EXPECT_EQ(plan.OamSlotCount(), 1);
    EXPECT_EQ(plan.Count16x16(), 1);
    EXPECT_EQ(plan.Count8x8(), 0);
    EXPECT_EQ(plan.entries[0].dx, -8);
    EXPECT_EQ(plan.entries[0].dy, -16);
  }

  {
    OamSliceSpec spec;
    spec.width_px = 16;
    spec.height_px = 24;
    spec.anchor = OamAnchorMode::kBottomCenter;
    spec.base_tile = 0x20;
    spec.palette = 5;
    const auto plan = BuildOamFootprintPlan(spec);
    EXPECT_EQ(plan.OamSlotCount(), 3);
    EXPECT_EQ(plan.Count16x16(), 1);
    EXPECT_EQ(plan.Count8x8(), 2);
    EXPECT_EQ(plan.entries[0].dx, -8);
    EXPECT_EQ(plan.entries[0].dy, -24);
    EXPECT_EQ(plan.entries[0].size, 0x02);
    EXPECT_EQ(plan.entries[1].dy, -8);
    EXPECT_EQ(plan.entries[1].size, 0x00);

    const std::string asm_out = ExportOamDrawMultipleAsm(plan, "GuardNpc");
    EXPECT_NE(asm_out.find("GuardNpc_OamTileCount = 3"), std::string::npos);
    EXPECT_NE(asm_out.find("GuardNpc_OamTable:"), std::string::npos);
    EXPECT_NE(asm_out.find("dw  -8, -24 : db $20,"), std::string::npos);

    const std::string json_text = ExportOamJsonManifest(plan);
    const auto parsed = nlohmann::json::parse(json_text);
    EXPECT_EQ(parsed["width_px"], 16);
    EXPECT_EQ(parsed["height_px"], 24);
    EXPECT_EQ(parsed["oam_slots"], 3);
    ASSERT_EQ(parsed["entries"].size(), 3u);
  }

  {
    OamSliceSpec spec;
    spec.width_px = 16;
    spec.height_px = 32;
    spec.anchor = OamAnchorMode::kTopLeft;
    const auto plan = BuildOamFootprintPlan(spec);
    EXPECT_EQ(plan.OamSlotCount(), 2);
    EXPECT_EQ(plan.Count16x16(), 2);
    EXPECT_EQ(plan.Count8x8(), 0);
  }

  {
    OamSliceSpec spec;
    spec.width_px = 24;
    spec.height_px = 24;
    const auto plan = BuildOamFootprintPlan(spec);
    EXPECT_EQ(plan.Count16x16(), 1);
    EXPECT_EQ(plan.Count8x8(), 5);
    EXPECT_EQ(plan.OamSlotCount(), 6);
  }

  {
    OamSliceSpec spec;
    spec.width_px = 24;
    spec.height_px = 32;
    spec.anchor = OamAnchorMode::kCenter;
    const auto plan = BuildOamFootprintPlan(spec);
    EXPECT_EQ(plan.Count16x16(), 2);
    EXPECT_EQ(plan.Count8x8(), 4);
    EXPECT_EQ(plan.OamSlotCount(), 6);
  }

  {
    OamSliceSpec spec;
    spec.width_px = 32;
    spec.height_px = 32;
    const auto plan = BuildOamFootprintPlan(spec);
    EXPECT_EQ(plan.Count16x16(), 4);
    EXPECT_EQ(plan.Count8x8(), 0);
  }

  {
    OamSliceSpec spec;
    spec.width_px = 32;
    spec.height_px = 16;
    spec.base_tile = 0x40;
    spec.hflip_mirror = true;
    spec.palette = 3;
    const auto plan = BuildOamFootprintPlan(spec);
    ASSERT_EQ(plan.entries.size(), 2u);
    EXPECT_FALSE(plan.entries[0].hflip);
    EXPECT_TRUE(plan.entries[1].hflip);
    EXPECT_EQ(plan.entries[1].tile, plan.entries[0].tile);
    EXPECT_NE(plan.entries[1].OamFlagsByte() & 0x40u, 0u);
  }
}

TEST(SpriteTier123aTest, Tier2TalkNpcWizardGeneratesJsonAndAsm) {
  OamSliceSpec slice_spec;
  slice_spec.width_px = 16;
  slice_spec.height_px = 24;
  slice_spec.base_tile = 0x80;
  const auto oam_plan = BuildOamFootprintPlan(slice_spec);

  editor::TalkNpcDraftSpec draft;
  draft.npc_id = "ferry_captain";
  draft.label = "Ferry Captain";
  draft.sprite_id = 0x3A;
  draft.subtype = 2;
  draft.subtype_const = "!Sub_FerryCaptain";
  draft.npc_role = "dialogue";
  draft.frame_count = 4;
  draft.frame_speed = 12;
  draft.block_player = true;
  draft.show_shadow = true;
  draft.message_ids = {0x0123, 0x0124};
  draft.schedule.push_back({"$1B", 21, 4, "$00", 1, "$0220", "$0310"});
  draft.notes = "Night dock schedule.";

  const std::string json_text =
      editor::GenerateNpcRosterEntryJson(draft, oam_plan);
  const auto parsed = nlohmann::json::parse(json_text);
  EXPECT_EQ(parsed["npc_id"], "ferry_captain");
  EXPECT_EQ(parsed["label"], "Ferry Captain");
  EXPECT_EQ(parsed["sprite_id"], "$3A");
  EXPECT_EQ(parsed["subtype"], 2);
  EXPECT_EQ(parsed["subtype_hex"], "$02");
  EXPECT_EQ(parsed["subtype_const"], "!Sub_FerryCaptain");
  EXPECT_EQ(parsed["oam_slots"], 3);
  ASSERT_EQ(parsed["message_ids"].size(), 2u);
  EXPECT_EQ(parsed["message_ids"][0], "$0123");
  EXPECT_EQ(parsed["message_ids"][1], "$0124");
  ASSERT_EQ(parsed["schedule"].size(), 1u);
  EXPECT_EQ(parsed["schedule"][0]["start_hour"], 21);
  EXPECT_EQ(parsed["schedule"][0]["end_hour"], 4);

  const std::string asm_text = editor::GenerateTalkNpcAsm(draft, oam_plan);
  EXPECT_NE(asm_text.find("Sprite_ferry_captain_Dispatch:"), std::string::npos);
  EXPECT_NE(asm_text.find("CMP.b #!Sub_FerryCaptain"), std::string::npos);
  EXPECT_NE(asm_text.find("%PlayAnimation(0, 3, 12)"), std::string::npos);
  EXPECT_NE(asm_text.find("JSL Sprite_PlayerCantPassThrough"),
            std::string::npos);
  EXPECT_NE(asm_text.find("%ShowSolicitedMessage($0123)"), std::string::npos);
  EXPECT_NE(asm_text.find("%ShowSolicitedMessage($0124)"), std::string::npos);
  EXPECT_NE(asm_text.find("JSL Sprite_DrawMultiple"), std::string::npos);
  EXPECT_NE(asm_text.find("JSL Sprite_DrawShadow"), std::string::npos);
  EXPECT_NE(asm_text.find("ferry_captain_OamTable:"), std::string::npos);
}

TEST(SpriteTier123aTest, Tier3StateGraphParsesJumpTableTransitionsAndHelpers) {
  const std::vector<SpriteAsmSource> sources = {{
      "Sprites/NPCs/herald.asm",
      R"(
Sprite_Herald_Main:
  LDA.w SprAction, X
  JSL JumpTableLocal
  dw .Idle
  dw .Speak
  dw .Patrol
  dw .Cooldown

.Idle
  %PlayAnimation(0, 1, 16)
  JSL Sprite_DrawMultiple
  %ShowSolicitedMessage($0042)
  BCC .done_idle
  INC.w SprAction, X
.done_idle
  RTS

.Speak
  JSL Sprite_PlayerCantPassThrough
  %ShowUnconditionalMessage($0043)
  LDA.b SprTimerA, X
  BNE .wait_timer
  LDA.b #$03 : STA.w SprAction, X
  RTS
.wait_timer
  JMP .ResetToIdle

.Patrol
  JSL Sprite_Move
  JSL Sprite_CheckDamageToPlayer
  LDA.b #$02
  STA.w SprAction, X
  RTS

.Cooldown
  JMP .Idle

.ResetToIdle
  STZ.w SprAction, X
  RTS
)",
  }};

  const auto graph = ParseSpriteStateGraphFromSources(0x30, sources);
  EXPECT_TRUE(graph.unreadable_files.empty());
  EXPECT_EQ(graph.dispatch_register, "SprAction");
  ASSERT_EQ(graph.nodes.size(), 4u);

  const auto* idle = graph.FindNode(0);
  const auto* speak = graph.FindNode(1);
  const auto* patrol = graph.FindNode(2);
  const auto* cooldown = graph.FindNode(3);
  ASSERT_NE(idle, nullptr);
  ASSERT_NE(speak, nullptr);
  ASSERT_NE(patrol, nullptr);
  ASSERT_NE(cooldown, nullptr);

  EXPECT_EQ(idle->label, ".Idle");
  EXPECT_NE(idle->asm_snippet.find(".done_idle"), std::string::npos);
  EXPECT_EQ(idle->asm_snippet.find(".Speak"), std::string::npos);
  ASSERT_EQ(idle->message_ids.size(), 1u);
  EXPECT_EQ(idle->message_ids[0], 0x0042);
  ASSERT_EQ(idle->animations.size(), 1u);
  EXPECT_EQ(idle->animations[0].frame_start, 0);
  EXPECT_EQ(idle->animations[0].frame_end, 1);
  EXPECT_EQ(idle->animations[0].frame_speed, 16);
  EXPECT_TRUE(HasBadge(idle->helper_badges, "Sprite_DrawMultiple"));

  ASSERT_EQ(speak->message_ids.size(), 1u);
  EXPECT_EQ(speak->message_ids[0], 0x0043);
  EXPECT_TRUE(HasBadge(speak->helper_badges, "Sprite_PlayerCantPassThrough"));
  EXPECT_TRUE(HasBadge(speak->helper_badges, "SprTimerA"));

  EXPECT_TRUE(HasBadge(patrol->helper_badges, "Sprite_Move"));
  EXPECT_TRUE(HasBadge(patrol->helper_badges, "Sprite_CheckDamageToPlayer"));

  EXPECT_NE(FindEdge(graph, 0, 1, "INC"), nullptr);
  EXPECT_NE(FindEdge(graph, 1, 3, "STA"), nullptr);
  EXPECT_NE(FindEdge(graph, 1, 0, "ResetToIdle"), nullptr);

  const auto* self_edge = FindEdge(graph, 2, 2, "STA");
  ASSERT_NE(self_edge, nullptr);
  EXPECT_TRUE(self_edge->is_self_loop);

  const auto* back_edge = FindEdge(graph, 3, 0, "JMP .Idle");
  ASSERT_NE(back_edge, nullptr);
  EXPECT_TRUE(back_edge->is_back_edge);

  EXPECT_GT(speak->pos_x, idle->pos_x);
  EXPECT_GT(cooldown->pos_x, speak->pos_x);
}

TEST(SpriteTier123aTest, Tier3StateGraphParsesIndirectTableAndMacroTable) {
  const std::vector<SpriteAsmSource> sources = {{
      "Sprites/Enemies/sentinel.asm",
      R"(
Sprite_Sentinel_Main:
  LDA.w SprAction, X
  ASL A
  TAX
  JSR (.handlers, X)
  RTS

.handlers
  dw .Wait
  dw .Lunge

.Wait
  STZ.w SprAction, X
  INC.w SprAction, X
  RTS

.Lunge
  STZ.w SprAction, X
  RTS
)",
  }};

  const auto graph = ParseSpriteStateGraphFromSources(0x48, sources);
  ASSERT_EQ(graph.nodes.size(), 2u);
  EXPECT_EQ(graph.nodes[0].label, ".Wait");
  EXPECT_EQ(graph.nodes[1].label, ".Lunge");
  EXPECT_NE(FindEdge(graph, 0, 1, "INC"), nullptr);
  const auto* self_zero = FindEdge(graph, 0, 0, "STZ");
  ASSERT_NE(self_zero, nullptr);
  EXPECT_TRUE(self_zero->is_self_loop);
  const auto* reset = FindEdge(graph, 1, 0, "STZ");
  ASSERT_NE(reset, nullptr);
  EXPECT_TRUE(reset->is_back_edge);
}

}  // namespace
}  // namespace yaze::zelda3
