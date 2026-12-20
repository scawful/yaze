#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_project_wall_kit_controls.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/registry/undo_manager.h"
#include "app/editor/shell/feedback/scene_proposal.h"
#include "app/editor/system/session/background_command_task.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "unit/zelda3/compiled_wall_profile_test_rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/palette_constants.h"

namespace yaze::editor {

struct DungeonWallKitStudioPanelTestPeer {
  static void OpenIntegrityPage(DungeonWallKitStudioPanel& panel) {
    panel.studio_page_ = DungeonWallKitStudioPanel::StudioPage::Integrity;
  }

  static const auto& ReAuditConstruction(DungeonWallKitStudioPanel& panel) {
    panel.RefreshRoomAudits();
    return panel.construction_findings_;
  }

  static void SetPlaced(DungeonWallKitStudioPanel& panel, int room_id,
                        std::set<int> rooms, const std::string& code_folder) {
    auto placed = std::make_shared<DungeonWallKitStudioPanel::PlacedPattern>();
    placed->room_id = room_id;
    placed->assigned_rooms = rooms;
    for (int id : rooms)
      placed->affected_rooms += absl::StrFormat(" $%03X", id);
    placed->project_code_folder = code_folder;
    panel.placed_ = std::move(placed);
  }
  static std::string DescribeSave(
      const DungeonWallKitStudioPanel& panel,
      const std::vector<core::SourceArtifactUpdate>& changes) {
    return panel.DescribeFrameSave(changes);
  }
  static absl::Status OpenPalette(DungeonWallKitStudioPanel& panel,
                                  const core::CustomGfxManifest& manifest,
                                  const std::string& key) {
    panel.custom_gfx_manifest_ = manifest;
    panel.bound_code_folder_ = manifest.code_root;
    return panel.BeginKitPaletteEdit(manifest.assets.front(), key);
  }
  static absl::Status PublishColor(DungeonWallKitStudioPanel& panel,
                                   uint16_t color) {
    panel.kit_palette_edit_->colors[3] = color;
    auto result = panel.SaveKitPaletteEdit();
    if (!result.ok())
      return result;
    return panel.WaitForBackgroundTask();
  }
  static uint16_t PaletteColor(const DungeonWallKitStudioPanel& panel) {
    return panel.kit_palette_edit_->colors[3];
  }
  static void SyncManifests(DungeonWallKitStudioPanel& panel,
                            bool force = false) {
    panel.SyncProjectManifests(force);
  }
  static void LoadManifest(DungeonWallKitStudioPanel& panel,
                           const std::filesystem::path& path) {
    panel.LoadManifestPath(path);
  }
  static void SetWordsPath(DungeonWallKitStudioPanel& panel,
                           const std::string& path) {
    std::fill(panel.words_path_buf_.begin(), panel.words_path_buf_.end(), '\0');
    const size_t n = std::min(path.size(), panel.words_path_buf_.size() - 1);
    std::memcpy(panel.words_path_buf_.data(), path.data(), n);
  }
  static absl::Status MutateWord(DungeonWallKitStudioPanel& panel,
                                 uint16_t class_id, size_t index,
                                 uint16_t word) {
    return panel.words_file_.SetWord(class_id, index, word);
  }
  static void ConfigureStage(DungeonWallKitStudioPanel& panel,
                             const std::string& kit_id,
                             const std::string& label, bool register_profile,
                             bool assign_current_room) {
    std::fill(panel.stage_new_id_buf_.begin(), panel.stage_new_id_buf_.end(),
              '\0');
    std::fill(panel.stage_label_buf_.begin(), panel.stage_label_buf_.end(),
              '\0');
    const size_t id_len =
        std::min(kit_id.size(), panel.stage_new_id_buf_.size() - 1);
    std::memcpy(panel.stage_new_id_buf_.data(), kit_id.data(), id_len);
    const size_t lbl_len =
        std::min(label.size(), panel.stage_label_buf_.size() - 1);
    std::memcpy(panel.stage_label_buf_.data(), label.data(), lbl_len);
    panel.stage_register_profile_ = register_profile;
    panel.stage_assign_current_room_ = assign_current_room;
  }
  static absl::Status AssignRoom(DungeonWallKitStudioPanel& panel, int room_id,
                                 std::string_view kit_id,
                                 std::string_view profile_name,
                                 std::string_view words_file_rel = "") {
    return panel.AssignKitOrProfileToRoom(room_id, kit_id, profile_name,
                                          words_file_rel);
  }
  static const zelda3::DungeonStyleManifest& Manifest(
      const DungeonWallKitStudioPanel& panel) {
    return panel.manifest_;
  }
  static void SetLiveWordOverride(DungeonWallKitStudioPanel& panel,
                                  uint32_t pc_addr, uint16_t word) {
    panel.live_pattern_word_overrides_[pc_addr] = word;
  }
  static void ApplyLiveOverrides(DungeonWallKitStudioPanel& panel,
                                 zelda3::Room& room) {
    panel.ApplyLiveTilePatternOverrides(room);
  }
  static bool LiveOverridesEmpty(const DungeonWallKitStudioPanel& panel) {
    return panel.live_pattern_word_overrides_.empty();
  }
  static void DrawPatternsAndStageTabs(DungeonWallKitStudioPanel& panel,
                                       zelda3::Room& room) {
    panel.pattern_target_ =
        DungeonWallKitStudioPanel::PatternStudioTarget::kWalls;
    panel.DrawPatternEditorTab(room);
    panel.pattern_target_ =
        DungeonWallKitStudioPanel::PatternStudioTarget::kDoors;
    panel.DrawDoorsPatternSubtab(room);
    panel.pattern_target_ =
        DungeonWallKitStudioPanel::PatternStudioTarget::kObjects;
    panel.DrawObjectsPatternSubtab(room);
    panel.DrawStageKitTab(room);
  }
  static void DrawKitPaletteTab(DungeonWallKitStudioPanel& panel,
                                zelda3::Room& room) {
    panel.DrawKitPaletteTab(room);
  }
  static void MutatePaletteWordAndPreview(DungeonWallKitStudioPanel& panel,
                                          zelda3::Room& room, size_t idx,
                                          uint16_t word) {
    ASSERT_TRUE(panel.kit_palette_doc_.has_value());
    panel.kit_palette_doc_->words[idx] = word;
    panel.kit_palette_dirty_ = true;
    panel.ApplyLiveKitPalettePreview(room);
  }
};

namespace {

namespace fs = std::filesystem;

void WriteTextFile(const fs::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
  ASSERT_TRUE(out.good()) << path;
}

std::string ReadTextFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

bool CanExecutePython3InChildShell() {
  static const bool kAvailable = []() {
    BackgroundCommandTask probe;
    return probe.Start("python3 -c \"import sys\"", "").ok() &&
           probe.Wait().ok();
  }();
  return kAvailable;
}

class DungeonWallKitStudioPanelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = test::UniqueTempPath("wall_kit_studio_panel");
    code_dir_ = root_ / "Core";
    fs::create_directories(code_dir_ / "Scripts" / "Generate");
    fs::create_directories(code_dir_ / "Dungeons" / "Data" / "wall_profiles");

    words_path_ = code_dir_ / "Dungeons" / "Data" / "wall_profiles" /
                  "stone_keep.words.json";
    WriteTextFile(
        words_path_,
        R"({"profile":"stone_keep","classes":{"100":["$1453","$1454"]}})");

    wall_profiles_path_ = code_dir_ / "Dungeons" / "Data" / "wall_profiles" /
                          "wall_profiles.json";
    WriteTextFile(wall_profiles_path_, R"({
  "profiles": [
    {"id": 1, "name": "stone_keep", "kit": "stone_keep", "words_file": "stone_keep.words.json"}
  ],
  "groups": [
    {"name": "north_bastion", "profile": "stone_keep", "rooms": ["0x0AE"]}
  ]
})");

    WriteTextFile(code_dir_ / "Scripts" / "Generate" / "gen_wall_profiles.py",
                  "import pathlib\n"
                  "pathlib.Path('rebuild_ran.txt').write_text('built')\n");

    WriteTextFile(
        code_dir_ / "Scripts" / "Generate" / "stage_wall_kit.py",
        "import pathlib, sys\n"
        "pathlib.Path('staged_ran.txt').write_text(' '.join(sys.argv[1:]))\n");

    project_.name = "WallKitTest";
    project_.filepath = (root_ / "WallKitTest.yaze").string();
    project_.code_folder = code_dir_.string();
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  fs::path root_;
  fs::path code_dir_;
  fs::path words_path_;
  fs::path wall_profiles_path_;
  project::YazeProject project_;
};

TEST_F(DungeonWallKitStudioPanelTest,
       DoorReportAuditionsAcceptsAndReopensSharedPattern) {
  Rom rom;
  std::vector<uint8_t> bytes(0x100000, 0);
  bytes[zelda3::kDoorGfxUp + 1] = 3;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const auto path = code_dir_ / "Dungeons" / "doors.asm";
  const auto source = "lorom\norg $009E52\ndw $C891,$8892,$1453\n";
  WriteTextFile(path, source);
  project_.dungeon_tile_patterns = path.string();
  DungeonRoomStore store(&rom);
  auto& room = store[1];
  room.GetDoors().push_back({.position = 1,
                             .type = zelda3::DoorType::NormalDoor,
                             .direction = zelda3::DoorDirection::North});
  UndoManager undo;
  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  panel.SetRom(&rom);
  panel.SetRooms(&store);
  panel.SetUndoManager(&undo);
  const auto options = panel.DoorColorOptions(1);
  ASSERT_EQ(options.size(), 1);
  ASSERT_TRUE(room.tile_pattern_word_overrides().empty());
  auto response =
      R"({"target":1,"title":"Match stone","door":0,"from":2,"to":4})";
  auto packet =
      BuildSceneProposal("dungeon.room.001", "test", response, options);
  ASSERT_FALSE(packet.empty()) << options;
  EXPECT_TRUE(BuildSceneProposal("dungeon.room.002", "test", response, options)
                  .empty());
  EXPECT_TRUE(BuildSceneProposal(
                  "dungeon.room.001", "test",
                  R"({"target":1,"title":"Invalid","door":0,"from":2,"to":8})",
                  options)
                  .empty());
  panel.OpenPlacedPattern(1, true, 0);
  const auto offer = nlohmann::json::parse(packet);
  auto stale = offer;
  stale["source"]["source_id"] = "wrong";
  EXPECT_FALSE(panel.StageDoorColor(stale).ok());
  ASSERT_TRUE(panel.StageDoorColor(offer).ok());
  EXPECT_EQ(room.tile_pattern_word_overrides().at(0x1e52), 0xd091);
  EXPECT_EQ(room.tile_pattern_word_overrides().at(0x1e54), 0x9092);
  EXPECT_EQ(room.tile_pattern_word_overrides().at(0x1e56), 0x1453);
  EXPECT_FALSE(panel.HasFrameChanges());
  EXPECT_TRUE(panel.FrameChanges()->empty());
  EXPECT_FALSE(undo.CanUndo());
  panel.CancelDoorColor();
  EXPECT_TRUE(room.tile_pattern_word_overrides().empty());
  ASSERT_TRUE(panel.StageDoorColor(offer).ok());
  auto status = panel.AcceptDoorColor();
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(undo.UndoStackSize(), 1);
  EXPECT_TRUE(panel.HasFrameChanges());
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_FALSE(panel.HasFrameChanges());
  ASSERT_TRUE(undo.Redo().ok());
  auto changes = panel.FrameChanges();
  ASSERT_TRUE(changes.ok()) << changes.status();
  ASSERT_EQ(changes->size(), 1);
  EXPECT_EQ(changes->front().before, source);
  ASSERT_TRUE(panel.PublishConfirmedFrameSave(*changes).ok());
  EXPECT_FALSE(panel.HasFrameChanges());
  panel.OnClose();
  auto saved = zelda3::LoadDungeonTilePatterns(path.string());
  ASSERT_TRUE(saved.ok()) << saved.status();
  EXPECT_EQ(saved->words.at(0x1e52), 0xd091);
  EXPECT_EQ(saved->words.at(0x1e54), 0x9092);
  EXPECT_EQ(saved->words.at(0x1e56), 0x1453);
  EXPECT_EQ(rom.vector(), bytes);
  EXPECT_NE(panel.DoorColorOptions(1), options);
}

TEST(DoorColorProposalTest, PreservesTerrainAndRejectsReservedOutput) {
  const std::vector<uint16_t> before = {0xffff, 0xfffe, 0xc123};
  EXPECT_EQ(RecolorDoorWords(before, 0, 4),
            (std::vector<uint16_t>{0xffff, 0xfffe, 0xd123}));
  EXPECT_TRUE(RecolorDoorWords({0xe3fe}, 0, 7).empty());
  EXPECT_TRUE(RecolorDoorWords(before, 0, 0).empty());
}

TEST_F(DungeonWallKitStudioPanelTest, PaletteRowReopensAndRefusesAStaleEditor) {
  if (!CanExecutePython3InChildShell())
    GTEST_SKIP() << "Requires Python";
  core::CustomGfxAsset asset;
  asset.id = asset.wall_kit_name = "castle";
  asset.yaze_pal = "castle.pal";
  asset.companion_pals["doors"] = "doors.pal";
  asset.editable_palette = true;
  asset.editable_palette_keys = std::vector<std::string>{"doors"};
  core::CustomGfxManifest manifest;
  manifest.code_root = code_dir_.string();
  manifest.assets.push_back(asset);
  WriteTextFile(code_dir_ / "doors.pal", std::string(32, 0));
  WriteTextFile(code_dir_ / "Scripts/Generate/sync_yaze_editable_art.py", R"py(
import pathlib, struct, sys
a = sys.argv
assert a[a.index('--import') + 1] == 'castle'
assert a[a.index('--palette-key') + 1] == 'doors'
def words(flag):
    return struct.pack('<16H', *(int(w, 16) for w in a[a.index(flag) + 1].split(',')))
p = pathlib.Path('doors.pal')
assert p.read_bytes() == words('--expected-palette-words'), 'stale palette'
p.write_bytes(words('--palette-words'))
)py");
  using Peer = DungeonWallKitStudioPanelTestPeer;
  DungeonWallKitStudioPanel current, stale, reopened;
  EXPECT_FALSE(Peer::OpenPalette(current, manifest, "primary").ok());
  ASSERT_TRUE(Peer::OpenPalette(current, manifest, "doors").ok());
  ASSERT_TRUE(Peer::OpenPalette(stale, manifest, "doors").ok());
  const auto published = Peer::PublishColor(current, 0x1234);
  ASSERT_TRUE(published.ok()) << published;
  EXPECT_FALSE(Peer::PublishColor(stale, 0x3333).ok());
  EXPECT_EQ(Peer::PaletteColor(stale), 0x3333);
  ASSERT_TRUE(Peer::OpenPalette(reopened, manifest, "doors").ok());
  EXPECT_EQ(Peer::PaletteColor(reopened), 0x1234);
}

TEST_F(DungeonWallKitStudioPanelTest,
       RebuildProfilesRetainsDirtyFlagAndSurfacesErrorOnSaveFailure) {
  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  DungeonWallKitStudioPanelTestPeer::SyncManifests(panel);

  ASSERT_TRUE(panel.words_file().loaded());
  ASSERT_FALSE(panel.words_file().dirty());

  // Mutate a pattern word in memory so saving is required before rebuilding.
  ASSERT_TRUE(
      DungeonWallKitStudioPanelTestPeer::MutateWord(panel, 0x100, 0, 0x2468)
          .ok());
  EXPECT_TRUE(panel.words_file().dirty());

  // First test empty words path: SaveWordsFile fails, dirty stays true,
  // gen_wall_profiles.py must NOT run.
  DungeonWallKitStudioPanelTestPeer::SetWordsPath(panel, "");
  EXPECT_FALSE(panel.RebuildProfiles().ok());
  EXPECT_TRUE(panel.words_file().dirty());
  EXPECT_TRUE(panel.pattern_status_is_error());
  EXPECT_FALSE(panel.pattern_status().empty());
  EXPECT_FALSE(panel.cli_task_active());
  EXPECT_FALSE(fs::exists(code_dir_ / "rebuild_ran.txt"));

  // Next test SaveToFile failure when the parent path is an existing regular
  // file: error must propagate, dirty must stay true, and disk must not be
  // rebuilt stale.
  const fs::path bad_path = words_path_ / "blocked.words.json";
  DungeonWallKitStudioPanelTestPeer::SetWordsPath(panel, bad_path.string());
  const auto bad_status = panel.RebuildProfiles();
  EXPECT_FALSE(bad_status.ok());
  EXPECT_TRUE(panel.words_file().dirty());
  EXPECT_TRUE(panel.pattern_status_is_error());
  EXPECT_NE(panel.pattern_status().find("Cannot rebuild profiles"),
            std::string::npos);
  EXPECT_FALSE(panel.cli_task_active());
  EXPECT_FALSE(fs::exists(code_dir_ / "rebuild_ran.txt"));

  // Restoring a valid path allows save + rebuild to succeed cleanly.
  DungeonWallKitStudioPanelTestPeer::SetWordsPath(panel, words_path_.string());
  if (!CanExecutePython3InChildShell()) {
    GTEST_SKIP() << "Working python3 executable unavailable in child shell "
                    "PATH (e.g. Windows Store alias stub)";
  }
  ASSERT_TRUE(panel.RebuildProfiles().ok());
  ASSERT_TRUE(panel.WaitForBackgroundTask().ok());
  EXPECT_FALSE(panel.words_file().dirty());
  EXPECT_FALSE(panel.pattern_status_is_error());
  EXPECT_TRUE(fs::exists(code_dir_ / "rebuild_ran.txt"));
  EXPECT_NE(ReadTextFile(words_path_).find("$2468"), std::string::npos);
}

TEST_F(DungeonWallKitStudioPanelTest,
       StageKitRejectsDuplicateRoomOwnershipPreWriteEvenWhenStylesSelected) {
  // Also create a secondary room-styles manifest and select it in Tab 1 so we
  // prove Stage Kit still checks wall_profiles.json group ownership pre-write.
  const fs::path styles_path = code_dir_ / "Dungeons" / "Data" / "styles.json";
  WriteTextFile(styles_path,
                R"({"styles":[{"name":"generic_style","rooms":["0x001"]}]})");

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  DungeonWallKitStudioPanelTestPeer::SyncManifests(panel);
  DungeonWallKitStudioPanelTestPeer::LoadManifest(panel, styles_path);

  panel.SetCurrentRoomId(0x0AE);
  DungeonWallKitStudioPanelTestPeer::ConfigureStage(
      panel, "brick_sanctum", "Brick Sanctum",
      /*register_profile=*/true, /*assign_current_room=*/true);

  const auto dup_status = panel.StageWallKit();
  EXPECT_FALSE(dup_status.ok());
  EXPECT_TRUE(panel.stage_status_is_error());
  EXPECT_NE(panel.stage_status().find("$0AE"), std::string::npos);
  EXPECT_NE(panel.stage_status().find("north_bastion"), std::string::npos);
  EXPECT_NE(panel.stage_status().find("stone_keep"), std::string::npos);
  EXPECT_FALSE(panel.cli_task_active());
  EXPECT_FALSE(fs::exists(code_dir_ / "staged_ran.txt"));

  // Unowned room ($0AF) stages cleanly when requested.
  if (!CanExecutePython3InChildShell()) {
    GTEST_SKIP() << "Working python3 executable unavailable in child shell "
                    "PATH (e.g. Windows Store alias stub)";
  }
  panel.SetCurrentRoomId(0x0AF);
  ASSERT_TRUE(panel.StageWallKit().ok());
  ASSERT_TRUE(panel.WaitForBackgroundTask().ok());
  EXPECT_FALSE(panel.stage_status_is_error());
  EXPECT_TRUE(fs::exists(code_dir_ / "staged_ran.txt"));
  EXPECT_NE(ReadTextFile(code_dir_ / "staged_ran.txt").find("--room 0AF"),
            std::string::npos);
}

TEST_F(DungeonWallKitStudioPanelTest,
       StageKitFailsClosedOnUnreadableWallProfilesManifest) {
  WriteTextFile(wall_profiles_path_, "{malformed");

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  DungeonWallKitStudioPanelTestPeer::SyncManifests(panel);
  panel.SetCurrentRoomId(0x0AF);
  DungeonWallKitStudioPanelTestPeer::ConfigureStage(
      panel, "brick_sanctum", "Brick Sanctum",
      /*register_profile=*/true, /*assign_current_room=*/true);

  EXPECT_FALSE(panel.StageWallKit().ok());
  EXPECT_TRUE(panel.stage_status_is_error());
  EXPECT_FALSE(panel.cli_task_active());
  EXPECT_FALSE(fs::exists(code_dir_ / "staged_ran.txt"));
}

TEST_F(DungeonWallKitStudioPanelTest,
       FindWallKitUsageMatchesWordsStemAndAssignCreatesGroupForProfile) {
  WriteTextFile(wall_profiles_path_, R"({
  "profiles": [
    {"id": 1, "name": "stone_keep", "kit": "stone_keep", "words": "stone_keep.words.json"},
    {"id": 2, "name": "glacia_frozen_timber", "kit": "glacia_estate_timber", "words": "glacia_frozen_timber.words.json"}
  ],
  "groups": [
    {"name": "north_bastion", "profile": "stone_keep", "rooms": ["0x0AE"]}
  ]
})");

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  DungeonWallKitStudioPanelTestPeer::SyncManifests(panel, /*force=*/true);

  // When kit_id mismatches profile.kit, words_file_stem still links the profile.
  const auto stem_usage = zelda3::FindWallKitUsage(
      "glacia_custom_kit", DungeonWallKitStudioPanelTestPeer::Manifest(panel),
      "glacia_frozen_timber");
  ASSERT_TRUE(stem_usage.profile.has_value());
  EXPECT_EQ(stem_usage.profile->name, "glacia_frozen_timber");

  // Assigning a room to a profile that has no group yet creates a group cleanly.
  ASSERT_TRUE(DungeonWallKitStudioPanelTestPeer::AssignRoom(
                  panel, 0x0B0, "", "glacia_frozen_timber")
                  .ok());
  EXPECT_TRUE(DungeonWallKitStudioPanelTestPeer::Manifest(panel).dirty());
  const auto owner_new = panel.FindWallProfileRoomOwner(0x0B0);
  ASSERT_TRUE(owner_new.ok());
  ASSERT_TRUE(owner_new->has_value());
  EXPECT_EQ((*owner_new)->group_or_style, "glacia_frozen_timber");
  EXPECT_EQ((*owner_new)->profile_name, "glacia_frozen_timber");

  // Assigning a room by kit_id attaches to that profile's existing group.
  ASSERT_TRUE(DungeonWallKitStudioPanelTestPeer::AssignRoom(panel, 0x0B1,
                                                            "stone_keep", "")
                  .ok());
  const auto owner_existing = panel.FindWallProfileRoomOwner(0x0B1);
  ASSERT_TRUE(owner_existing.ok());
  ASSERT_TRUE(owner_existing->has_value());
  EXPECT_EQ((*owner_existing)->group_or_style, "north_bastion");
}

TEST_F(DungeonWallKitStudioPanelTest,
       OnCloseClearsLiveTilePatternWordOverridesWithoutDirtyingRoom) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  const auto original_bytes = rom.vector();

  DungeonRoomStore rooms(&rom);
  DungeonWallKitStudioPanel panel;
  panel.SetRom(&rom);
  panel.SetRooms(&rooms);
  panel.SetCurrentRoomId(0x005);

  auto& room = rooms[0x005];
  int preview_callback_count = 0;
  panel.SetPreviewChangedCallback([&](int room_id) {
    EXPECT_EQ(room_id, 0x005);
    ++preview_callback_count;
  });

  DungeonWallKitStudioPanelTestPeer::SetLiveWordOverride(panel, 0x1E3A, 0x4890);
  DungeonWallKitStudioPanelTestPeer::ApplyLiveOverrides(panel, room);
  EXPECT_EQ(preview_callback_count, 1);
  ASSERT_EQ(room.tile_pattern_word_overrides().size(), 1u);
  EXPECT_EQ(room.tile_pattern_word_overrides().at(0x1E3A), 0x4890);
  EXPECT_FALSE(room.HasUnsavedChanges());
  EXPECT_EQ(rom.vector(), original_bytes);

  panel.OnClose();
  EXPECT_EQ(preview_callback_count, 2);
  EXPECT_TRUE(room.tile_pattern_word_overrides().empty());
  EXPECT_TRUE(DungeonWallKitStudioPanelTestPeer::LiveOverridesEmpty(panel));
  EXPECT_FALSE(room.HasUnsavedChanges());
  EXPECT_EQ(rom.vector(), original_bytes);
}

TEST_F(DungeonWallKitStudioPanelTest,
       HeadlessDrawAcrossStudioTabsAndTargetsDoesNotCrash) {
  Rom rom;
  std::vector<uint8_t> rom_bytes(0x100000, 0);
  rom_bytes[zelda3::kDoorGfxUp] = 0x00;
  rom_bytes[zelda3::kDoorGfxUp + 1] = 0x03;
  rom_bytes[0x8002] = 0xE8;
  rom_bytes[0x8003] = 0x02;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  DungeonRoomStore rooms(&rom);
  auto& room = rooms[0x001];

  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280.0f, 900.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  panel.SetRom(&rom);
  panel.SetRooms(&rooms);
  panel.SetCurrentRoomId(0x001);

  ImGui::NewFrame();
  if (ImGui::Begin("WallKitStudioTest")) {
    panel.Draw(nullptr);
    DungeonWallKitStudioPanelTestPeer::DrawPatternsAndStageTabs(panel, room);
  }
  ImGui::End();
  ImGui::EndFrame();

  DungeonWallKitStudioPanelTestPeer::OpenIntegrityPage(panel);
  const auto page_text = [&](const char* file,
                             std::vector<zelda3::RoomObject> objects) {
    const auto log_path = root_ / file;
    room.GetTileObjects() = std::move(objects);
    panel.InvalidateAuditCache();
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(900, 800));
    ImGui::Begin("WallKitStudioTest");
    ImGui::LogToFile(0, log_path.string().c_str());
    panel.Draw(nullptr);
    ImGui::LogFinish();
    ImGui::End();
    ImGui::EndFrame();
    return ReadTextFile(log_path);
  };
  const std::string warned =
      page_text("warned.txt", {zelda3::RoomObject(0x138, 30, 34, 0),
                               zelda3::RoomObject(0x22, 32, 37, 0)});
  EXPECT_NE(warned.find("landing row, starting at (32,37) on BG1"),
            std::string::npos);
  const std::string clean =
      page_text("clean.txt", {zelda3::RoomObject(0x138, 30, 34, 0)});
  EXPECT_EQ(clean.find("landing row"), std::string::npos);
  // A clean room still has to say that the comparison did not run.
  for (const auto& text : {warned, clean}) {
    const size_t heading = text.find("Construction review");
    ASSERT_NE(heading, std::string::npos);
    EXPECT_NE(text.find("Not compared with an earlier version.", heading),
              std::string::npos);
  }

  panel.OnClose();
  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(previous);
}

TEST_F(DungeonWallKitStudioPanelTest,
       DrawWallKitTabCachesMetadataAcrossSteadyFramesAndInvalidatesOnChange) {
  Rom rom1;
  ASSERT_TRUE(rom1.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  Rom rom2;
  ASSERT_TRUE(rom2.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());

  DungeonRoomStore rooms(&rom1);
  (void)rooms[0x001];

  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  absl::Cleanup cleanup = [&] {
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280.0f, 900.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  panel.SetRom(&rom1);
  panel.SetRooms(&rooms);
  panel.SetCurrentRoomId(0x001);

  auto draw_frame = [&]() {
    ImGui::NewFrame();
    if (ImGui::Begin("WallKitMetadataCacheTest")) {
      panel.Draw(nullptr);
    }
    ImGui::End();
    ImGui::EndFrame();
  };

  // First draw parses LoadWallKitMetadata once; steady frames hit the cache.
  draw_frame();
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 1u);
  for (int i = 0; i < 5; ++i) {
    draw_frame();
  }
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 1u);

  // Calling SetRom with the same pointer keeps the cached metadata warm.
  panel.SetRom(&rom1);
  draw_frame();
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 1u);

  // RebuildProfiles() invalidates metadata cache.
  (void)panel.RebuildProfiles();
  draw_frame();
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 2u);
  draw_frame();
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 2u);

  // Switching to another Rom* invalidates and reloads once.
  panel.SetRom(&rom2);
  draw_frame();
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 3u);
  draw_frame();
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 3u);

  // Mutating WKPM dispatch byte invalidates by cache key and caches result.
  rom2.mutable_vector()[zelda3::DungeonWallKitMetadata::kDispatchPc] = 0x5C;
  draw_frame();
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 4u);
  draw_frame();
  EXPECT_EQ(panel.wall_kit_metadata_load_count_for_testing(), 4u);

  panel.OnClose();
}

TEST_F(DungeonWallKitStudioPanelTest,
       LoadsPreviewsAndSavesKitPaletteDocCleanly) {
  WriteTextFile(wall_profiles_path_, R"({
  "profiles": [
    {"id": 1, "name": "stone_keep", "kit": "stone_keep", "words": "stone_keep.words.json"}
  ],
  "groups": [
    {"name": "north_bastion", "profile": "stone_keep", "rooms": ["0x0AE"]}
  ]
})");
  const fs::path kits_dir = code_dir_ / "Dungeons" / "Data" / "kits";
  fs::create_directories(kits_dir);
  const fs::path kit_path = kits_dir / "stone_keep.kit.json";
  WriteTextFile(kit_path, R"({
 "kit": "stone_keep",
 "profile": "stone_keep",
 "rooms": ["0AE"],
 "palette": null,
 "expanded_palette": {
  "copy_of": "0x00",
  "copy_offset": "0x0000",
  "splices": [
   {"first": 5, "words": ["$5EAF"]}
  ]
 }
}
)");

  std::vector<uint8_t> rom_bytes(0x200000, 0);
  for (size_t i = 0;
       i < zelda3::DungeonWallKitMetadata::kExpandedPaletteWordCount; ++i) {
    const uint16_t val = static_cast<uint16_t>(0x1000 + i);
    const size_t pc = zelda3::PaletteAddress::kDungeonMain + i * 2;
    rom_bytes[pc] = static_cast<uint8_t>(val & 0xFF);
    rom_bytes[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  DungeonRoomStore rooms(&rom);
  auto& room = rooms[0x0AE];
  DungeonProjectWallKitController wall_kit_controller;
  wall_kit_controller.SetProject(&project_);
  wall_kit_controller.ApplyToRoom(room);

  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  absl::Cleanup cleanup = [&] {
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280.0f, 900.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  panel.SetRom(&rom);
  panel.SetRooms(&rooms);
  panel.SetProjectWallKitController(&wall_kit_controller);
  panel.SetCurrentRoomId(0x0AE);
  DungeonWallKitStudioPanelTestPeer::SyncManifests(panel);

  ASSERT_TRUE(panel.LoadKitPaletteById("stone_keep").ok());
  ASSERT_TRUE(panel.kit_palette_doc().has_value());
  EXPECT_EQ(panel.kit_palette_doc()->words[5], 0x5EAF);

  ImGui::NewFrame();
  if (ImGui::Begin("KitPaletteTabTest")) {
    DungeonWallKitStudioPanelTestPeer::DrawKitPaletteTab(panel, room);
  }
  ImGui::End();
  ImGui::EndFrame();

  DungeonWallKitStudioPanelTestPeer::MutatePaletteWordAndPreview(panel, room,
                                                                 12, 0x2468);
  EXPECT_TRUE(panel.kit_palette_dirty());
  ASSERT_TRUE(room.project_wall_profile_fallback().has_value());
  ASSERT_EQ(room.project_wall_profile_fallback()->expanded_palette_words.size(),
            90u);
  EXPECT_EQ(room.project_wall_profile_fallback()->expanded_palette_words[12],
            0x2468);

  ASSERT_TRUE(panel.SaveKitPalette().ok()) << panel.kit_palette_status();
  EXPECT_FALSE(panel.kit_palette_dirty());
  EXPECT_FALSE(panel.kit_palette_status_is_error());
  EXPECT_NE(ReadTextFile(kit_path).find("$2468"), std::string::npos);

  panel.OnClose();
}

TEST_F(DungeonWallKitStudioPanelTest,
       ReAuditReadsCurrentEditsAndClearsOldFindings) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  DungeonRoomStore rooms(&rom);
  DungeonWallKitStudioPanel panel;
  panel.SetRom(&rom);
  panel.SetRooms(&rooms);
  panel.SetCurrentRoomId(0x05);
  auto& room = rooms[5];
  room.GetTileObjects() = {zelda3::RoomObject(0x138, 30, 34, 0),
                           zelda3::RoomObject(0x22, 32, 37, 0)};
  const auto& rejected =
      DungeonWallKitStudioPanelTestPeer::ReAuditConstruction(panel);
  ASSERT_EQ(rejected.size(), 1);
  EXPECT_EQ(rejected.front().id, "spiral_landing_contact");

  room.GetTileObjects()[1].y_++;
  EXPECT_TRUE(
      DungeonWallKitStudioPanelTestPeer::ReAuditConstruction(panel).empty());
  room.GetTileObjects() = {zelda3::RoomObject(0xC0, 62, 10, 2)};
  EXPECT_EQ(
      DungeonWallKitStudioPanelTestPeer::ReAuditConstruction(panel).size(), 1);
  panel.SetCurrentRoomId(6);
  EXPECT_TRUE(
      DungeonWallKitStudioPanelTestPeer::ReAuditConstruction(panel).empty());
}

TEST_F(DungeonWallKitStudioPanelTest,
       JointInspectorTabScalesInspectsAndNavigatesToPatternEditor) {
  WriteTextFile(
      words_path_,
      R"({"profile":"stone_keep","classes":{"001":["$1580","$1581","$1580","$1581"],"100":["$1453","$1454"]}})");
  WriteTextFile(wall_profiles_path_, R"({
  "profiles": [
    {"id": 1, "name": "stone_keep", "kit": "stone_keep", "words": "stone_keep.words.json"}
  ],
  "groups": [
    {"name": "north_bastion", "profile": "stone_keep", "rooms": ["0x0AE"]}
  ]
})");

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(zelda3::test::CompiledWallProfileRom()).ok());

  DungeonRoomStore rooms(&rom);
  auto* room = rooms.TryEnsureRoom(0xBD);
  ASSERT_NE(room, nullptr);
  room->mutable_blocks()[6] = 0x33;
  zelda3::RoomObject wall_obj(0x001, 10, 10, 0, 0);
  wall_obj.SetRom(&rom);
  room->GetTileObjects() = {wall_obj};
  room->RenderObjectsToBackground();

  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  absl::Cleanup cleanup = [&] {
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280.0f, 900.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  panel.SetRom(&rom);
  panel.SetRooms(&rooms);
  panel.SetCurrentRoomId(0xBD);
  panel.SelectJointCell(10, 10);
  panel.OpenJointInspectorTab();

  auto draw_panel_frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(520.0f, 760.0f), ImGuiCond_Always);
    if (ImGui::Begin("WallKitJointInspectorUiTest")) {
      panel.Draw(nullptr);
    }
    ImGui::End();
    ImGui::EndFrame();
  };

  // Warm up one frame so the Joint Inspector page settles before asserting.
  draw_panel_frame();

  // Draw cleanly at both 1.0x and 1.5x scale.
  const float prev_scale = ImGui::GetStyle().FontScaleMain;
  for (float font_scale : {1.0f, 1.5f}) {
    ImGui::GetStyle().FontScaleMain = font_scale;
    draw_panel_frame();
    EXPECT_TRUE(panel.joint_error().empty()) << panel.joint_error();
    ASSERT_TRUE(panel.joint_result().has_value());
    EXPECT_EQ(panel.joint_result()->effective_tile.word, 0x1580);
    EXPECT_EQ(panel.joint_result()->source_sheet_id, 0x33);
  }
  ImGui::GetStyle().FontScaleMain = prev_scale;

  // Navigate to Pattern Editor for the inspected object.
  EXPECT_TRUE(panel.NavigateJointToPatternEditor(*room));
  EXPECT_EQ(panel.selected_class_id(), 0x001);

  // Preserve existing words file loading and save behavior.
  EXPECT_TRUE(panel.words_file().loaded());
  ASSERT_TRUE(panel.SaveWordsFile().ok());
  panel.OnClose();
}

// "Save pattern" confirms before it publishes to the code checkout. The
// message names every room that shares the pattern and each file it writes.
TEST(DungeonWallKitStudioSavePatternTest, ConfirmationNamesRoomsAndFiles) {
  using Peer = DungeonWallKitStudioPanelTestPeer;
  const fs::path code = fs::path("oracle") / "code";
  const std::vector<core::SourceArtifactUpdate> changes = {
      {code / "Dungeons/Data/wall_profiles.json", std::string("{}"), "{ }"},
      {code / "Dungeons/Data/kits/room_028.kit.json", std::nullopt, "{}"}};
  DungeonWallKitStudioPanel shared;
  Peer::SetPlaced(shared, 0x028, {0x028, 0x054, 0x059}, code.string());
  const auto message = Peer::DescribeSave(shared, changes);
  EXPECT_NE(message.find("shared"), std::string::npos) << message;
  EXPECT_NE(message.find("3 rooms: $028 $054 $059"), std::string::npos)
      << message;
  EXPECT_NE(message.find("Dungeons/Data/wall_profiles.json"), std::string::npos)
      << message;
  EXPECT_NE(message.find("Dungeons/Data/kits/room_028.kit.json (new)"),
            std::string::npos)
      << message;
  EXPECT_EQ(message.find("oracle/code"), std::string::npos) << message;

  DungeonWallKitStudioPanel single;
  Peer::SetPlaced(single, 0x054, {0x054}, code.string());
  EXPECT_NE(Peer::DescribeSave(single, changes).find("changes room $054"),
            std::string::npos);
}

// The confirmed "Save pattern" runs the native-save receipt hook first (owner
// check + transfer retirement). A refusal leaves the code checkout untouched.
TEST(DungeonWallKitStudioSavePatternTest, ReceiptHookGatesConfirmedPublish) {
  const fs::path dir = test::UniqueTempPath("wall_kit_save_receipt");
  fs::create_directories(dir);
  const absl::Cleanup cleanup = [&] {
    std::error_code ec;
    fs::remove_all(dir, ec);
  };
  const fs::path target = dir / "wall_profiles.json";
  { std::ofstream(target) << "before"; }
  auto read = [&] {
    std::ifstream in(target);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const std::vector<core::SourceArtifactUpdate> changes = {
      {target, std::string("before"), "after"}};

  DungeonWallKitStudioPanel panel;
  int calls = 0;
  panel.SetBeforeSourcePublish([&]() -> absl::Status {
    ++calls;
    return absl::FailedPreconditionError("receipt owned by another project");
  });
  const auto refused = panel.PublishConfirmedFrameSave(changes);
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(read(), "before");

  std::string order;
  panel.SetBeforeSourcePublish([&]() -> absl::Status {
    order += read() == "before" ? "hook-before-write;" : "hook-after-write;";
    return absl::OkStatus();
  });
  const auto saved = panel.PublishConfirmedFrameSave(changes);
  ASSERT_TRUE(saved.ok()) << saved;
  EXPECT_EQ(order, "hook-before-write;");
  EXPECT_EQ(read(), "after");
}

}  // namespace
}  // namespace yaze::editor
