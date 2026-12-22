#include "app/editor/sprite/sprite_authoring.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <vector>

#include "zelda3/sprite/sprite_catalog.h"

#include "app/editor/sprite/sprite_draw_import.h"
#include "app/editor/sprite/sprite_drawer.h"
#include "gtest/gtest.h"

namespace yaze::editor {
namespace {
TEST(SpriteAuthoringTest, VanillaCopyPreservesOffsetsAndPaintOrder) {
  auto frame = sprite_authoring::CopyVanillaLayout(
      {.sprite_id = 0x01,
       .name = "Two tiles",
       .tiles = {{0, 0, 0x20, 2, true}, {0, -16, 0x00, 2, true}}});
  ASSERT_EQ(frame.Tiles.size(), 2);
  EXPECT_EQ(sprite_authoring::OffsetX(frame.Tiles[0]), 0);
  EXPECT_EQ(sprite_authoring::OffsetY(frame.Tiles[0]), -16);
  EXPECT_EQ(frame.Tiles[0].id, 0);
  EXPECT_EQ(frame.Tiles[1].id, 0x20);
}

TEST(SpriteAuthoringTest, ZsmCanvasOriginRendersAtSpriteOrigin) {
  std::vector<uint8_t> graphics(0x10000, 1);
  SpriteDrawer drawer(graphics.data());
  gfx::Bitmap bitmap;
  bitmap.Create(32, 32, 8, std::vector<uint8_t>(1024, 0));
  zsprite::OamTile tile(128, 112, false, false, 0, 0, false, 3);
  drawer.DrawOamTile(bitmap, tile, 16, 16);
  EXPECT_EQ(bitmap.data()[16 * 32 + 16], 1);
  EXPECT_EQ(bitmap.data()[15 * 32 + 16], 0);
  tile.x = 120;
  tile.y = 104;
  drawer.DrawOamTile(bitmap, tile, 16, 16);
  EXPECT_EQ(bitmap.data()[8 * 32 + 8], 1);
}

TEST(SpriteAuthoringTest, DuplicateIsIndependentAndFrameCountIsBounded) {
  zsprite::ZSprite sprite;
  ASSERT_TRUE(sprite_authoring::AppendFrame(sprite));
  sprite.editor.Frames[0].Tiles.emplace_back();
  ASSERT_TRUE(sprite_authoring::AppendFrame(sprite, 0));
  sprite.editor.Frames[1].Tiles[0].id = 8;
  EXPECT_EQ(sprite.editor.Frames[0].Tiles[0].id, 0);
  sprite.editor.Frames.resize(256);
  EXPECT_FALSE(sprite_authoring::AppendFrame(sprite));
  EXPECT_FALSE(sprite_authoring::AppendFrame(sprite, 256));
}

TEST(SpriteAuthoringTest, DeleteRepairsRangesAndPreservesLastFrame) {
  zsprite::ZSprite sprite;
  sprite.editor.Frames.resize(5);
  sprite.animations.emplace_back(1, 3, 2, "Walk");
  sprite.animations.emplace_back(4, 4, 2, "Idle");
  ASSERT_TRUE(sprite_authoring::DeleteFrame(sprite, 2));
  EXPECT_EQ(sprite.animations[0].frame_start, 1);
  EXPECT_EQ(sprite.animations[0].frame_end, 2);
  EXPECT_EQ(sprite.animations[1].frame_start, 3);
  ASSERT_TRUE(sprite_authoring::DeleteFrame(sprite, 3));
  EXPECT_EQ(sprite.animations[1].frame_end, 2);
  sprite.editor.Frames.resize(1);
  EXPECT_FALSE(sprite_authoring::DeleteFrame(sprite, 0));
  EXPECT_FALSE(sprite_authoring::DeleteFrame(sprite, -1));
}

TEST(SpriteAuthoringTest, PlaybackRetainsRemainderAndCatchesUp) {
  zsprite::AnimationGroup animation(1, 3, 6, "Walk");
  int frame = 1;
  float remainder = 0;
  EXPECT_TRUE(sprite_authoring::Advance(animation, 4, 0.25f, frame, remainder));
  EXPECT_EQ(frame, 3);
  EXPECT_NEAR(remainder, 0.05f, 0.00001f);
  EXPECT_TRUE(sprite_authoring::Advance(animation, 4, 0.06f, frame, remainder));
  EXPECT_EQ(frame, 1);
  EXPECT_NEAR(remainder, 0.01f, 0.00001f);
}

TEST(SpriteAuthoringTest, PlaybackBoundsMalformedRangesWithoutChangingSource) {
  zsprite::AnimationGroup animation(240, 0, 0, "Imported");
  int frame = -1;
  float remainder = 0;
  sprite_authoring::Advance(animation, 2, 0.1f, frame, remainder);
  EXPECT_EQ(frame, 1);
  EXPECT_EQ(animation.frame_start, 240);
  EXPECT_EQ(animation.frame_speed, 0);
  EXPECT_FALSE(sprite_authoring::Advance(animation, 0, 1, frame, remainder));
  EXPECT_FALSE(sprite_authoring::Advance(
      animation, 2, std::numeric_limits<float>::infinity(), frame, remainder));
}

TEST(SpriteAuthoringTest, DrawExportUsesInheritedCoordinatesAndAttributeBits) {
  zsprite::ZSprite sprite;
  sprite.editor.Frames.resize(1);
  sprite.editor.Frames[0].Tiles.emplace_back(120, 96, true, true, 0x1AB, 5,
                                             true, 2);
  auto tables = sprite_authoring::ExportDrawTables(sprite);
  ASSERT_TRUE(tables.ok()) << tables.status();
  EXPECT_NE(tables->find(".x_offsets\n  dw -8"), std::string::npos);
  EXPECT_NE(tables->find(".y_offsets\n  dw -16"), std::string::npos);
  EXPECT_NE(tables->find(".chr\n  db 171"), std::string::npos);
  EXPECT_NE(tables->find(".properties\n  db 235"), std::string::npos);
  EXPECT_NE(tables->find(".sizes\n  db 2"), std::string::npos);
}

TEST(SpriteAuthoringTest, DrawExportRejectsUnrepresentableData) {
  zsprite::ZSprite sprite;
  EXPECT_FALSE(sprite_authoring::ExportDrawTables(sprite).ok());
  sprite.editor.Frames.resize(1);
  EXPECT_FALSE(sprite_authoring::ExportDrawTables(sprite).ok());
  sprite.editor.Frames[0].Tiles.resize(129);
  EXPECT_FALSE(sprite_authoring::ExportDrawTables(sprite).ok());
  sprite.editor.Frames[0].Tiles.resize(128);
  EXPECT_TRUE(sprite_authoring::ExportDrawTables(sprite).ok());
  sprite.editor.Frames[0].Tiles[0].z = 1;
  EXPECT_FALSE(sprite_authoring::ExportDrawTables(sprite).ok());
}

TEST(SpriteAuthoringTest, DrawTablesRoundTripPreservesEveryTileField) {
  zsprite::ZSprite sprite;
  sprite.editor.Frames.resize(2);
  sprite.editor.Frames[0].Tiles.emplace_back(120, 96, true, false, 0x1AB, 5,
                                             true, 2);
  sprite.editor.Frames[1].Tiles.emplace_back(136, 120, false, true, 0x20, 2,
                                             false, 1);
  auto tables = sprite_authoring::ExportDrawTables(sprite);
  ASSERT_TRUE(tables.ok());
  std::istringstream stream(*tables);
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(stream, line))
    lines.push_back(line);
  auto imported = sprite_authoring::ImportDrawTables(lines, 0);
  ASSERT_TRUE(imported.ok()) << imported.status();
  ASSERT_EQ(imported->size(), 2);
  for (int i = 0; i < 2; ++i) {
    const auto& expected = sprite.editor.Frames[i].Tiles[0];
    const auto& actual = (*imported)[i].Tiles[0];
    EXPECT_EQ(actual.x, expected.x);
    EXPECT_EQ(actual.y, expected.y);
    EXPECT_EQ(actual.id, expected.id);
    EXPECT_EQ(actual.palette, expected.palette);
    EXPECT_EQ(actual.priority, expected.priority);
    EXPECT_EQ(actual.size, expected.size);
    EXPECT_EQ(actual.mirror_x, expected.mirror_x);
    EXPECT_EQ(actual.mirror_y, expected.mirror_y);
  }
  // Expressions and specialized draw routines must never be guessed.
  for (auto& text : lines) {
    if (text == "  dw -8, 8")
      text = "  dw !offset, 8";
  }
  EXPECT_FALSE(sprite_authoring::ImportDrawTables(lines, 0).ok());
}

TEST(SpriteAuthoringTest,
     ImportDrawTablesAcceptsNegativeHexBinaryOffsetsAndUppercaseDirectives) {
  const std::vector<std::string> lines = {
      ".start_index", "  DB 0",     ".nbr_of_tiles", "  DB 0", ".x_offsets",
      "  DW -$08",    ".y_offsets", "  DW -%10000",  ".chr",   "  DB $10",
      ".properties",  "  DB $39",   ".sizes",        "  DB 2",
  };
  auto imported = sprite_authoring::ImportDrawTables(lines, 0);
  ASSERT_TRUE(imported.ok()) << imported.status();
  ASSERT_EQ(imported->size(), 1u);
  ASSERT_EQ((*imported)[0].Tiles.size(), 1u);
  EXPECT_EQ(sprite_authoring::OffsetX((*imported)[0].Tiles[0]), -8);
  EXPECT_EQ(sprite_authoring::OffsetY((*imported)[0].Tiles[0]), -16);

  auto bad_double_neg = lines;
  bad_double_neg[5] = "  DW --8";
  EXPECT_FALSE(sprite_authoring::ImportDrawTables(bad_double_neg, 0).ok());

  auto bad_neg_byte = lines;
  bad_neg_byte[9] = "  DB -$01";
  EXPECT_FALSE(sprite_authoring::ImportDrawTables(bad_neg_byte, 0).ok());
}

TEST(SpriteAuthoringTest, ZsmSaveNormalizesBoolBytesAndEmptyStatRoundTrip) {
  const auto path = std::filesystem::temp_directory_path() /
                    "yaze_zsm_bool_roundtrip_test.zsm";
  const auto read_file_bytes = [](const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
  };

  zsprite::ZSprite sprite;
  sprite.Reset();
  sprite.editor.Frames.resize(1);
  sprite.editor.Frames[0].Tiles.emplace_back(128, 112, true, false, 0x10, 2,
                                             true, 3);
  ASSERT_TRUE(sprite.Save(path.string()).ok());
  const std::vector<uint8_t> bytes_false = read_file_bytes(path);

  sprite.editor.Frames[0].Tiles[0].mirror_y = true;
  sprite.property_canfall.IsChecked = true;
  sprite.property_health.Text.clear();
  ASSERT_TRUE(sprite.Save(path.string()).ok());
  std::vector<uint8_t> bytes_true = read_file_bytes(path);
  ASSERT_EQ(bytes_false.size(), bytes_true.size());

  std::vector<size_t> changed_bool_offsets;
  for (size_t i = 0; i < bytes_false.size(); ++i) {
    if (bytes_false[i] != bytes_true[i]) {
      EXPECT_EQ(bytes_false[i], 0x00);
      EXPECT_EQ(bytes_true[i], 0x01);
      changed_bool_offsets.push_back(i);
    }
  }
  ASSERT_EQ(changed_bool_offsets.size(), 2u);

  zsprite::ZSprite reloaded;
  ASSERT_TRUE(reloaded.Load(path.string()).ok());
  ASSERT_EQ(reloaded.editor.Frames.size(), 1u);
  ASSERT_EQ(reloaded.editor.Frames[0].Tiles.size(), 1u);
  EXPECT_TRUE(reloaded.editor.Frames[0].Tiles[0].mirror_y);
  EXPECT_TRUE(reloaded.property_canfall.IsChecked);
  EXPECT_EQ(reloaded.property_health.Text, "0");

  // Non-canonical bool byte on disk must be rejected by ValidateZsmBytes.
  bytes_true[changed_bool_offsets[0]] = 0x42;
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes_true.data()),
              bytes_true.size());
  }
  zsprite::ZSprite invalid_reload;
  EXPECT_FALSE(invalid_reload.Load(path.string()).ok());

  reloaded.property_health.Text = "256";
  EXPECT_FALSE(reloaded.Save(path.string()).ok());
  reloaded.property_health.Text = "abc";
  EXPECT_FALSE(reloaded.Save(path.string()).ok());

  std::error_code ec;
  std::filesystem::remove(path, ec);
}

TEST(SpriteAuthoringTest, ImportDoesNotCrossGlobalLabelBoundary) {
  EXPECT_FALSE(sprite_authoring::ImportDrawTables(
                   {"LDA $00", "Other_Draw:", ".start_index", "db 0"}, 0)
                   .ok());
  EXPECT_FALSE(sprite_authoring::ImportDrawTables(
                   {".start_index", "db 0", ".start_index", "db 0"}, 0)
                   .ok());
}

TEST(SpriteAuthoringTest,
     ExplicitPaletteRowsSelectCorrectGroupAndRejectMissingRows) {
  gfx::PaletteGroup defaults, global, aux1, aux2, aux3;
  for (int i = 0; i < 8; ++i) {
    gfx::SnesPalette palette;
    palette.AddColor(gfx::SnesColor(i + 1));
    defaults.AddPalette(palette);
    aux2.AddPalette(palette);
  }
  project::SpriteAssetBinding binding;
  binding.palette_rows[0] = {"sprites_aux2", 7};
  auto selected = sprite_authoring::BindPaletteRows(binding, defaults, global,
                                                    aux1, aux2, aux3);
  ASSERT_TRUE(selected.ok());
  EXPECT_EQ(selected->palette(0), aux2.palette(7));
  EXPECT_EQ(selected->palette(1), defaults.palette(1));
  binding.palette_rows[0].index = 8;
  EXPECT_FALSE(sprite_authoring::BindPaletteRows(binding, defaults, global,
                                                 aux1, aux2, aux3)
                   .ok());
}

TEST(SpriteAuthoringTest, MapleExportRequiresFixedXAndLargeTiles) {
  zsprite::ZSprite sprite;
  sprite.editor.Frames.resize(1);
  sprite.editor.Frames[0].Tiles.emplace_back(128, 104, false, false, 0x113, 4,
                                             true, 3);
  EXPECT_TRUE(
      sprite_authoring::ValidateDrawAdapter(sprite, "oracle_maple_v1").ok());
  sprite.editor.Frames[0].Tiles[0].x = 129;
  EXPECT_FALSE(
      sprite_authoring::ValidateDrawAdapter(sprite, "oracle_maple_v1").ok());
  EXPECT_TRUE(sprite_authoring::ValidateDrawAdapter(sprite, "literal_v1").ok());
}

TEST(SpriteAuthoringTest,
     ZsmPreflightRejectsOversizedCountsAndTruncatedPayloads) {
  EXPECT_FALSE(zsprite::ValidateZsmBytes("\xff\xff\xff\x7f").ok());
  EXPECT_FALSE(zsprite::ValidateZsmBytes(std::string(4, '\0')).ok());
  std::string minimum(34,
                      '\0');  // Two zero counts, 20 booleans, six stat bytes.
  EXPECT_TRUE(zsprite::ValidateZsmBytes(minimum).ok());
  minimum[8] = 2;
  EXPECT_FALSE(zsprite::ValidateZsmBytes(minimum).ok());
  minimum[8] = 0;
  minimum += std::string("\xff\xff\xff\xff\x7f", 5);
  EXPECT_FALSE(zsprite::ValidateZsmBytes(minimum).ok());
}

TEST(SpriteAuthoringOracleSourceTest,
     ImportsLiteralFamiliesAndRejectsSpecializedMaple) {
  const char* root = std::getenv("YAZE_ORACLE_SOURCE_ROOT");
  if (!root)
    GTEST_SKIP()
        << "Set YAZE_ORACLE_SOURCE_ROOT for read-only source integration";
  for (const auto& [label, count] :
       std::vector<std::pair<std::string, int>>{{"Sprite_Mermaid_Draw", 4},
                                                {"Sprite_Librarian_Draw", 2},
                                                {"Sprite_Maple_Draw", 0}}) {
    auto source = zelda3::ReadSpriteSource(
        root, {"draw", "Sprites/NPCs/mermaid.asm", label});
    ASSERT_TRUE(source.ok()) << source.status();
    auto frames =
        sprite_authoring::ImportDrawTables(source->lines, source->label_line);
    if (count == 0) {
      auto maple = sprite_authoring::ImportDrawAsset(
          source->lines, source->label_line, "oracle_maple_v1");
      ASSERT_TRUE(maple.ok()) << maple.status();
      ASSERT_EQ(maple->size(), 2);
      ASSERT_EQ((*maple)[0].Tiles.size(), 2);
      EXPECT_EQ((*maple)[0].Tiles[0].x, 128);
      EXPECT_EQ((*maple)[0].Tiles[0].y, 104);
      EXPECT_EQ((*maple)[0].Tiles[0].id, 0x113);
      EXPECT_TRUE((*maple)[0].Tiles[0].size);
      auto changed = source->lines;
      for (auto& line : changed) {
        if (line.find("LDA #$02 : ORA $0F") != std::string::npos)
          line = "  LDA #$00 : ORA $0F : STA ($92), Y";
      }
      EXPECT_FALSE(
          sprite_authoring::ImportMapleDrawTables(changed, source->label_line)
              .ok());
      EXPECT_FALSE(frames.ok()) << label;
    } else {
      ASSERT_TRUE(frames.ok()) << label << ": " << frames.status();
      EXPECT_EQ(frames->size(), count);
      zsprite::ZSprite sprite;
      sprite.editor.Frames = *frames;
      EXPECT_TRUE(sprite_authoring::ExportDrawTables(sprite).ok());
    }
  }
}

TEST(SpriteAuthoringTest,
     ExportZSpriteMakerAsmEmitsDefinesStatsRoutinesAndDrawTables) {
  zsprite::ZSprite sprite;
  sprite.sprName = "Thunder Ghost 2";
  sprite.property_sprid.Text = "0x42";
  sprite.property_oamnbr.Text = "3";
  sprite.property_health.Text = "8";
  sprite.property_damage.Text = "4";
  sprite.property_palette.Text = "2";
  sprite.property_hitbox.Text = "3";
  sprite.property_prize.Text = "1";
  sprite.property_shadow.IsChecked = true;
  sprite.property_isboss.IsChecked = true;
  sprite.property_imperviousarrow.IsChecked = true;

  sprite.editor.Frames.resize(1);
  sprite.editor.Frames[0].Tiles.emplace_back(120, 104, false, false, 0x00, 2,
                                             true, 3);
  sprite.editor.Frames[0].Tiles.emplace_back(136, 104, true, false, 0x02, 2,
                                             false, 3);
  sprite.animations.emplace_back(0, 0, 6, "Idle");
  sprite.userRoutines.emplace_back("Sprite_Custom_Action", "  LDA #$01\n  RTS");

  auto asm_or = sprite_authoring::ExportZSpriteMakerAsm(sprite);
  ASSERT_TRUE(asm_or.ok()) << asm_or.status();
  const std::string& asm_text = *asm_or;

  EXPECT_NE(asm_text.find("!SPRID              = 0x42"), std::string::npos);
  EXPECT_NE(asm_text.find("!NbrTiles           = 03"), std::string::npos);
  EXPECT_NE(asm_text.find("!Shadow             = 01"), std::string::npos);
  EXPECT_NE(asm_text.find("!Boss               = 01"), std::string::npos);
  EXPECT_NE(asm_text.find("!ImperviousArrow    = 01"), std::string::npos);
  EXPECT_NE(asm_text.find("!Harmless           = 00"), std::string::npos);
  EXPECT_NE(asm_text.find("!Health             = $08"), std::string::npos);
  EXPECT_NE(asm_text.find("!Damage             = $04"), std::string::npos);
  EXPECT_NE(asm_text.find("!Palette            = $02"), std::string::npos);
  EXPECT_NE(asm_text.find("!Hitbox             = $03"), std::string::npos);
  EXPECT_NE(asm_text.find("!Prize              = $01"), std::string::npos);
  EXPECT_NE(asm_text.find("%Set_Sprite_Properties(Sprite_Thunder_Ghost_2_Prep, "
                          "Sprite_Thunder_Ghost_2_Long)"),
            std::string::npos);
  EXPECT_NE(asm_text.find("Sprite_Thunder_Ghost_2_Main:"), std::string::npos);
  EXPECT_NE(asm_text.find("Sprite_Thunder_Ghost_2_Draw:"), std::string::npos);
  EXPECT_NE(asm_text.find(".start_index"), std::string::npos);
  EXPECT_NE(asm_text.find(".nbr_of_tiles"), std::string::npos);
  EXPECT_NE(asm_text.find("; Routine: Sprite_Custom_Action"),
            std::string::npos);
  EXPECT_NE(asm_text.find("LDA #$01"), std::string::npos);
}

TEST(SpriteAuthoringTest,
     StampFootprintAndComputeFrameBoundsProduceExpectedRects) {
  {
    zsprite::Frame f;
    auto st = sprite_authoring::StampFootprint(
        f, sprite_authoring::FootprintPreset::k16x16, 0x10, 1);
    ASSERT_TRUE(st.ok());
    EXPECT_EQ(*st, 1u);
    const auto b = sprite_authoring::ComputeFrameBounds(f);
    EXPECT_TRUE(b.valid);
    EXPECT_EQ(b.width(), 16);
    EXPECT_EQ(b.height(), 16);
  }
  {
    zsprite::Frame f;
    auto st = sprite_authoring::StampFootprint(
        f, sprite_authoring::FootprintPreset::k16x24Npc, 0x20, 2);
    ASSERT_TRUE(st.ok());
    EXPECT_EQ(*st, 3u);
    const auto b = sprite_authoring::ComputeFrameBounds(f);
    EXPECT_EQ(b.width(), 16);
    EXPECT_EQ(b.height(), 24);
  }
  {
    zsprite::Frame f;
    auto st = sprite_authoring::StampFootprint(
        f, sprite_authoring::FootprintPreset::k16x32Tall);
    ASSERT_TRUE(st.ok());
    EXPECT_EQ(*st, 2u);
    const auto b = sprite_authoring::ComputeFrameBounds(f);
    EXPECT_EQ(b.width(), 16);
    EXPECT_EQ(b.height(), 32);
  }
  {
    zsprite::Frame f;
    auto st = sprite_authoring::StampFootprint(
        f, sprite_authoring::FootprintPreset::k32x32Boss);
    ASSERT_TRUE(st.ok());
    EXPECT_EQ(*st, 4u);
    const auto b = sprite_authoring::ComputeFrameBounds(f);
    EXPECT_EQ(b.width(), 32);
    EXPECT_EQ(b.height(), 32);
  }
  {
    zsprite::Frame full;
    full.Tiles.resize(127);
    EXPECT_FALSE(sprite_authoring::StampFootprint(
                     full, sprite_authoring::FootprintPreset::k16x32Tall)
                     .ok());
  }
}

TEST(SpriteAuthoringTest,
     HitTestOamTilePrioritizesTopmostTileAndMoveSnapsToGrid) {
  zsprite::Frame frame;
  // Tile 0 sits at offset (0, 0) -> bitmap (128, 128), size 16x16.
  frame.Tiles.emplace_back(128, 112, false, false, 0, 0, true, 3);
  // Tile 1 overlaps at offset (4, 4) -> bitmap (132, 132), size 8x8.
  frame.Tiles.emplace_back(132, 116, false, false, 1, 0, false, 3);
  // Tile 2 sits separated at offset (24, 0) -> bitmap (152, 128), size 8x8.
  frame.Tiles.emplace_back(152, 112, false, false, 2, 0, false, 3);

  // Overlapping point picks index 0 (topmost draw order).
  EXPECT_EQ(sprite_authoring::HitTestOamTile(frame, 133, 133), 0);
  // Non-overlapping corner of tile 2 hits index 2.
  EXPECT_EQ(sprite_authoring::HitTestOamTile(frame, 155, 131), 2);
  // Outside all tiles returns -1.
  EXPECT_EQ(sprite_authoring::HitTestOamTile(frame, 10, 10), -1);

  // Dragging without grid snap preserves exact 1px delta.
  const auto free_move =
      sprite_authoring::MoveOamTileWithSnap(128, 112, 3, -5, false);
  EXPECT_EQ(free_move.first, 131);
  EXPECT_EQ(free_move.second, 107);

  // Dragging with 8px grid snap aligns relative to (kOriginX=128, kOriginY=112).
  const auto snapped_move =
      sprite_authoring::MoveOamTileWithSnap(128, 112, 11, -13, true);
  EXPECT_EQ(snapped_move.first, 136);
  EXPECT_EQ(snapped_move.second, 96);
}

TEST(SpriteAuthoringTest, ScanDirectoryForZsmFilesFiltersAndRespectsDepth) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / "yaze_zsm_scan_test";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root / "sub" / "nested", ec);

  {
    std::ofstream(root / "a.zsm").put('x');
    std::ofstream(root / "b.ZSM").put('x');
    std::ofstream(root / "ignore.asm").put('x');
    std::ofstream(root / "sub" / "c.zsm").put('x');
    std::ofstream(root / "sub" / "nested" / "deep.zsm").put('x');
  }

  const auto shallow = sprite_authoring::ScanDirectoryForZsmFiles(root, 50, 1);
  EXPECT_EQ(shallow.size(), 3u);
  const auto all = sprite_authoring::ScanDirectoryForZsmFiles(root, 50, 4);
  EXPECT_EQ(all.size(), 4u);

  std::filesystem::remove_all(root, ec);
}
}  // namespace
}  // namespace yaze::editor
