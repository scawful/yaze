#include "zelda3/dungeon/dungeon_tile_patterns.h"

#include <array>
#include <filesystem>
#include <fstream>

#include "absl/cleanup/cleanup.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_palette.h"
#include "gtest/gtest.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_parser.h"
#include "zelda3/dungeon/room.h"

namespace yaze::zelda3 {
namespace {

TEST(DungeonTilePatternsTest, ParsesSparseLiteralWordsIncludingZeroAndFlips) {
  const auto parsed = ParseDungeonTilePatterns(
      "; Example\r\nlorom\r\n#obj02E8:\norg $009E3A\n"
      "dw $4890, $0000 ; zero is a real tile word\n"
      "next_label:\ndw $C890\norg $00A6B8\ndw $C89E\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->words.size(), 4);
  EXPECT_EQ(parsed->words.at(0x1E3A), 0x4890);
  EXPECT_EQ(parsed->words.at(0x1E3C), 0);
  EXPECT_EQ(parsed->words.at(0x1E3E), 0xC890);
  EXPECT_EQ(parsed->words.at(0x26B8), 0xC89E);
}

TEST(DungeonTilePatternsTest, ValidatesLiteralProgramCounterAssertions) {
  const std::string source =
      "org $00A6B8\ndw $C89E,$489E\n"
      "assert pc() == $00A6BC, \"Corner size; unchanged\" ; comment\n"
      "org $009E3A\ndw $0890\nassert pc()==$009E3C\n"
      "org $009E1A\ndw $0892\n"
      "assert pc() == $009E1C, \"Left wall size\"\n";
  const auto parsed = ParseDungeonTilePatterns(source);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->words.size(), 4u);
  EXPECT_EQ(parsed->source_text, source);
  for (const auto& [pc, token] : parsed->tokens) {
    EXPECT_EQ(source.substr(token.offset, token.length),
              pc == 0x26B8   ? "$C89E"
              : pc == 0x26BA ? "$489E"
              : pc == 0x1E3A ? "$0890"
                             : "$0892");
  }
}

TEST(DungeonTilePatternsTest, RejectsFailedOrUnsupportedAssertions) {
  EXPECT_FALSE(
      ParseDungeonTilePatterns("assert pc() == $009E3A\norg $009E3A\ndw $0001")
          .ok());
  for (const char* assertion :
       {"assert pc() == $009E3A, \"Wrong size\"", "assert pc() != $009E3C",
        "assert 1", "assert pc() == end", "assert pc() == $009E3C + $0000",
        "assert pc() == $7E9E3C", "assert pc() == $009E3C, unquoted",
        "assert pc() == $009E3C, \"unterminated",
        "assert pc() == $009E3C, \"ok\" extra"}) {
    const auto parsed = ParseDungeonTilePatterns(
        std::string("org $009E3A\ndw $0001\n") + assertion);
    EXPECT_FALSE(parsed.ok()) << assertion;
    EXPECT_NE(parsed.status().message().find("line 3"), std::string::npos);
  }
}

TEST(DungeonTilePatternsTest, PublishingWordsPreservesAssertions) {
  const auto path = test::UniqueTempPath("asserted_wall_patterns.asm");
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove(path);
  };
  const std::string source =
      "org $009E3A\ndw $0890,$0896\n"
      "assert pc() == $009E3E, \"Top wall size\"\n";
  {
    std::ofstream file(path, std::ios::binary);
    file << source;
  }
  const auto parsed = LoadDungeonTilePatterns(path.string());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(PublishDungeonTilePatterns(*parsed, {{0x1E3A, 0x4890}}).ok());
  const auto changed = LoadDungeonTilePatterns(path.string());
  ASSERT_TRUE(changed.ok()) << changed.status();
  auto expected = source;
  expected.replace(expected.find("$0890"), 5, "$4890");
  EXPECT_EQ(changed->source_text, expected);
  EXPECT_EQ(changed->words.at(0x1E3A), 0x4890);
}

TEST(DungeonTilePatternsTest,
     RejectsUnsupportedOrAmbiguousSourceWithoutPartialResult) {
  for (const char* text :
       {"org $009E3A\ndw $10000", "org $009E3A\ndw $1,",
        "org $009E3A\ndw $1 + $2", "dw $0001", "org $7E9E3A\ndw $0001",
        "org $019E3A\ndw $0001", "org $009E3B\ndw $0001",
        "org $008000\ndw $0001", "org $00FFFE\ndw $0001,$0002",
        "org $009E3A\ndw $0001\norg $009E3A\ndw $0002",
        "org $009E3A\ndw $0001\nif 0\ndw $0002\nendif",
        "org $009E3A\ndw $0001\nincsrc \"other.asm\"",
        "org $009E3A\nJSL $008000", "org $009E3A\ndb $01", "; no payload\n"}) {
    EXPECT_FALSE(ParseDungeonTilePatterns(text).ok()) << text;
  }
  EXPECT_FALSE(ParseDungeonTilePatterns(std::string(65537, ' ')).ok());
}

TEST(DungeonTilePatternsTest,
     ParserUsesOverlayWithoutChangingRomOrOrdinaryReads) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000)).ok());
  ASSERT_TRUE(rom.WriteShort(0x8002, 0x02E8).ok());
  ASSERT_TRUE(rom.WriteShort(0x1E3A, 0x0890).ok());
  const auto bytes = rom.vector();
  const auto parsed = ParseDungeonTilePatterns("org $009E3A\ndw $4890");
  ASSERT_TRUE(parsed.ok());
  const auto original = ObjectParser(&rom).ParseObject(1);
  const auto preview = ObjectParser(&rom, &*parsed).ParseObject(1);
  ASSERT_TRUE(original.ok());
  ASSERT_TRUE(preview.ok());
  EXPECT_FALSE(original->at(0).horizontal_mirror_);
  EXPECT_TRUE(preview->at(0).horizontal_mirror_);
  EXPECT_EQ(preview->at(0).id_, original->at(0).id_);
  EXPECT_EQ(rom.vector(), bytes);
  EXPECT_FALSE(ObjectParser(&rom).ParseObject(1)->at(0).horizontal_mirror_);
}

TEST(DungeonTilePatternsTest,
     SessionsReloadAndSnapshotsDoNotShareMutableSource) {
  auto& manager = CustomObjectManager::Get();
  const auto previous_context = manager.active_runtime_context_id();
  const auto previous_state = manager.SnapshotState();
  const auto root = test::UniqueTempPath("dungeon_patterns");
  std::filesystem::create_directories(root);
  const absl::Cleanup cleanup = [&] {
    manager.RemoveRuntimeContext(0xFFFFF101);
    manager.RemoveRuntimeContext(0xFFFFF102);
    if (previous_context) {
      manager.ActivateRuntimeContext(*previous_context, previous_state);
    } else {
      manager.ActivateStandaloneContext();
      manager.RestoreState(previous_state);
    }
    std::filesystem::remove_all(root);
  };
  const auto path = root / "walls.asm";
  {
    std::ofstream out(path);
    out << "org $009E3A\ndw $4890\n";
  }
  CustomObjectManager::State state;
  state.dungeon_tile_patterns = path.string();
  manager.ActivateRuntimeContext(0xFFFFF101, state);
  auto snapshot = manager.CaptureRenderSnapshot(false);
  ASSERT_TRUE(snapshot.tile_patterns().ok());
  ASSERT_NE(*snapshot.tile_patterns(), nullptr);
  EXPECT_EQ((*snapshot.tile_patterns())->words.at(0x1E3A), 0x4890);
  manager.ActivateRuntimeContext(0xFFFFF102, {});
  ASSERT_TRUE(manager.GetTilePatterns().ok());
  EXPECT_EQ(*manager.GetTilePatterns(), nullptr);
  {
    std::ofstream out(path);
    out << "org $009E3A\ndw $C890\n";
  }
  manager.ActivateRuntimeContext(0xFFFFF101, state);
  EXPECT_EQ((*manager.GetTilePatterns())->words.at(0x1E3A), 0x4890);
  const auto generation = manager.asset_generation();
  manager.ReloadAll();
  EXPECT_NE(manager.asset_generation(), generation);
  EXPECT_EQ((*manager.GetTilePatterns())->words.at(0x1E3A), 0xC890);
  EXPECT_EQ((*snapshot.tile_patterns())->words.at(0x1E3A), 0x4890);
  {
    std::ofstream out(path);
    out << "org $009E3A\ndw $C890\nincsrc \"bad.asm\"\n";
  }
  manager.ReloadAll();
  EXPECT_FALSE(manager.GetTilePatterns().ok());
  const auto failed = manager.CaptureRenderSnapshot(false);
  EXPECT_FALSE(failed.tile_patterns().ok());
  manager.SetTilePatternsSource("");
  ASSERT_TRUE(manager.GetTilePatterns().ok());
  EXPECT_EQ(*manager.GetTilePatterns(), nullptr);
  EXPECT_FALSE(failed.tile_patterns().ok());
}

TEST(DungeonTilePatternsTest,
     ObjectParserWordOverridesTakePriorityOverPatternsAndRom) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(rom.WriteShort(0x8002, 0x02E8).ok());
  ASSERT_TRUE(rom.WriteShort(0x1E3A, 0x0890).ok());

  const auto parsed = ParseDungeonTilePatterns("org $009E3A\ndw $4891");
  ASSERT_TRUE(parsed.ok()) << parsed.status();

  const std::map<uint32_t, uint16_t> live_overrides = {{0x1E3A, 0xC892}};
  const auto original_bytes = rom.vector();

  const auto addrs = ObjectParser(&rom).ResolveTileReadWordAddresses(1);
  ASSERT_TRUE(addrs.ok()) << addrs.status();
  ASSERT_FALSE(addrs->empty());
  EXPECT_EQ(addrs->front(), 0x1E3Au);

  const auto with_patterns = ObjectParser(&rom, &*parsed).ParseObject(1);
  ASSERT_TRUE(with_patterns.ok());
  EXPECT_EQ(with_patterns->at(0).id_, 0x091);
  EXPECT_TRUE(with_patterns->at(0).horizontal_mirror_);
  EXPECT_FALSE(with_patterns->at(0).vertical_mirror_);

  const auto with_live =
      ObjectParser(&rom, &*parsed, &live_overrides).ParseObject(1);
  ASSERT_TRUE(with_live.ok());
  EXPECT_EQ(with_live->at(0).id_, 0x092);
  EXPECT_TRUE(with_live->at(0).horizontal_mirror_);
  EXPECT_TRUE(with_live->at(0).vertical_mirror_);
  EXPECT_EQ(rom.vector(), original_bytes);
}

TEST(DungeonTilePatternsTest,
     ObjectDrawerDrawDoorHonorsPatternsWordOverridesAndIgnoreFlag) {
  Rom rom;
  std::vector<uint8_t> rom_bytes(0x100000, 0);
  // North NormalDoor (type 0x00) points to offset 0x0300 -> PC $1B52 + $0300 = $1E52.
  rom_bytes[kDoorGfxUp] = 0x00;
  rom_bytes[kDoorGfxUp + 1] = 0x03;
  // Write 12 words (4x3 col-major) at $1E52: first tile uses char 1, pal 2.
  constexpr int kDoorDataPc = kRoomObjectTileAddress + 0x0300;
  for (int i = 0; i < 12; ++i) {
    rom_bytes[kDoorDataPc + i * 2] = (i == 0) ? 0x01 : 0x04;
    rom_bytes[kDoorDataPc + i * 2 + 1] = 0x08;  // pal 2
  }
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  // 8x8 tile N has all pixels set to low-3-bit value N (1, 2, 3, 4).
  std::array<uint8_t, 0x10000> room_gfx{};
  for (int tile_id = 1; tile_id <= 4; ++tile_id) {
    const int tile_row = tile_id / 16;
    const int tile_col = tile_id % 16;
    for (int py = 0; py < 8; ++py) {
      for (int px = 0; px < 8; ++px) {
        room_gfx[(tile_row * 8 + py) * 128 + tile_col * 8 + px] =
            static_cast<uint8_t>(tile_id);
      }
    }
  }

  auto& manager = CustomObjectManager::Get();
  const auto previous_context = manager.active_runtime_context_id();
  const auto previous_state = manager.SnapshotState();
  const auto root = test::UniqueTempPath("door_patterns");
  std::filesystem::create_directories(root);
  const absl::Cleanup cleanup = [&] {
    manager.RemoveRuntimeContext(0xFFFFF201);
    if (previous_context) {
      manager.ActivateRuntimeContext(*previous_context, previous_state);
    } else {
      manager.ActivateStandaloneContext();
      manager.RestoreState(previous_state);
    }
    std::filesystem::remove_all(root);
  };

  // Override $1E52 (SNES $009E52) in project patterns to char 2, pal 2 ($0802).
  const auto asm_path = root / "doors.asm";
  {
    std::ofstream out(asm_path);
    out << "org $009E52\ndw $0802\n";
  }
  CustomObjectManager::State state;
  state.dungeon_tile_patterns = asm_path.string();
  manager.ActivateRuntimeContext(0xFFFFF201, state);
  const auto snapshot = manager.CaptureRenderSnapshot(false);

  ObjectDrawer::DoorDef door{
      .type = DoorType::NormalDoor,
      .direction = DoorDirection::North,
      .position = 0,
  };
  const auto [tx, ty] = door.GetTileCoords();

  auto render_top_left_pixel =
      [&](const std::map<uint32_t, uint16_t>* word_overrides,
          bool ignore_patterns) -> uint8_t {
    ObjectDrawer drawer(&rom, /*room_id=*/0, room_gfx.data(), &snapshot);
    drawer.SetIgnoreTilePatterns(ignore_patterns);
    drawer.SetTilePatternWordOverrides(word_overrides);
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    bg1.EnsureBitmapInitialized();
    bg2.EnsureBitmapInitialized();
    bg1.bitmap().Fill(255);
    bg2.bitmap().Fill(255);
    bg1.ClearCoverageBuffer();
    bg2.ClearCoverageBuffer();
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);
    const int px = tx * 8;
    const int py = ty * 8;
    return bg1.bitmap().data()[py * bg1.bitmap().width() + px] & 0x07;
  };

  // Patterns enabled -> tile char 2 (pixel index 2).
  EXPECT_EQ(render_top_left_pixel(nullptr, /*ignore_patterns=*/false), 2);
  // Ignore patterns -> ROM tile char 1 (pixel index 1).
  EXPECT_EQ(render_top_left_pixel(nullptr, /*ignore_patterns=*/true), 1);
  // Live word override -> tile char 3 (pixel index 3), even over patterns.
  const std::map<uint32_t, uint16_t> live = {{kDoorDataPc, 0x0803}};
  EXPECT_EQ(render_top_left_pixel(&live, /*ignore_patterns=*/false), 3);
}

TEST(DungeonTilePatternsTest,
     ResolvesDoorAndObjectGridsAndSerializesRoundTripAsm) {
  Rom rom;
  std::vector<uint8_t> rom_bytes(0x100000, 0);
  // North NormalDoor (4x3 col-major) at $1E52.
  rom_bytes[kDoorGfxUp] = 0x00;
  rom_bytes[kDoorGfxUp + 1] = 0x03;
  constexpr int kDoorDataPc = kRoomObjectTileAddress + 0x0300;
  for (int i = 0; i < 12; ++i) {
    const uint16_t word = static_cast<uint16_t>(0x0810 + i);
    rom_bytes[kDoorDataPc + i * 2] = word & 0xFF;
    rom_bytes[kDoorDataPc + i * 2 + 1] = (word >> 8) & 0xFF;
  }
  // South FancyDungeonExit (10x8 row-major) at $1B52 + $2656 = $41A8.
  constexpr int kFancyExitPc = kRoomObjectTileAddress + 0x2656;
  for (int i = 0; i < 80; ++i) {
    const uint16_t word = static_cast<uint16_t>(0x1000 + i);
    rom_bytes[kFancyExitPc + i * 2] = word & 0xFF;
    rom_bytes[kFancyExitPc + i * 2 + 1] = (word >> 8) & 0xFF;
  }
  // Subtype-1 Object 1 points to offset $02E8 (PC $1E3A).
  rom_bytes[0x8002] = 0xE8;
  rom_bytes[0x8003] = 0x02;
  rom_bytes[0x1E3A] = 0x90;
  rom_bytes[0x1E3B] = 0x08;
  rom_bytes[0x1E3C] = 0x91;
  rom_bytes[0x1E3D] = 0x48;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  const auto patterns = ParseDungeonTilePatterns(
      "org $009E52\ndw $C822\norg $009E3A\ndw $0999\n");
  ASSERT_TRUE(patterns.ok()) << patterns.status();

  const auto north_grid = ResolveDoorTilePattern(
      &rom, DoorDirection::North, DoorType::NormalDoor, &*patterns);
  ASSERT_TRUE(north_grid.ok()) << north_grid.status();
  EXPECT_EQ(north_grid->cols, 4);
  EXPECT_EQ(north_grid->rows, 3);
  EXPECT_TRUE(north_grid->column_major);
  ASSERT_EQ(north_grid->cells.size(), 12u);
  EXPECT_EQ(north_grid->cells[0].pc_address,
            static_cast<uint32_t>(kDoorDataPc));
  EXPECT_EQ(north_grid->cells[0].word, 0xC822);
  EXPECT_TRUE(north_grid->cells[0].overridden_by_patterns);
  EXPECT_FALSE(north_grid->cells[1].overridden_by_patterns);

  const auto fancy_grid = ResolveDoorTilePattern(
      &rom, DoorDirection::South, DoorType::FancyDungeonExit, nullptr);
  ASSERT_TRUE(fancy_grid.ok()) << fancy_grid.status();
  EXPECT_EQ(fancy_grid->cols, 10);
  EXPECT_EQ(fancy_grid->rows, 8);
  EXPECT_FALSE(fancy_grid->column_major);
  ASSERT_EQ(fancy_grid->cells.size(), 80u);
  EXPECT_EQ(fancy_grid->cells[0].word, 0x1000);
  EXPECT_EQ(fancy_grid->cells[1].col, 1);
  EXPECT_EQ(fancy_grid->cells[1].row, 0);

  EXPECT_FALSE(ResolveDoorTilePattern(&rom, DoorDirection::North,
                                      DoorType::ExitMarker, nullptr)
                   .ok());
  EXPECT_FALSE(ResolveDoorTilePattern(&rom, DoorDirection::North,
                                      DoorType::UnusedCaveExit, nullptr)
                   .ok());

  const auto obj_grid = ResolveObjectTilePattern(&rom, 1, &*patterns);
  ASSERT_TRUE(obj_grid.ok()) << obj_grid.status();
  ASSERT_FALSE(obj_grid->cells.empty());
  EXPECT_EQ(obj_grid->cells[0].pc_address, 0x1E3Au);
  EXPECT_EQ(obj_grid->cells[0].word, 0x0999);
  EXPECT_TRUE(obj_grid->cells[0].overridden_by_patterns);

  const std::map<uint32_t, uint16_t> sparse = {
      {0x1E3A, 0x4890},
      {0x1E3C, 0x0000},
      {0x26B8, 0xC89E},
  };
  const std::string asm_text =
      SerializeDungeonTilePatternsAsm(sparse, "Generated wall overrides");
  const auto reparsed = ParseDungeonTilePatterns(asm_text);
  ASSERT_TRUE(reparsed.ok()) << reparsed.status() << "\n" << asm_text;
  EXPECT_EQ(reparsed->words, sparse);

  // SaveStagedDungeonTilePatterns creates a new file cleanly, then preserves
  // comments/assertions while updating owned words and appending new blocks.
  const auto staged_path = test::UniqueTempPath("staged_patterns.asm");
  const absl::Cleanup rm_staged = [&] {
    std::filesystem::remove(staged_path);
  };
  ASSERT_TRUE(
      SaveStagedDungeonTilePatterns(staged_path, {{0x1E3A, 0x1111}}, "Header")
          .ok());
  {
    std::ofstream out(staged_path, std::ios::binary | std::ios::trunc);
    out << "; Existing comment\n"
           "org $009E3A\n"
           "dw $1111\n"
           "assert pc() == $009E3C, \"Keep me\"\n";
  }
  ASSERT_TRUE(SaveStagedDungeonTilePatterns(
                  staged_path, {{0x1E3A, 0x2222}, {0x26B8, 0x3333}})
                  .ok());
  const auto reloaded = LoadDungeonTilePatterns(staged_path.string());
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(reloaded->words.at(0x1E3A), 0x2222);
  EXPECT_EQ(reloaded->words.at(0x26B8), 0x3333);
  EXPECT_NE(reloaded->source_text.find("; Existing comment"),
            std::string::npos);
  EXPECT_NE(reloaded->source_text.find("\"Keep me\""), std::string::npos);
}

TEST(DungeonTilePatternsTest,
     RoomSetTilePatternWordOverridesIsReadOnlyAndNonDirty) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  const auto original_bytes = rom.vector();

  Room room(/*room_id=*/0x10, &rom, /*game_data=*/nullptr);
  EXPECT_FALSE(room.HasUnsavedChanges());
  EXPECT_TRUE(room.tile_pattern_word_overrides().empty());

  room.SetTilePatternWordOverrides({{0x1E3A, 0x4890}, {0x1E52, 0xC822}});
  EXPECT_EQ(room.tile_pattern_word_overrides().size(), 2u);
  EXPECT_EQ(room.tile_pattern_word_overrides().at(0x1E3A), 0x4890);
  EXPECT_FALSE(room.HasUnsavedChanges());
  EXPECT_FALSE(room.object_stream_dirty());
  EXPECT_FALSE(room.header_dirty());
  EXPECT_EQ(rom.vector(), original_bytes);

  room.ClearTilePatternWordOverrides();
  EXPECT_TRUE(room.tile_pattern_word_overrides().empty());
  EXPECT_FALSE(room.HasUnsavedChanges());
  EXPECT_EQ(rom.vector(), original_bytes);
}

}  // namespace
}  // namespace yaze::zelda3
