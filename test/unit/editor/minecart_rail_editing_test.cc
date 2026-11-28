#include "app/editor/dungeon/ui/minecart/minecart_node_tool.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/minecart_edit_ops.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor {

class DungeonEditorV2MinecartRailEditingTestPeer {
 public:
  static zelda3::Room& Bind(DungeonEditorV2& editor,
                            MinecartTrackEditorPanel& panel, Rom& rom,
                            int room_id) {
    editor.minecart_track_editor_panel_ = &panel;
    panel.SetRooms(&editor.rooms_);
    auto& room = editor.rooms_[room_id];
    room = zelda3::Room(room_id, &rom);
    room.LoadObjects();
    room.LoadSprites();
    room.SetLoaded(true);
    return room;
  }
  static void Detach(DungeonEditorV2& editor) {
    editor.minecart_track_editor_panel_ = nullptr;
  }
  static absl::Status PlaceNode(DungeonEditorV2& editor, int room_id, int x,
                                int y, const MinecartNodeBrush& brush) {
    return editor.PlaceMinecartNode(room_id, x, y, brush);
  }
  static absl::Status ApplyRailStroke(DungeonEditorV2& editor, int room_id,
                                      const zelda3::RailStrokePlan& plan) {
    return editor.ApplyMinecartRailStroke(room_id, plan);
  }
  static absl::Status ApplySwitchChannel(DungeonEditorV2& editor, int room_id,
                                         size_t sprite_index, int new_ch) {
    return editor.ApplyMinecartSwitchChannel(room_id, sprite_index, new_ch);
  }
  static size_t UndoCount(const DungeonEditorV2& editor) {
    return editor.undo_manager_.UndoStackSize();
  }
};

namespace {

class MinecartRailEditingTest : public ::testing::Test {
 protected:
  void SetUp() override {
    imgui_ = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());

    // Initialize valid unshared sprite stream for room 0x99.
    constexpr int spr_table = 0x048000;
    constexpr int spr_empty = 0x049000;
    constexpr int spr_target = 0x049100;
    constexpr int spr_next = 0x049300;
    ASSERT_TRUE(rom_.WriteWord(zelda3::kRoomsSpritePointer,
                               PcToSnes(spr_table) & 0xFFFF)
                    .ok());
    for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
      ASSERT_TRUE(
          rom_.WriteWord(spr_table + id * 2, PcToSnes(spr_empty) & 0xFFFF)
              .ok());
    }
    ASSERT_TRUE(
        rom_.WriteWord(spr_table + 0x99 * 2, PcToSnes(spr_target) & 0xFFFF)
            .ok());
    ASSERT_TRUE(
        rom_.WriteWord(spr_table + 0x9A * 2, PcToSnes(spr_next) & 0xFFFF).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_empty, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_empty + 1, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_target, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_target + 1, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_next, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(spr_next + 1, 0xFF).ok());

    // Initialize valid unshared object stream for room 0x99.
    constexpr int obj_table = 0x087000;
    constexpr int obj_empty = 0x088000;
    constexpr int obj_target = 0x088100;
    constexpr int obj_next = 0x088400;
    ASSERT_TRUE(
        rom_.WriteLong(zelda3::kRoomObjectPointer, PcToSnes(obj_table)).ok());
    for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
      ASSERT_TRUE(rom_.WriteLong(obj_table + id * 3, PcToSnes(obj_empty)).ok());
    }
    ASSERT_TRUE(
        rom_.WriteLong(obj_table + 0x99 * 3, PcToSnes(obj_target)).ok());
    ASSERT_TRUE(rom_.WriteLong(obj_table + 0x9A * 3, PcToSnes(obj_next)).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_empty, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_empty + 1, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_empty + 2, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_empty + 3, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_target, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_target + 1, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_target + 2, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_target + 3, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_next, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_next + 1, 0x00).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_next + 2, 0xFF).ok());
    ASSERT_TRUE(rom_.WriteByte(obj_next + 3, 0xFF).ok());

    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    root_ = std::filesystem::temp_directory_path() /
            absl::StrFormat("yaze_rail_edit_test_%lld",
                            static_cast<long long>(stamp));
    source_ = root_ / "Sprites/Objects/data/minecart_tracks.asm";
    std::filesystem::create_directories(source_.parent_path());
    {
      std::ofstream sf(source_, std::ios::binary | std::ios::trunc);
      // Track 10 active in 0x89; track 19 active in 0x99 (home).
      sf << ".TrackStartingRooms\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0089, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0099\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << ".TrackStartingRoomsEnd\n.TrackStartingX\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $1270, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $1320\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << ".TrackStartingXEnd\n.TrackStartingY\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $1110, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $1380\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << "  dw $0000, $0000, $0000, $0000\n";
      sf << ".TrackStartingYEnd\n";
    }
    original_source_ = ReadSource();
    project_.filepath = (root_ / "project.yaze").string();
    project_.code_folder = root_.string();
    ASSERT_TRUE(project_.hack_manifest
                    .LoadFromString(R"json({
      "manifest_version":3,
      "minecart_tracks":{"source":{"format":"yaze-minecart-track-table",
      "version":1,"path":"Sprites/Objects/data/minecart_tracks.asm"}}
    })json")
                    .ok());
    ASSERT_TRUE(panel_.SetProject(&project_).ok());
    ASSERT_TRUE(panel_.ReloadTracks().ok());
    editor_ = std::make_unique<DungeonEditorV2>(&rom_);
    room_ = &DungeonEditorV2MinecartRailEditingTestPeer::Bind(*editor_, panel_,
                                                              rom_, 0x99);
  }

  void TearDown() override {
    if (editor_) {
      DungeonEditorV2MinecartRailEditingTestPeer::Detach(*editor_);
    }
    editor_.reset();
    ImGui::DestroyContext(imgui_);
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  std::string ReadSource() const {
    std::ifstream stream(source_);
    return std::string(std::istreambuf_iterator<char>(stream), {});
  }

  ImGuiContext* imgui_ = nullptr;
  Rom rom_;
  project::YazeProject project_;
  MinecartTrackEditorPanel panel_;
  std::unique_ptr<DungeonEditorV2> editor_;
  zelda3::Room* room_ = nullptr;
  std::filesystem::path root_, source_;
  std::string original_source_;
};

TEST_F(MinecartRailEditingTest,
       AttachAndMoveReturnDockSingleUndoLeavesStartTableUntouched) {
  MinecartNodeBrush attach{MinecartNodeKind::kReturnDock, 10, 0xB9};
  ASSERT_TRUE(DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(
                  *editor_, 0x99, 42, 48, attach)
                  .ok());
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            1u);
  ASSERT_EQ(room_->GetSprites().size(), 1u);
  EXPECT_EQ(room_->GetSprites()[0].id(), 0xA3);
  EXPECT_EQ(room_->GetSprites()[0].subtype(), 10);
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 42);
  EXPECT_EQ(room_->GetSprites()[0].y() * 2, 48);
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 42], 0xB9);
  EXPECT_FALSE(panel_.HasPairedTrackDraft());
  EXPECT_EQ(ReadSource(), original_source_);

  MinecartNodeBrush move{MinecartNodeKind::kReturnDock, 10, 0xB9, 42, 48};
  ASSERT_TRUE(DungeonEditorV2MinecartRailEditingTestPeer::PlaceNode(
                  *editor_, 0x99, 44, 48, move)
                  .ok());
  EXPECT_EQ(DungeonEditorV2MinecartRailEditingTestPeer::UndoCount(*editor_),
            2u);
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 44);
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 42));
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 44], 0xB9);

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(room_->GetSprites()[0].x() * 2, 42);
  EXPECT_EQ(room_->custom_collision().tiles[48 * 64 + 42], 0xB9);
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 44));

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(room_->GetSprites().empty());
  EXPECT_FALSE(room_->custom_collision().HasOverride(48 * 64 + 42));
}

TEST_F(MinecartRailEditingTest,
       RailStrokeAndSwitchChannelMutationsUndoCleanly) {
  std::vector<std::pair<int, int>> path = {{10, 16}, {16, 16}, {16, 22}};
  auto plan = zelda3::PlanRailCenterlineStroke(*room_, path);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(DungeonEditorV2MinecartRailEditingTestPeer::ApplyRailStroke(
                  *editor_, 0x99, *plan)
                  .ok());
  EXPECT_FALSE(room_->GetTileObjects().empty());
  EXPECT_EQ(room_->custom_collision().tiles[16 * 64 + 16], 0xB4);  // TR corner

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(room_->GetTileObjects().empty());
  EXPECT_FALSE(room_->custom_collision().HasOverride(16 * 64 + 16));

  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(room_->custom_collision().tiles[16 * 64 + 16], 0xB4);

  // Switch channel single-Undo.
  room_->GetSprites().emplace_back(0xB0, 8, 8, 1, 0);
  ASSERT_TRUE(DungeonEditorV2MinecartRailEditingTestPeer::ApplySwitchChannel(
                  *editor_, 0x99, 0, 5)
                  .ok());
  EXPECT_EQ(room_->GetSprites()[0].subtype(), 5);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(room_->GetSprites()[0].subtype(), 1);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(room_->GetSprites()[0].subtype(), 5);
}

}  // namespace
}  // namespace yaze::editor
