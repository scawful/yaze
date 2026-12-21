#include "app/editor/overworld/entity/exit_door_draw.h"
#include "app/editor/overworld/overworld_editor.h"

#include <memory>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "app/editor/shell/feedback/toast_manager.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "test_utils/overworld_model_test_peer.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {

class OverworldEditorStateTestPeer {
 public:
  static EditingMode CurrentMode(const OverworldEditor& editor) {
    return editor.current_mode;
  }
  static bool AutomationSetTile(OverworldEditor& editor, int x, int y,
                                int tile_id) {
    return editor.AutomationSetTile(x, y, tile_id);
  }
  static int AutomationGetTile(OverworldEditor& editor, int x, int y) {
    return editor.AutomationGetTile(x, y);
  }
  static absl::Status PlaceBrushAt(OverworldEditor& editor,
                                   const TileBrush& brush, int x, int y) {
    return editor.tile_painting_->PlaceBrushAt(brush, x, y);
  }
  static void InitEditorPaintingForTest(OverworldEditor& editor) {
    zelda3::OverworldModelTestPeer::SetLoaded(editor.overworld_, true);
    auto& tiles = *editor.overworld_.mutable_map_tiles();
    tiles.light_world.assign(256, std::vector<uint16_t>(256, 0));
    tiles.dark_world.assign(256, std::vector<uint16_t>(256, 0));
    tiles.special_world.assign(256, std::vector<uint16_t>(256, 0));
    editor.InitTilePaintingManager();
  }
  static void InitCanvasNavigationForTest(OverworldEditor& editor) {
    editor.InitCanvasNavigationManager();
  }
  static void AttachGameData(OverworldEditor& editor, zelda3::GameData* gd) {
    editor.game_data_ = gd;
    for (int id = 0; id < editor.overworld_.materialized_map_count(); ++id) {
      if (auto* map = editor.overworld_.mutable_overworld_map(id)) {
        map->SetGameData(gd);
      }
    }
  }
  static void SeedGraphicsCache(OverworldEditor& editor, int map_id) {
    auto bmp = std::make_unique<gfx::Bitmap>();
    bmp->Create(128, 32, 8, std::vector<uint8_t>(128 * 32, 1));
    editor.current_graphics_set_[map_id] = std::move(bmp);
  }
  static bool HasGraphicsCache(const OverworldEditor& editor, int map_id) {
    return editor.current_graphics_set_.contains(map_id);
  }
  static void ForceRefresh(OverworldEditor& editor, int map_id) {
    editor.ForceRefreshGraphics(map_id);
  }
  static zelda3::Overworld& World(OverworldEditor& editor) {
    return editor.overworld_;
  }
  static int CurrentMap(const OverworldEditor& editor) {
    return editor.current_map_;
  }
};

namespace {

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionLeavesValidSelectionUntouched) {
  int current_world = 1;
  int current_map = 0x40;

  EXPECT_FALSE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 1);
  EXPECT_EQ(current_map, 0x40);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionClampsNegativeMapToWorldStart) {
  int current_world = 1;
  int current_map = -7;

  EXPECT_TRUE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 1);
  EXPECT_EQ(current_map, 0x40);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionClampsOversizedMapIntoValidWorld) {
  int current_world = 4;
  int current_map = 0x103;

  EXPECT_TRUE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 2);
  EXPECT_EQ(current_map, 0x80);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionClampsSpecialTailToLoadedSpecialMap) {
  int current_world = 2;
  int current_map = 0xBF;

  EXPECT_TRUE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 2);
  EXPECT_EQ(current_map, 0x80);
}

TEST(OverworldEditorStateTest, NormalizeMapSelectionRealignsWorldToValidMap) {
  int current_world = 0;
  int current_map = 0x81;

  EXPECT_TRUE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 2);
  EXPECT_EQ(current_map, 0x81);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionKeepsProjectTerrainInSpecialWorld) {
  for (int map_id : {0xA0, 0xBF}) {
    int current_world = 0;
    int current_map = map_id;
    EXPECT_TRUE(OverworldEditor::NormalizeMapSelection(current_world,
                                                       current_map, 192));
    EXPECT_EQ(current_world, 2);
    EXPECT_EQ(current_map, map_id);
    EXPECT_FALSE(OverworldEditor::NormalizeMapSelection(current_world,
                                                        current_map, 192));
  }
}

TEST(OverworldEditorStateTest, ProjectPathAloneDoesNotExposeTerrainMaps) {
  project::YazeProject project;
  project.lyra_terrain_file = "missing.lyra-terrain.json";
  EditorDependencies deps;
  deps.project = &project;
  OverworldEditor editor(nullptr, deps);
  EXPECT_EQ(editor.DisplayedMapCount(), 160);
  EXPECT_FALSE(editor.IsProjectTerrainMap(0xA0));
  EXPECT_FALSE(editor.IsProjectTerrainMap(0xBF));
}

TEST(OverworldEditorStateTest, NullRomSaveReturnsFailedPrecondition) {
  OverworldEditor editor(nullptr);

  const auto status = editor.Save();

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
}

TEST(OverworldEditorStateTest, UnloadedContextSnapshotIsStillInformative) {
  OverworldEditor editor(nullptr);
  const EditorContextSnapshot snapshot = editor.BuildContextSnapshot();
  EXPECT_EQ(snapshot.category, "Overworld");
  EXPECT_EQ(snapshot.title, "Overworld");
  EXPECT_NE(snapshot.subtitle.find("Load a ROM"), std::string::npos);
  EXPECT_TRUE(snapshot.actions.empty());
}

auto EntranceRecordState(const zelda3::OverworldEntrance& value) {
  return std::make_tuple(value.map_id_, value.map_pos_, value.entrance_id_,
                         value.x_, value.y_, value.game_x_, value.game_y_,
                         value.entity_id_, value.entity_type_, value.is_hole_,
                         value.deleted);
}

auto ReturnRecordState(const zelda3::OverworldExit& value) {
  return std::make_tuple(
      value.room_id_, value.map_id_, value.map_pos_, value.x_player_,
      value.y_player_, value.x_scroll_, value.y_scroll_, value.x_camera_,
      value.y_camera_, value.scroll_mod_x_, value.scroll_mod_y_,
      value.door_type_1_, value.door_type_2_, value.x_, value.y_, value.game_x_,
      value.game_y_, value.entity_id_, value.entity_type_, value.is_automatic_,
      value.is_hole_, value.deleted_);
}

class OverworldRecordEditLifecycleTest : public ::testing::Test {
 protected:
  static constexpr size_t kEntranceRow = 5;
  static constexpr size_t kReturnRow = 7;

  void SetUp() override {
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    rom_[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
    rom_[zelda3::kOverworldEntranceExpandedFlagPos] = 0;
    editor_ = std::make_unique<OverworldEditor>(&rom_);
    auto& maps = Maps();
    maps.reserve(192);
    // Synthetic loaded map models establish edit geometry only. This fixture
    // does not admit a runtime writer or load expanded terrain into the ROM.
    for (int i = 0; i < 192; ++i) {
      maps.emplace_back(i, &rom_);
      maps.back().SetAsSmallMap(i);
    }
    auto& entrances = Entrances();
    entrances.reserve(256);
    for (int i = 0; i < 256; ++i) {
      entrances.emplace_back((i % 32) * 16, (i / 32) * 16,
                             static_cast<uint8_t>(i), 0, 0, false);
      entrances.back().entity_id_ = i;
      entrances.back().UpdateMapProperties(0);
    }
    auto& returns = Returns();
    returns.reserve(zelda3::kNumOverworldExits);
    for (int i = 0; i < zelda3::kNumOverworldExits; ++i) {
      returns.emplace_back(i + 1, 0, 0, 0, 0, 48, 32, 0, 0, 1, 2, 0x1234,
                           0x5678);
      returns.back().entity_id_ = i;
      returns.back().UpdateMapProperties(0, &editor_->overworld());
    }
    rom_.set_dirty(false);
  }

  std::vector<zelda3::OverworldMap>& Maps() {
    return const_cast<std::vector<zelda3::OverworldMap>&>(
        editor_->overworld().overworld_maps());
  }
  std::vector<zelda3::OverworldEntrance>& Entrances() {
    return *editor_->overworld().mutable_entrances();
  }
  std::vector<zelda3::OverworldExit>& Returns() {
    return *editor_->overworld().mutable_exits();
  }
  zelda3::OverworldEntrance MovedEntrance() {
    auto value = Entrances()[kEntranceRow];
    value.map_id_ = 0xB0;
    value.x_ = 21 * 16;
    value.y_ = 6 * 512 + 9 * 16;
    value.entrance_id_ = 0x0B;
    return value;
  }
  zelda3::OverworldExit MovedReturn() {
    auto value = Returns()[kReturnRow];
    value.room_id_ = 0x83;
    value.map_id_ = 0xB0;
    value.x_ = 22 * 16;
    value.y_ = 6 * 512 + 11 * 16;
    return value;
  }

  Rom rom_;
  std::unique_ptr<OverworldEditor> editor_;
};

TEST_F(OverworldRecordEditLifecycleTest,
       CastleDoorAlignmentOnlyMovesTheAnimation) {
  for (const auto& [slot, room, original, x, y, expected] :
       {std::tuple{13, 0x59, 0x8AB6, 27, 9, 0x84B6},
        std::tuple{8, 0x56, 0x8692, 9, 4, 0x8212}}) {
    auto& row = Returns()[slot];
    row.room_id_ = room;
    row.door_type_1_ = 0;
    row.door_type_2_ = original;
    const auto before = ReturnRecordState(row);
    auto aligned = PlanExitDoorDraw(row, x, y, 31, 31);
    ASSERT_TRUE(aligned.ok()) << aligned.status();
    auto after = row;
    after.door_type_2_ = expected;
    ASSERT_TRUE(editor_->ApplyExitEdit(&row, *aligned).ok());
    EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(after));
    ASSERT_TRUE(editor_->Undo().ok());
    EXPECT_EQ(ReturnRecordState(row), before);
  }
}

TEST_F(OverworldRecordEditLifecycleTest,
       DoorDrawingTwoMovesUndoRedoAndReloadKeepTheReturn) {
  using Style = zelda3::ExitDoorOverlayStyle;
  auto& row = Returns()[kReturnRow];
  row.x_camera_ = 0x129;
  row.y_camera_ = 0x132;
  row.map_pos_ = 0x178;
  zelda3::EncodeExitDoorOverlay(Style::kWooden, 6, 31, &row.door_type_1_,
                                &row.door_type_2_);
  const auto original = row;
  const auto neighbor = ReturnRecordState(Returns()[kReturnRow + 1]);
  ASSERT_TRUE(zelda3::SaveExits(&rom_, Returns()).ok());
  const auto initial = rom_.vector();
  const auto& world = editor_->overworld();
  EXPECT_FALSE(PlanExitDoorStyle(row, Style::kPalace, 6, 31, 31, 31).ok());
  EXPECT_FALSE(PlanExitDoorAtPixel(row, Style::kWooden, 496, 48, world).ok());
  EXPECT_FALSE(PlanExitDoorAtPixel(row, Style::kWooden, 0, 0, world).ok());
  EXPECT_FALSE(PlanExitDoorAtPixel(row, Style::kPalace, 48, 496, world).ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(original));
  EXPECT_EQ(rom_.vector(), initial);
  auto first = PlanExitDoorAtPixel(row, Style::kPalace, 479, 480, world);
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_TRUE(editor_->ApplyExitEdit(&row, *first).ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*first));
  auto second = PlanExitDoorDraw(row, 29, 30, 31, 31);
  ASSERT_TRUE(second.ok()) << second.status();
  ASSERT_TRUE(editor_->ApplyExitEdit(&row, *second).ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*second));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*first));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(original));
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*second));
  EXPECT_EQ(ReturnRecordState(Returns()[kReturnRow + 1]), neighbor);
  ASSERT_TRUE(zelda3::SaveExits(&rom_, Returns()).ok());
  // Construct expected bytes independently of the overlay encoder.
  auto expected = initial;
  const auto write = [&](int base, uint16_t word) {
    expected.at(base + 2 * kReturnRow) = word & 0xFF;
    expected.at(base + 2 * kReturnRow + 1) = word >> 8;
  };
  write(zelda3::OWExitDoorType1, 0);
  write(zelda3::OWExitDoorType2, 0x8000 | ((30 * 64 + 29) << 1));
  ASSERT_EQ(rom_.vector(), expected);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  auto loaded = zelda3::LoadExits(&reopened);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  const auto& saved = loaded->at(kReturnRow);
  EXPECT_EQ(saved.room_id_, original.room_id_);
  EXPECT_EQ(saved.map_pos_, original.map_pos_);
  EXPECT_EQ(saved.x_player_, original.x_player_);
  EXPECT_EQ(saved.y_player_, original.y_player_);
  EXPECT_EQ(saved.x_camera_, original.x_camera_);
  EXPECT_EQ(saved.y_camera_, original.y_camera_);
  const auto overlay = zelda3::DecodeExitDoorOverlay(saved);
  EXPECT_EQ(overlay.style, Style::kPalace);
  EXPECT_EQ(overlay.local_tile_x, 29);
  EXPECT_EQ(overlay.local_tile_y, 30);
}

TEST_F(OverworldRecordEditLifecycleTest,
       UnchangedLoadedReturnAndRoomOnlyEditPreserveRetainedCamera) {
  auto& value = Returns()[kReturnRow];
  value.map_id_ = 0x12;
  value.x_ = value.x_player_ = 1032;
  value.y_ = value.y_player_ = 1048;
  value.game_x_ = 0;
  value.game_y_ = 1;
  value.x_scroll_ = 1000;
  value.y_scroll_ = 1010;
  value.x_camera_ = 1222;
  value.y_camera_ = 1111;
  value.map_pos_ = 0x1357;
  value.is_automatic_ = true;  // Loaded records do not persist this preference.
  const auto before = ReturnRecordState(value);
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, value).ok());
  EXPECT_EQ(ReturnRecordState(value), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_FALSE(editor_->CanUndo());

  auto draft = value;
  draft.room_id_ = 0x83;
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, draft).ok());
  EXPECT_EQ(value.room_id_, 0x83);
  EXPECT_EQ(value.x_scroll_, 1000);
  EXPECT_EQ(value.y_scroll_, 1010);
  EXPECT_EQ(value.x_camera_, 1222);
  EXPECT_EQ(value.y_camera_, 1111);
  EXPECT_EQ(value.map_pos_, 0x1357);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(value), before);
}

TEST_F(OverworldRecordEditLifecycleTest,
       MovedEntranceDerivesSavedPositionAndHasOneUndoStep) {
  auto& value = Entrances()[kEntranceRow];
  const auto before = EntranceRecordState(value);
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&value, MovedEntrance()).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(value.map_id_, 0xB0);
  EXPECT_EQ(value.entrance_id_, 0x0B);
  EXPECT_EQ(value.game_x_, 21);
  EXPECT_EQ(value.game_y_, 9);
  EXPECT_EQ(value.map_pos_, ((9 * 64) + 21) * 2);
  const auto after = EntranceRecordState(value);

  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&value, value).ok());
  EXPECT_FALSE(rom_.dirty());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(EntranceRecordState(value), before);
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(EntranceRecordState(value), after);
  EXPECT_EQ(editor_->Redo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       RectangularParentEditsPreserveWideRightAndTallBottomCoordinates) {
  struct Destination {
    bool wide;
    int x;
    int y;
    int game_x;
    int game_y;
    int entrance_position;
    int scroll_x;
    int scroll_y;
    int camera_x;
    int camera_y;
    int return_vram;
  };
  const Destination destinations[] = {
      {true, 528, 3232, 33, 10, 0x0542, 408, 3152, 535, 3263, 0x02B2},
      {false, 160, 3648, 10, 36, 0x1214, 40, 3568, 167, 3679, 0x0F84}};
  for (const auto& destination : destinations) {
    SCOPED_TRACE(destination.wide ? "wide right" : "tall bottom");
    Maps()[0xB0].SetAsSmallMap(0xB0);
    Maps()[0xB1].SetAsSmallMap(0xB1);
    Maps()[0xB8].SetAsSmallMap(0xB8);
    if (destination.wide) {
      Maps()[0xB0].SetAsWideMap(0xB0, 0);
      Maps()[0xB1].SetAsWideMap(0xB0, 1);
    } else {
      Maps()[0xB0].SetAsTallMap(0xB0, 0);
      Maps()[0xB8].SetAsTallMap(0xB0, 2);
    }
    auto& entrance = Entrances()[kEntranceRow];
    auto& returning = Returns()[kReturnRow];
    const auto entrance_before = EntranceRecordState(entrance);
    const auto return_before = ReturnRecordState(returning);
    auto entrance_draft = MovedEntrance();
    entrance_draft.x_ = destination.x;
    entrance_draft.y_ = destination.y;
    auto return_draft = MovedReturn();
    return_draft.x_ = destination.x;
    return_draft.y_ = destination.y;
    ASSERT_TRUE(editor_->ApplyEntranceEdit(&entrance, entrance_draft).ok());
    ASSERT_TRUE(editor_->ApplyExitEdit(&returning, return_draft).ok());
    EXPECT_TRUE(rom_.dirty());
    EXPECT_EQ(entrance.map_id_, 0xB0);
    EXPECT_EQ(entrance.game_x_, destination.game_x);
    EXPECT_EQ(entrance.game_y_, destination.game_y);
    EXPECT_EQ(entrance.map_pos_, destination.entrance_position);
    EXPECT_EQ(returning.map_id_, 0xB0);
    EXPECT_EQ(returning.x_player_, destination.x);
    EXPECT_EQ(returning.y_player_, destination.y);
    EXPECT_EQ(returning.game_x_, destination.game_x);
    EXPECT_EQ(returning.game_y_, destination.game_y);
    EXPECT_EQ(returning.x_scroll_, destination.scroll_x);
    EXPECT_EQ(returning.y_scroll_, destination.scroll_y);
    EXPECT_EQ(returning.x_camera_, destination.camera_x);
    EXPECT_EQ(returning.y_camera_, destination.camera_y);
    EXPECT_EQ(returning.map_pos_, destination.return_vram);
    ASSERT_TRUE(editor_->Undo().ok());
    ASSERT_TRUE(editor_->Undo().ok());
    EXPECT_EQ(EntranceRecordState(entrance), entrance_before);
    EXPECT_EQ(ReturnRecordState(returning), return_before);
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
    rom_.set_dirty(false);
  }
}

TEST_F(OverworldRecordEditLifecycleTest,
       RectangularEditsRejectChildSelectionAndForeignPhysicalPage) {
  auto& entrance = Entrances()[kEntranceRow];
  auto& returning = Returns()[kReturnRow];
  const auto entrance_before = EntranceRecordState(entrance);
  const auto return_before = ReturnRecordState(returning);
  for (bool wide : {true, false}) {
    SCOPED_TRACE(wide ? "wide right" : "tall bottom");
    const int child = wide ? 0xB1 : 0xB8;
    if (wide) {
      Maps()[0xB0].SetAsWideMap(0xB0, 0);
      Maps()[child].SetAsWideMap(0xB0, 1);
    } else {
      Maps()[0xB0].SetAsTallMap(0xB0, 0);
      Maps()[child].SetAsTallMap(0xB0, 2);
    }
    auto entrance_draft = MovedEntrance();
    auto return_draft = MovedReturn();
    entrance_draft.x_ = return_draft.x_ = wide ? 528 : 160;
    entrance_draft.y_ = return_draft.y_ = wide ? 3232 : 3648;
    entrance_draft.map_id_ = return_draft.map_id_ = child;
    EXPECT_FALSE(editor_->ApplyEntranceEdit(&entrance, entrance_draft).ok());
    EXPECT_FALSE(editor_->ApplyExitEdit(&returning, return_draft).ok());
    EXPECT_EQ(EntranceRecordState(entrance), entrance_before);
    EXPECT_EQ(ReturnRecordState(returning), return_before);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);

    // The parent still has rectangular geometry, but the physical page now
    // belongs to another root. Geometry alone cannot grant page ownership.
    Maps()[child].SetAsSmallMap(child);
    entrance_draft.map_id_ = return_draft.map_id_ = 0xB0;
    EXPECT_FALSE(editor_->ApplyEntranceEdit(&entrance, entrance_draft).ok());
    EXPECT_FALSE(editor_->ApplyExitEdit(&returning, return_draft).ok());
    EXPECT_EQ(EntranceRecordState(entrance), entrance_before);
    EXPECT_EQ(ReturnRecordState(returning), return_before);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  }
}

TEST_F(OverworldRecordEditLifecycleTest,
       LegacyHoleRejectsTopRowsAndBoundaryPositionSurvivesReload) {
  rom_[zelda3::kOverworldEntranceExpandedFlagPos] = 0xB8;
  auto& holes = *editor_->overworld().mutable_holes();
  holes.reserve(zelda3::kNumOverworldHoles);
  for (int i = 0; i < zelda3::kNumOverworldHoles; ++i) {
    holes.emplace_back(i * 16, 256, static_cast<uint8_t>(i), 0, 0, true);
    holes.back().entity_id_ = i;
    holes.back().UpdateMapProperties(0);
  }
  auto& hole = holes.front();
  const auto before = EntranceRecordState(hole);
  auto draft = hole;
  draft.x_ = 16;
  draft.y_ = 16;
  EXPECT_FALSE(editor_->ApplyEntranceEdit(&hole, draft).ok());
  EXPECT_EQ(EntranceRecordState(hole), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);

  draft.y_ = 128;
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&hole, draft).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(hole.game_x_, 1);
  EXPECT_EQ(hole.game_y_, 8);
  EXPECT_EQ(hole.map_pos_, 0x0402);
  const auto after = EntranceRecordState(hole);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(EntranceRecordState(hole), before);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(EntranceRecordState(hole), after);
  ASSERT_TRUE(zelda3::SaveHoles(&rom_, holes).ok());
  const auto stored_position = rom_.ReadWord(zelda3::kOverworldHolePos);
  ASSERT_TRUE(stored_position.ok()) << stored_position.status();
  EXPECT_EQ(*stored_position, 0x0002);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  const auto reloaded = zelda3::LoadHoles(&reopened);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  ASSERT_EQ(reloaded->size(), zelda3::kNumOverworldHoles);
  EXPECT_EQ(reloaded->front().map_id_, 0);
  EXPECT_EQ(reloaded->front().x_, 16);
  EXPECT_EQ(reloaded->front().y_, 128);
  EXPECT_EQ(reloaded->front().map_pos_, 0x0402);
  EXPECT_TRUE(reloaded->front().is_hole_);
  EXPECT_EQ(reloaded->at(1).map_pos_, holes[1].map_pos_);
}

TEST_F(OverworldRecordEditLifecycleTest,
       ExpandedEntranceHoleAllowsPositionAboveLegacyBoundary) {
  auto& hole = Entrances()[kEntranceRow];
  hole.is_hole_ = true;
  auto draft = hole;
  draft.x_ = 16;
  draft.y_ = 16;
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&hole, draft).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(hole.game_x_, 1);
  EXPECT_EQ(hole.game_y_, 1);
  EXPECT_EQ(hole.map_pos_, 0x0082);
}

TEST_F(OverworldRecordEditLifecycleTest,
       MovedReturnDerivesPlayerCameraAndVramWithExactUndoRedo) {
  auto& value = Returns()[kReturnRow];
  const auto before = ReturnRecordState(value);
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, MovedReturn()).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(value.map_id_, 0xB0);
  EXPECT_EQ(value.room_id_, 0x83);
  EXPECT_EQ(value.x_player_, 352);
  EXPECT_EQ(value.y_player_, 3248);
  EXPECT_EQ(value.game_x_, 22);
  EXPECT_EQ(value.game_y_, 11);
  EXPECT_EQ(value.x_scroll_, 232);
  EXPECT_EQ(value.y_scroll_, 3168);
  EXPECT_EQ(value.x_camera_, 359);
  EXPECT_EQ(value.y_camera_, 3279);
  EXPECT_EQ(value.map_pos_, 0x031C);
  const auto after = ReturnRecordState(value);

  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, value).ok());
  EXPECT_FALSE(rom_.dirty());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(value), before);
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(ReturnRecordState(value), after);
  EXPECT_EQ(editor_->Redo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       ManualReturnPreservesAuthoredCameraScrollAndOtherSavedFields) {
  auto& value = Returns()[kReturnRow];
  const auto before = ReturnRecordState(value);
  auto draft = MovedReturn();
  draft.is_automatic_ = false;
  draft.x_camera_ = 0x017F;
  draft.y_camera_ = 0x0CFF;
  draft.x_scroll_ = 0x0080;
  draft.y_scroll_ = 0x0C20;
  draft.scroll_mod_x_ = 0x12;
  draft.scroll_mod_y_ = 0x34;
  draft.door_type_1_ = 0x4567;
  draft.door_type_2_ = 0x89AB;
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, draft).ok());
  EXPECT_EQ(value.x_player_, draft.x_);
  EXPECT_EQ(value.y_player_, draft.y_);
  EXPECT_EQ(value.x_camera_, draft.x_camera_);
  EXPECT_EQ(value.y_camera_, draft.y_camera_);
  EXPECT_EQ(value.x_scroll_, draft.x_scroll_);
  EXPECT_EQ(value.y_scroll_, draft.y_scroll_);
  EXPECT_EQ(value.map_pos_, 0x0110);
  const auto after = ReturnRecordState(value);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(value), before);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(ReturnRecordState(value), after);
}

TEST_F(OverworldRecordEditLifecycleTest,
       InvalidEntranceEditsLeaveRecordHistoryAndDirtyStateUnchanged) {
  auto& value = Entrances()[kEntranceRow];
  const auto before = EntranceRecordState(value);
  std::vector<zelda3::OverworldEntrance> drafts;
  auto draft = MovedEntrance();
  draft.x_ = -16;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.x_ = 512;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.y_ = 4096;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.x_ += 1;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.map_id_ = 0xC0;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.is_hole_ = true;
  drafts.push_back(draft);
  for (size_t i = 0; i < drafts.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_FALSE(editor_->ApplyEntranceEdit(&value, drafts[i]).ok());
    EXPECT_EQ(EntranceRecordState(value), before);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  }
  auto foreign = value;
  EXPECT_EQ(editor_->ApplyEntranceEdit(&foreign, MovedEntrance()).code(),
            absl::StatusCode::kNotFound);
  Maps().erase(Maps().begin() + 0xB0, Maps().end());
  EXPECT_FALSE(editor_->ApplyEntranceEdit(&value, MovedEntrance()).ok());
  EXPECT_EQ(EntranceRecordState(value), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       InvalidReturnEditsLeaveRecordHistoryAndDirtyStateUnchanged) {
  auto& value = Returns()[kReturnRow];
  const auto before = ReturnRecordState(value);
  std::vector<zelda3::OverworldExit> drafts;
  auto draft = MovedReturn();
  draft.x_ = -1;
  drafts.push_back(draft);
  draft = MovedReturn();
  draft.x_ = 512;
  drafts.push_back(draft);
  draft = MovedReturn();
  draft.y_ = 4096;
  drafts.push_back(draft);
  draft = MovedReturn();
  draft.map_id_ = 0xC0;
  drafts.push_back(draft);
  draft = MovedReturn();
  draft.is_hole_ = true;
  drafts.push_back(draft);
  for (size_t i = 0; i < drafts.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_FALSE(editor_->ApplyExitEdit(&value, drafts[i]).ok());
    EXPECT_EQ(ReturnRecordState(value), before);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  }
  auto foreign = value;
  EXPECT_EQ(editor_->ApplyExitEdit(&foreign, MovedReturn()).code(),
            absl::StatusCode::kNotFound);
  Maps().erase(Maps().begin() + 0xB0, Maps().end());
  EXPECT_FALSE(editor_->ApplyExitEdit(&value, MovedReturn()).ok());
  EXPECT_EQ(ReturnRecordState(value), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       HigherEntranceMatchBlocksEditUntilThatRowIsDeleted) {
  auto& value = Entrances()[kEntranceRow];
  const auto before = EntranceRecordState(value);
  auto& higher = Entrances()[kEntranceRow + 1];
  higher = MovedEntrance();
  higher.UpdateMapProperties(higher.map_id_);
  EXPECT_EQ(editor_->ApplyEntranceEdit(&value, MovedEntrance()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(EntranceRecordState(value), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  higher.deleted = true;
  const auto higher_before = EntranceRecordState(higher);
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&value, MovedEntrance()).ok());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(EntranceRecordState(value), before);
  EXPECT_EQ(EntranceRecordState(higher), higher_before);
}

TEST_F(OverworldRecordEditLifecycleTest,
       HigherReturnRoomMatchBlocksLowerRowButAllowsExplicitWinningRow) {
  auto& lower = Returns()[kReturnRow];
  auto& higher = Returns()[kReturnRow + 1];
  const auto lower_before = ReturnRecordState(lower);
  higher.room_id_ = 0x83;
  const auto higher_before = ReturnRecordState(higher);
  EXPECT_EQ(editor_->ApplyExitEdit(&lower, MovedReturn()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReturnRecordState(lower), lower_before);
  EXPECT_EQ(ReturnRecordState(higher), higher_before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(editor_->ApplyExitEdit(&higher, MovedReturn()).ok());
  EXPECT_EQ(higher.map_id_, 0xB0);
  EXPECT_EQ(higher.room_id_, 0x83);
  EXPECT_EQ(ReturnRecordState(lower), lower_before);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(higher), higher_before);
}

TEST_F(OverworldRecordEditLifecycleTest,
       DeletedHigherReturnRowStillShadowsNativeRoomDispatch) {
  auto& value = Returns()[kReturnRow];
  const auto before = ReturnRecordState(value);
  auto& higher = Returns()[kReturnRow + 1];
  higher.room_id_ = 0x83;
  higher.deleted_ = true;
  const auto higher_before = ReturnRecordState(higher);
  EXPECT_EQ(editor_->ApplyExitEdit(&value, MovedReturn()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReturnRecordState(value), before);
  EXPECT_EQ(ReturnRecordState(higher), higher_before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       AuthoredReturnDeletionRetiresDispatchAndSurvivesFreshRomReload) {
  auto& lower = Returns()[kReturnRow];
  auto& higher = Returns()[kReturnRow + 1];
  lower.room_id_ = higher.room_id_ = 0x83;
  const auto lower_before = ReturnRecordState(lower);
  const auto before = ReturnRecordState(higher);
  EXPECT_EQ(editor_->ApplyExitEdit(&lower, MovedReturn()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);

  auto draft = higher;
  draft.deleted_ = true;
  ASSERT_TRUE(editor_->ApplyExitEdit(&higher, draft).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_TRUE(higher.deleted_);
  EXPECT_EQ(higher.room_id_, 0xFFFF);
  EXPECT_EQ(higher.x_player_, 0xFFFF);
  EXPECT_EQ(higher.y_player_, 0xFFFF);
  EXPECT_EQ(ReturnRecordState(lower), lower_before);
  const auto after = ReturnRecordState(higher);

  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->ApplyExitEdit(&higher, higher).ok());
  EXPECT_FALSE(rom_.dirty());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(ReturnRecordState(higher), before);
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(ReturnRecordState(higher), after);
  EXPECT_EQ(editor_->Redo().code(), absl::StatusCode::kFailedPrecondition);

  ASSERT_TRUE(zelda3::SaveExits(&rom_, Returns()).ok());
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  const auto reloaded = zelda3::LoadExits(&reopened);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  ASSERT_EQ(reloaded->size(), zelda3::kNumOverworldExits);
  const auto& retired = reloaded->at(kReturnRow + 1);
  EXPECT_TRUE(retired.deleted_);
  EXPECT_EQ(retired.room_id_, 0xFFFF);
  EXPECT_EQ(retired.x_player_, 0xFFFF);
  EXPECT_EQ(retired.y_player_, 0xFFFF);
  EXPECT_EQ(retired.map_id_, higher.map_id_);
  EXPECT_EQ(retired.x_camera_, higher.x_camera_);
  EXPECT_EQ(retired.y_camera_, higher.y_camera_);
  EXPECT_EQ(retired.x_scroll_, higher.x_scroll_);
  EXPECT_EQ(retired.y_scroll_, higher.y_scroll_);

  // Native room dispatch scans from the highest row. The serialized retired
  // row must no longer win for room83, even before another edit is applied.
  int winning_row = -1;
  for (size_t i = 0; i < reloaded->size(); ++i) {
    if (reloaded->at(i).room_id_ == 0x83) {
      winning_row = static_cast<int>(i);
    }
  }
  EXPECT_EQ(winning_row, static_cast<int>(kReturnRow));
  Returns() = *reloaded;
  ASSERT_TRUE(
      editor_->ApplyExitEdit(&Returns()[kReturnRow], MovedReturn()).ok());
  EXPECT_EQ(Returns()[kReturnRow].room_id_, 0x83);
  EXPECT_EQ(Returns()[kReturnRow].map_id_, 0xB0);
  EXPECT_EQ(Returns()[kReturnRow + 1].room_id_, 0xFFFF);
}

TEST_F(OverworldRecordEditLifecycleTest,
       MovedEntranceAndReturnSurviveFreshRomRecordReload) {
  ASSERT_TRUE(
      editor_->ApplyEntranceEdit(&Entrances()[kEntranceRow], MovedEntrance())
          .ok());
  ASSERT_TRUE(
      editor_->ApplyExitEdit(&Returns()[kReturnRow], MovedReturn()).ok());
  const auto entrance = Entrances()[kEntranceRow];
  const auto returning = Returns()[kReturnRow];
  const auto entrance_neighbor = Entrances()[kEntranceRow + 1];
  const auto return_neighbor = Returns()[kReturnRow + 1];
  // Exercise the real record serializers and fresh ROM readers. Normal editor
  // Save, disk persistence and runtime route admission have separate fixtures.
  ASSERT_TRUE(zelda3::SaveEntrances(&rom_, Entrances(), true).ok());
  ASSERT_TRUE(zelda3::SaveExits(&rom_, Returns()).ok());
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  const auto entrances = zelda3::LoadEntrances(&reopened);
  const auto returns = zelda3::LoadExits(&reopened);
  ASSERT_TRUE(entrances.ok()) << entrances.status();
  ASSERT_TRUE(returns.ok()) << returns.status();
  ASSERT_EQ(entrances->size(), 256);
  ASSERT_EQ(returns->size(), zelda3::kNumOverworldExits);
  const auto& loaded_entrance = entrances->at(kEntranceRow);
  EXPECT_EQ(loaded_entrance.map_id_, entrance.map_id_);
  EXPECT_EQ(loaded_entrance.map_pos_, entrance.map_pos_);
  EXPECT_EQ(loaded_entrance.entrance_id_, entrance.entrance_id_);
  EXPECT_EQ(loaded_entrance.x_, entrance.x_);
  EXPECT_EQ(loaded_entrance.y_, entrance.y_);
  auto loaded_return = returns->at(kReturnRow);
  // These are editor-only fields, not serialized by the native return table.
  loaded_return.entity_id_ = returning.entity_id_;
  EXPECT_EQ(ReturnRecordState(loaded_return), ReturnRecordState(returning));
  EXPECT_EQ(entrances->at(kEntranceRow + 1).map_pos_,
            entrance_neighbor.map_pos_);
  EXPECT_EQ(entrances->at(kEntranceRow + 1).map_id_, entrance_neighbor.map_id_);
  EXPECT_EQ(returns->at(kReturnRow + 1).room_id_, return_neighbor.room_id_);
  EXPECT_EQ(returns->at(kReturnRow + 1).x_player_, return_neighbor.x_player_);
}

TEST_F(OverworldRecordEditLifecycleTest,
       UnifiedLayoutSupportsToolsItemMutationsAutomationAndCrossWorldUndoRedo) {
  OverworldEditorStateTestPeer::InitEditorPaintingForTest(*editor_);
  EXPECT_EQ(editor_->canvas_layout_mode(),
            OverworldCanvasLayoutMode::kSingleWorld);
  editor_->SetEditingMode(EditingMode::DRAW_TILE);
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::DRAW_TILE);

  // Switching to Unified preserves the active tool mode.
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);
  EXPECT_TRUE(editor_->IsUnifiedCanvas());
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::DRAW_TILE);

  editor_->ToggleBrushTool();
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::MOUSE);
  editor_->ToggleBrushTool();
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::DRAW_TILE);
  editor_->ActivateFillTool();
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::FILL_TILE);

  // Gutter (tile 256, 3 -> px 4096, 48) and empty SE quadrant (300, 300)
  // write nothing and leave rom_.dirty() false.
  EXPECT_FALSE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 256, 3, 7));
  EXPECT_FALSE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 300, 300, 7));
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 256, 3),
            -1);
  EXPECT_FALSE(rom_.dirty());

  // Paint on LW $00 (2,3), DW $40 (2, 258+4), and SW $80 (258+5, 6) in Unified.
  // Never write Fortress maps ($4B, $4C, $53, $54, $9C).
  ASSERT_TRUE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 2, 3, 7));
  ASSERT_TRUE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 2, 262, 9));
  ASSERT_TRUE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 263, 6, 11));
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 3), 7);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 262),
            9);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 263, 6),
            11);

  // Also test Item duplicate, nudge, and delete in Unified on DW $40.
  editor_->SetEditingMode(EditingMode::MOUSE);
  zelda3::OverworldItem seed_item(0x01, 0x40, 64, 64, false);
  editor_->overworld().mutable_all_items()->push_back(seed_item);
  ASSERT_TRUE(editor_->SelectItemByIdentity(seed_item));
  ASSERT_TRUE(editor_->DuplicateSelectedItem(16, 0));
  ASSERT_TRUE(editor_->NudgeSelectedItem(0, 16));
  EXPECT_EQ(editor_->overworld().all_items().size(), 2u);
  ASSERT_TRUE(editor_->DeleteSelectedItem());
  EXPECT_EQ(editor_->overworld().all_items().size(), 1u);

  // Scroll/switch world away from DW/SW before Undo/Redo: each undo entry
  // carries its own target map/world and restores cleanly in Unified.
  editor_->SwitchToWorld(0);
  EXPECT_EQ(editor_->current_world_id(), 0);

  // Undo item delete -> nudge -> duplicate (3 steps).
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(editor_->overworld().all_items().size(), 2u);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(editor_->overworld().all_items().size(), 1u);

  // Undo SW $80 -> DW $40 -> LW $00 tile writes (3 steps).
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 263, 6),
            0);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 262),
            9);

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 262),
            0);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 3), 7);

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 3), 0);

  // Redo all 3 cross-world tile writes in Unified.
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 3), 7);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 262),
            9);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 263, 6),
            11);

  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_FALSE(editor_->IsUnifiedCanvas());
}

TEST_F(OverworldRecordEditLifecycleTest,
       UnifiedGutterPlaceAndPasteReportNoMapUnderCursorToast) {
  {
    ToastManager toasts;
    EditorDependencies deps;
    deps.toast_manager = &toasts;
    OverworldEditor editor(&rom_, deps);
    OverworldEditorStateTestPeer::InitEditorPaintingForTest(editor);
    editor.SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);

    const auto status = OverworldEditorStateTestPeer::PlaceBrushAt(
        editor, TileBrush{1, 1, {3}}, 256, 0);
    EXPECT_TRUE(status.ok()) << status;
    EXPECT_FALSE(rom_.dirty());
    ASSERT_EQ(toasts.pending_count(), 1u);
    const Toast* toast = toasts.GetPendingToast(0);
    ASSERT_NE(toast, nullptr);
    EXPECT_EQ(toast->message, "No map under cursor");
    EXPECT_EQ(toast->type, ToastType::kInfo);
  }

  {
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800, 600);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    ToastManager paste_toasts;
    SharedClipboard clipboard;
    clipboard.overworld_width = 1;
    clipboard.overworld_height = 1;
    clipboard.overworld_tile16_ids = {3};
    clipboard.has_overworld_tile16 = true;
    EditorDependencies deps;
    deps.toast_manager = &paste_toasts;
    deps.shared_clipboard = &clipboard;
    OverworldEditor editor(&rom_, deps);
    OverworldEditorStateTestPeer::InitEditorPaintingForTest(editor);
    editor.SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);

    auto& canvas = editor.ow_map_canvas();
    canvas.SetCanvasSize(
        OverworldCanvasLayout(OverworldCanvasLayoutMode::kUnified)
            .CanvasSize());
    canvas.set_global_scale(1.0f);
    canvas.set_scrolling(ImVec2(-4160.0f, -4160.0f));

    auto run_frame = [&](ImVec2 mouse) {
      io.AddMousePosEvent(mouse.x, mouse.y);
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(300, 300), ImGuiCond_Always);
      ImGui::Begin("UnifiedPasteHost", nullptr,
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
      canvas.DrawBackground(ImVec2(256, 256));
      ImGui::End();
      ImGui::Render();
    };
    const ImVec2 gutter_mouse(100.0f, 100.0f);
    run_frame(gutter_mouse);
    run_frame(gutter_mouse);
    ASSERT_TRUE(canvas.IsMouseHovering());

    const auto status = editor.Paste();
    EXPECT_TRUE(status.ok()) << status;
    EXPECT_FALSE(rom_.dirty());
    ASSERT_EQ(paste_toasts.pending_count(), 1u);
    const Toast* toast = paste_toasts.GetPendingToast(0);
    ASSERT_NE(toast, nullptr);
    EXPECT_EQ(toast->message, "No map under cursor");
    EXPECT_EQ(toast->type, ToastType::kInfo);

    ImGui::DestroyContext(context);
  }
}

TEST_F(OverworldRecordEditLifecycleTest,
       ZSCustomTogglesAndVanillaGroupSlotEditInvalidateCacheAndUndoRedo) {
  editor_->Initialize();
  zelda3::GameData game_data;
  game_data.gfx_groups_loaded = true;
  game_data.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 0);
  game_data.sheet_store.MarkAllSheetsChanged();
  game_data.room_blockset_ids[0x05] = {0x3A, 0x3B, 0x3C, 0x3D};
  OverworldEditorStateTestPeer::AttachGameData(*editor_, &game_data);

  // Check ZSCustom toggles write the v3 flag bytes, invalidate the Area Graphics
  // cache, and round-trip cleanly through Undo/Redo.
  EXPECT_EQ(rom_[zelda3::OverworldCustomTileGFXGroupEnabled], 0);
  OverworldEditorStateTestPeer::SeedGraphicsCache(*editor_, 0);
  ASSERT_TRUE(editor_->SetZSCustomTileGfxGroupsEnabled(true).ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomTileGFXGroupEnabled], 1);
  EXPECT_FALSE(OverworldEditorStateTestPeer::HasGraphicsCache(*editor_, 0));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomTileGFXGroupEnabled], 0);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomTileGFXGroupEnabled], 1);
  ASSERT_TRUE(editor_->Undo().ok());

  EXPECT_EQ(rom_[zelda3::OverworldCustomMainPaletteEnabled], 0);
  OverworldEditorStateTestPeer::SeedGraphicsCache(*editor_, 0);
  ASSERT_TRUE(editor_->SetZSCustomMainPaletteEnabled(true).ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomMainPaletteEnabled], 1);
  EXPECT_FALSE(OverworldEditorStateTestPeer::HasGraphicsCache(*editor_, 0));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomMainPaletteEnabled], 0);

  // ForceRefreshGraphics must erase stale entries in current_graphics_set_.
  OverworldEditorStateTestPeer::SeedGraphicsCache(*editor_, 0);
  OverworldEditorStateTestPeer::ForceRefresh(*editor_, 0);
  EXPECT_FALSE(OverworldEditorStateTestPeer::HasGraphicsCache(*editor_, 0));

  // Shared vanilla/group slot edit rejects 2bpp sheets, invalidates cache, and
  // supports Undo/Redo.
  EXPECT_FALSE(
      editor_->EditVanillaAreaGfxGroupSlot(0x05, 1, /*2bpp=*/113).ok());
  OverworldEditorStateTestPeer::SeedGraphicsCache(*editor_, 0);
  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->EditVanillaAreaGfxGroupSlot(0x05, 1, 0x42).ok());
  EXPECT_EQ(game_data.room_blockset_ids[0x05][1], 0x42);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_FALSE(OverworldEditorStateTestPeer::HasGraphicsCache(*editor_, 0));

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(game_data.room_blockset_ids[0x05][1], 0x3B);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(game_data.room_blockset_ids[0x05][1], 0x42);
}

TEST(OverworldEditorStateTest,
     TailSpecialMapsCountedInUsageSnapshotAndDuplicatesDetected) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGui::GetIO().DisplaySize = ImVec2(800, 600);

  Rom rom;
  std::vector<uint8_t> rom_data(0x200000, 0);
  ASSERT_TRUE(rom.LoadFromData(rom_data).ok());

  OverworldEditor editor(&rom);
  auto& world = OverworldEditorStateTestPeer::World(editor);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(world, 192);
  world.set_has_tail_map_expansion(true);
  OverworldEditorStateTestPeer::InitEditorPaintingForTest(editor);

  // Assign distinct parents for tail map 0xA5 and configure non-empty
  // rendered graphics + palette so duplicate Tile16 detection runs.
  auto* map_a5 = world.mutable_overworld_map(0xA5);
  ASSERT_NE(map_a5, nullptr);
  map_a5->SetParent(0xA5);
  auto* gfx = map_a5->mutable_current_graphics();
  gfx->assign(128 * 32, 0);
  // Tile8 #0 gets index 0, Tile8 #1 gets index 1, Tile8 #2 gets index 2.
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      (*gfx)[y * 128 + 8 + x] = 1;
      (*gfx)[y * 128 + 16 + x] = 2;
    }
  }
  auto* pal = map_a5->mutable_current_palette();
  *pal = gfx::SnesPalette({
      gfx::SnesColor(0x0000),
      gfx::SnesColor(0x001F),
      gfx::SnesColor(0x03E0),
      gfx::SnesColor(0x7C00),
  });
  pal->AddColor(gfx::SnesColor(0x7FFF));
  while (pal->size() < 16) {
    pal->AddColor(gfx::SnesColor(0x1234));
  }

  // Define 8 Tile16 slots: 1 & 2 are visually identical non-blank duplicates
  // (using non-zero Tile8 #1 so untouched all-zero slots stay excluded), 3 is
  // unique and placed on tail map 0xA5, and 0 & 4..7 are blank slots.
  auto* tiles16 = world.mutable_tiles16();
  tiles16->assign(8, gfx::Tile16{});
  const gfx::TileInfo t8_1(1, false, false, false, 0);
  const gfx::TileInfo t8_2(2, false, false, false, 0);
  (*tiles16)[1] = gfx::Tile16(t8_1, t8_1, t8_1, t8_1);
  (*tiles16)[2] = gfx::Tile16(t8_1, t8_1, t8_1, t8_1);
  (*tiles16)[3] = gfx::Tile16(t8_2, t8_2, t8_2, t8_2);

  editor.SelectMapForEditing(0xA5, /*respect_pin=*/false);
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMap(editor), 0xA5);

  // Place Tile16 #3 exclusively inside tail map 0xA5 (world 2, local 0x25 ->
  // x0=160, y0=128). Note tile #0 fills map tiles 0..191 by default, so #0 is
  // used globally.
  auto* map_tiles = world.mutable_map_tiles();
  map_tiles->special_world[161][129] = 3;

  editor.MarkTile16UsageDirty();
  const auto& snapshot = editor.tile16_usage_snapshot();
  ASSERT_TRUE(snapshot.ready());
  EXPECT_EQ(snapshot.current_map_id, 0xA5);
  EXPECT_EQ(snapshot.map_counts[3], 1);
  EXPECT_EQ(snapshot.current_map_counts[3], 1);
  EXPECT_EQ(snapshot.current_world_counts[3], 1);
  EXPECT_EQ(snapshot.duplicate_hit[1], 1);
  EXPECT_EQ(snapshot.duplicate_hit[2], 1);
  EXPECT_EQ(snapshot.duplicate_hit[3], 0);
  EXPECT_EQ(snapshot.duplicate_group_sizes[1], 2);

  const auto maps_using_3 = editor.Tile16MapsUsing(3);
  ASSERT_EQ(maps_using_3.size(), 1u);
  EXPECT_EQ(maps_using_3[0].first, 0xA5);
  EXPECT_EQ(maps_using_3[0].second, 1);

  // Starting from tile #0, SelectNextUnusedTile16 jumps to unused #1 (not #3
  // which is placed only on tail map 0xA5!).
  editor.RequestTile16Selection(2);
  ASSERT_TRUE(editor.SelectNextUnusedTile16().ok());
  EXPECT_EQ(editor.current_tile16_id(), 4);

  ImGui::DestroyContext(context);
}

TEST_F(OverworldRecordEditLifecycleTest,
       SplitViewModeTransitionsPreserveScaleAndActiveSelection) {
  EXPECT_EQ(editor_->canvas_layout_mode(),
            OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_FALSE(editor_->IsSplitView());

  editor_->split_pane_canvas(OverworldSplitPane::kLeft).set_global_scale(1.0f);
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  ASSERT_TRUE(editor_->IsSplitView());
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_EQ(&editor_->ActiveOverworldCanvas(),
            &editor_->split_pane_canvas(OverworldSplitPane::kLeft));

  // Switch active pane to Right (Special World) and park independent zoom.
  editor_->ActivateSplitPane(OverworldSplitPane::kRight);
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kRight);
  EXPECT_EQ(editor_->current_world_id(), 2);
  EXPECT_EQ(editor_->current_map_id(), 0x80);
  EXPECT_EQ(&editor_->ActiveOverworldCanvas(),
            &editor_->split_pane_canvas(OverworldSplitPane::kRight));

  // Switching Split -> Unified -> Split retains existing split configuration.
  editor_->split_pane_canvas(OverworldSplitPane::kRight).set_global_scale(1.5f);
  editor_->SyncSplitZoomFromPane(OverworldSplitPane::kRight);
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);
  EXPECT_TRUE(editor_->IsUnifiedCanvas());
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  ASSERT_TRUE(editor_->IsSplitView());
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kRight);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);

  // Returning to Single World rebinds active canvas & preserves active pane's world/map.
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_FALSE(editor_->IsSplitView());
  EXPECT_EQ(editor_->current_world_id(), 2);
  EXPECT_EQ(editor_->current_map_id(), 0x80);
}

TEST_F(OverworldRecordEditLifecycleTest,
       SplitViewWorldRoutingPresetsAndLinkedZoomWorkEndToEnd) {
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  ASSERT_TRUE(editor_->IsSplitView());

  // Independent zoom by default.
  editor_->SetSplitLinkZoom(false);
  editor_->split_pane_canvas(OverworldSplitPane::kLeft).set_global_scale(1.5f);
  editor_->SyncSplitZoomFromPane(OverworldSplitPane::kLeft);
  EXPECT_FLOAT_EQ(
      editor_->split_pane_canvas(OverworldSplitPane::kRight).global_scale(),
      1.0f);

  // Enabling Link Zoom mirrors active pane's scale and future changes.
  editor_->ActivateSplitPane(OverworldSplitPane::kLeft);
  editor_->SetSplitLinkZoom(true);
  EXPECT_FLOAT_EQ(
      editor_->split_pane_canvas(OverworldSplitPane::kRight).global_scale(),
      1.5f);
  editor_->split_pane_canvas(OverworldSplitPane::kRight).set_global_scale(2.0f);
  editor_->SyncSplitZoomFromPane(OverworldSplitPane::kRight);
  EXPECT_FLOAT_EQ(
      editor_->split_pane_canvas(OverworldSplitPane::kLeft).global_scale(),
      2.0f);

  // Presets configure LW | SW and DW | SW cleanly.
  editor_->ApplySplitPresetDarkSpecial();
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 1);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_TRUE(editor_->split_view().IsDarkSpecialPreset());

  editor_->ApplySplitPresetLightSpecial();
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_TRUE(editor_->split_view().IsLightSpecialPreset());

  // JumpToMap & SwitchToWorld target an already-visible world's pane without
  // overwriting the other pane, or retarget the active pane for the 3rd world.
  editor_->SelectSplitPaneMap(OverworldSplitPane::kLeft, 0x35);
  editor_->SelectSplitPaneMap(OverworldSplitPane::kRight, 0x81);
  editor_->JumpToMap(0x85);
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kRight);
  EXPECT_EQ(editor_->current_map_id(), 0x85);
  EXPECT_EQ(editor_->split_view().PaneMap(OverworldSplitPane::kLeft), 0x35);

  editor_->SwitchToWorld(0);
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(editor_->current_map_id(), 0x35);

  editor_->SwitchToWorld(1);
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 1);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);
}

TEST_F(OverworldRecordEditLifecycleTest,
       UnifiedVisibilityChangeRefitsOrRecentersUnifiedCanvas) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(900, 700);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  OverworldEditorStateTestPeer::InitCanvasNavigationForTest(*editor_);
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);
  ASSERT_TRUE(editor_->IsUnifiedCanvas());

  auto pump_canvas = [&](int frames) {
    auto* nav = editor_->ActiveCanvasNav();
    ASSERT_NE(nav, nullptr);
    const auto layout = editor_->GetCanvasLayout();
    for (int i = 0; i < frames; ++i) {
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(900, 700), ImGuiCond_Always);
      ImGui::Begin("UnifiedVisHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
      nav->BeginCanvasViewport();
      ImGui::BeginChild("UnifiedVisChild", ImGui::GetContentRegionAvail(),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_AlwaysVerticalScrollbar |
                            ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                            ImGuiWindowFlags_NoScrollWithMouse);
      editor_->ow_map_canvas().set_scrolling(ImVec2(0, 0));
      auto rt = gui::BeginCanvas(editor_->ow_map_canvas(),
                                 gui::CanvasFrameOptions{
                                     .canvas_size = layout.CanvasSize(),
                                     .draw_context_menu = false,
                                     .draw_grid = false,
                                     .draw_overlay = false,
                                     .render_popups = false,
                                     .use_child_window = false,
                                 });
      nav->EndCanvasViewport(rt.hovered);
      gui::EndCanvas(editor_->ow_map_canvas(), rt, gui::CanvasFrameOptions{});
      ImGui::EndChild();
      ImGui::End();
      ImGui::Render();
    }
  };

  // Entering Unified preserves exact 100% (1:1 true map size) and never
  // auto-zooms out until the user explicitly invokes ZoomToFit().
  pump_canvas(3);
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);

  editor_->ZoomToFit();
  pump_canvas(2);
  const float scale_three_worlds = editor_->ow_map_canvas().global_scale();
  EXPECT_LT(scale_three_worlds, kOverworldMinZoom);

  // Hiding Dark World at overview scale shrinks vertical extent (8224 -> 4096)
  // while width stays 8224, so overview fit stays valid; hiding Special World
  // too shrinks to 1 world (4096x4096) and automatically refits larger.
  editor_->SetUnifiedWorldVisibility(
      OverworldWorldVisibility::FromMask(OverworldWorldVisibility::kLightBit));
  pump_canvas(2);
  const float scale_one_world = editor_->ow_map_canvas().global_scale();
  EXPECT_GT(scale_one_world, scale_three_worlds);

  // At 1.0x zoomed onto Special World $80 in (LW + SW), hiding LW shifts
  // Special World's block origin from x=4128 to x=0 and recenters onto $80
  // instead of stranding the viewport at x >= 4128.
  editor_->SetUnifiedWorldVisibility(OverworldWorldVisibility::FromMask(
      OverworldWorldVisibility::kLightBit |
      OverworldWorldVisibility::kSpecialBit));
  editor_->SelectMapForEditing(0x80, /*respect_pin=*/false);
  editor_->ow_map_canvas().set_global_scale(1.0f);
  editor_->CenterOverworldView();
  pump_canvas(2);
  auto find_child_win = []() -> ImGuiWindow* {
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
      if (std::string(w->Name).find("UnifiedVisChild") != std::string::npos) {
        return w;
      }
    }
    return nullptr;
  };
  ImGuiWindow* two_world_win = find_child_win();
  ASSERT_NE(two_world_win, nullptr);
  EXPECT_GT(two_world_win->Scroll.x, 3000.0f);
  EXPECT_EQ(editor_->current_map_id(), 0x80);

  editor_->SetUnifiedWorldVisibility(OverworldWorldVisibility::FromMask(
      OverworldWorldVisibility::kSpecialBit));
  pump_canvas(3);
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);
  EXPECT_EQ(editor_->current_map_id(), 0x80);
  ImGuiWindow* child_win = find_child_win();
  ASSERT_NE(child_win, nullptr);
  EXPECT_LT(child_win->Scroll.x, 512.0f);

  editor_->SetUnifiedWorldVisibility(OverworldWorldVisibility::All());
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSingleWorld);
  ImGui::DestroyContext(context);
}

}  // namespace
}  // namespace yaze::editor
