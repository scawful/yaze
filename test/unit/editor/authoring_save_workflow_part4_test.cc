#include "unit/editor/authoring_save_workflow_test_support.h"

#include <algorithm>

#include "absl/strings/match.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "rom/expanded_overworld_layout_descriptor.h"

namespace yaze::editor {

using namespace authoring_save_workflow_test_support;

void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    QualifySpecialArea(zelda3::AreaSizeEnum size, int child, int x, int y) {
  const int kParent = child - (size == zelda3::AreaSizeEnum::WideArea ? 1 : 8);
  const auto fixture = CopyProject("yaze_oracle_special_area_save");
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldProperties);
  auto* editor = LoadedOverworld(manager_.get());
  ASSERT_NE(editor, nullptr);
  auto capture_layout = [](OverworldEditor& current) {
    std::vector<std::pair<int, int>> layout;
    for (int id = 0; id < zelda3::kNumOverworldMaps; ++id) {
      const auto* map = current.overworld().overworld_map(id);
      layout.emplace_back(map->parent(), static_cast<int>(map->area_size()));
    }
    return layout;
  };
  const auto original = *editor->overworld().mutable_map_tiles();
  const auto original_layout = capture_layout(*editor);
  const auto small = static_cast<int>(zelda3::AreaSizeEnum::SmallArea);
  ASSERT_EQ(original_layout[kParent], std::make_pair(kParent, small));
  ASSERT_EQ(original_layout[child], std::make_pair(child, small));
  auto expected_layout = original_layout;
  expected_layout[kParent] = {kParent, static_cast<int>(size)};
  expected_layout[child] = {kParent, static_cast<int>(size)};

  ASSERT_OK(
      AuthoringSaveWorkflowTestPeer::EditAreaSize(*editor, kParent, size));
  EXPECT_EQ(capture_layout(*editor), expected_layout);
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(capture_layout(*editor), original_layout);
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(capture_layout(*editor), expected_layout);

  EXPECT_EQ(editor->overworld().mutable_map_tiles()->light_world,
            original.light_world);
  EXPECT_EQ(editor->overworld().mutable_map_tiles()->dark_world,
            original.dark_world);
  EXPECT_EQ(editor->overworld().mutable_map_tiles()->special_world,
            original.special_world);
  auto expected = original;
  TileBrush brush{2, 2, {}};
  for (int dy = 0; dy < 2; ++dy) {
    for (int dx = 0; dx < 2; ++dx) {
      const auto old = original.special_world[x + dx][y + dy];
      const uint16_t replacement = old == 0 ? 1 : 0;
      brush.tile_ids.push_back(replacement);
      expected.special_world[x + dx][y + dy] = replacement;
    }
  }
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::PastePattern(*editor, x, y, brush,
                                                        kParent));
  EXPECT_EQ(editor->overworld().mutable_map_tiles()->special_world,
            expected.special_world);
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(editor->overworld().mutable_map_tiles()->special_world,
            original.special_world);
  EXPECT_EQ(capture_layout(*editor), expected_layout);
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(editor->overworld().mutable_map_tiles()->special_world,
            expected.special_world);

  const auto source = ReadFile(fixture.rom);
  const auto destination = fixture.root / "oracle-special-area.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ExpectProtectedRegionsMatch(
      source, ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);

  ASSERT_NO_FATAL_FAILURE(OpenSavedCopyForInspection(fixture, destination));
  auto* reopened = LoadedOverworld(manager_.get());
  ASSERT_NE(reopened, nullptr);
  EXPECT_EQ(capture_layout(*reopened), expected_layout);
  const auto& actual = *reopened->overworld().mutable_map_tiles();
  EXPECT_EQ(actual.light_world, expected.light_world);
  EXPECT_EQ(actual.dark_world, expected.dark_world);
  EXPECT_EQ(actual.special_world, expected.special_world);
}

TEST_F(AuthoringSaveWorkflowTest, OracleWideSpecialAreaCanvasSaveReopens) {
  // $8E -> $8F crosses the east seam without moving the Tower return.
  QualifySpecialArea(zelda3::AreaSizeEnum::WideArea, 0x8F, 6 * 32 + 31, 32 + 4);
}

TEST_F(AuthoringSaveWorkflowTest, OracleWideRegroupKeepsCustomTowerReturn) {
  const auto fixture = CopyProject("yaze_keep_tower_return");
  Open(fixture);
  auto* editor = LoadedOverworld(manager_.get());
  ASSERT_NE(editor, nullptr);
  auto& world = editor->overworld();
  // Reproduce the $87 return even on a fixture predating the Tower. Its
  // vertical scroll is 32 pixels above the automatic value for this spawn.
  world.mutable_exits()->emplace_back(0x90, 0x87, 0x00D0, 56, 3712, 168, 3832,
                                      167, 3839, 0, 0, 0, 0);
  const auto before = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(before.ok()) << before.status();
  const auto status = AuthoringSaveWorkflowTestPeer::EditAreaSize(
      *editor, 0x86, zelda3::AreaSizeEnum::WideArea);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_TRUE(absl::StrContains(status.message(), "custom scroll/camera"))
      << status;
  const auto after = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(after.ok()) << after.status();
  EXPECT_EQ(*after, *before);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
}

TEST_F(AuthoringSaveWorkflowTest, OracleTallSpecialAreaCanvasSaveReopens) {
  // $86 -> $8E, crossing the south edge at local Tile16 y=31.
  QualifySpecialArea(zelda3::AreaSizeEnum::TallArea, 0x8E, 6 * 32 + 4, 31);
}

TEST_F(AuthoringSaveWorkflowTest, OracleTileEditRetryKeepsHooksOrStaysRefused) {
  const auto rom = ResolveOracleEditRom();
  ASSERT_FALSE(rom.empty()) << "Oracle edit ROM was not resolved. Set "
                               "YAZE_TEST_ROM_OOS to the base ROM.";
  const auto rom_dir = rom.parent_path();
  const auto project_root = rom_dir.parent_path();
  const auto project = project_root / "Oracle-of-Secrets.yaze";
  const auto manifest = rom_dir / "hack_manifest.json";
  const auto collision = project_root / "Data/dungeons/custom_collision.json";
  ASSERT_TRUE(std::filesystem::exists(project)) << project;
  ASSERT_TRUE(std::filesystem::exists(manifest)) << manifest;
  ASSERT_TRUE(std::filesystem::exists(collision)) << collision;

  const auto fixture = CopyProjectFrom("yaze_oracle_tile_retry", rom, project,
                                       manifest, collision);
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
  ASSERT_EQ(manager_->GetProjectRomWritePolicy(),
            project::RomWritePolicy::kBlock);
  auto* overworld = LoadedOverworld(manager_.get());
  ASSERT_NE(overworld, nullptr);
  const auto painted =
      AuthoringSaveWorkflowTestPeer::PaintTile(*overworld, 4, 4);
  ASSERT_NE(painted.edited, painted.original);
  const auto source_bytes = ReadFile(fixture.rom);

  const auto destination = fixture.root / "oracle-tile-retry.sfc";
  {
    test::ScopedRomStagingFailure fault;
    const auto failed = manager_->SaveRomAs(destination.string());
    EXPECT_FALSE(failed.ok()) << failed;
    EXPECT_FALSE(IsProtectionRefusal(failed)) << failed;
  }
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(rom.string()), fixture.shared_hash);
  EXPECT_EQ(
      AuthoringSaveWorkflowTestPeer::TileAt(*overworld, painted.x, painted.y),
      painted.edited);

  const auto saved = manager_->SaveRomAs(destination.string());
  if (IsProtectionRefusal(saved)) {
    manager_->CancelRomWriteConfirm();
    const auto retried = manager_->SaveRomAs(destination.string());
    EXPECT_NE(std::string(retried.message()), "Save pending confirmation")
        << retried;
    EXPECT_TRUE(IsProtectionRefusal(retried)) << retried;
    EXPECT_FALSE(std::filesystem::exists(destination));
    EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
              fixture.source_hash);
    EXPECT_EQ(
        AuthoringSaveWorkflowTestPeer::TileAt(*overworld, painted.x, painted.y),
        painted.edited);
    return;
  }
  ASSERT_OK(saved);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(rom.string()), fixture.shared_hash);
  const auto saved_bytes = ReadFile(destination);
  ExpectProtectedRegionsMatch(
      source_bytes, saved_bytes,
      manager_->GetCurrentProject()->hack_manifest.protected_regions());

  {
    auto reopened = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*reopened, &renderer_);
    reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
    DisposableOracleProject inspection;
    ASSERT_NO_FATAL_FAILURE(
        WriteInspectionProject(fixture, destination, &inspection));
    ASSERT_OK(reopened->OpenRomOrProject(inspection.project.string()));
    ASSERT_NE(reopened->GetCurrentRom(), nullptr);
    ASSERT_EQ(reopened->GetCurrentRom()->filename(), destination.string());
    auto* reopened_overworld = LoadedOverworld(reopened.get());
    ASSERT_NE(reopened_overworld, nullptr);
    EXPECT_EQ(AuthoringSaveWorkflowTestPeer::TileAt(*reopened_overworld,
                                                    painted.x, painted.y),
              painted.edited);
  }

  ASSERT_OK(overworld->Undo());
  EXPECT_EQ(
      AuthoringSaveWorkflowTestPeer::TileAt(*overworld, painted.x, painted.y),
      painted.original);
  const auto undone = manager_->SaveRom();
  if (IsProtectionRefusal(undone)) {
    manager_->CancelRomWriteConfirm();
    const auto retried = manager_->SaveRom();
    EXPECT_TRUE(IsProtectionRefusal(retried)) << retried;
    EXPECT_EQ(
        AuthoringSaveWorkflowTestPeer::TileAt(*overworld, painted.x, painted.y),
        painted.original);
    return;
  }
  ASSERT_OK(undone);
  const auto undone_bytes = ReadFile(destination);
  ExpectProtectedRegionsMatch(
      source_bytes, undone_bytes,
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  ASSERT_NO_FATAL_FAILURE(OpenSavedCopyForInspection(fixture, destination));
  auto* reopened_overworld = LoadedOverworld(manager_.get());
  ASSERT_NE(reopened_overworld, nullptr);
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::TileAt(*reopened_overworld,
                                                  painted.x, painted.y),
            painted.original);
}

// Beginning-music slots 0x13..0x33 are PC 0x14316..0x14337, the Overworld hook
// at SNES 0x02C316. Map 0x15 is a self-parent, so the editor writes that slot.
// A light-world map cell does not. OverworldEditor::Save also does not write
// the tile-type table.
constexpr int kProtectedMusicPc = 0x14316;
constexpr int kProtectedMusicEnd = 0x14337;
constexpr int kProtectedSelfParent = 0x15;

inline bool ConflictCoversPc(const std::vector<core::WriteConflict>& conflicts,
                             uint32_t pc_start, uint32_t pc_end) {
  for (const auto& conflict : conflicts) {
    const uint32_t pc = SnesToPc(conflict.address);
    if (pc >= pc_start && pc < pc_end) {
      return true;
    }
  }
  return false;
}

TEST_F(AuthoringSaveWorkflowTest,
       ProtectedSelfParentMusicWriteStaysRefusedAfterRetry) {
  const auto fixture = CopyProject("yaze_oracle_protected_music_slot");
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
  auto* overworld = LoadedOverworld(manager_.get());
  ASSERT_NE(overworld, nullptr);
  const auto* map = overworld->overworld().overworld_map(kProtectedSelfParent);
  ASSERT_NE(map, nullptr);
  ASSERT_EQ(map->parent(), kProtectedSelfParent);
  const int slot = zelda3::kOverworldMusicBeginning + kProtectedSelfParent;
  ASSERT_GE(slot, kProtectedMusicPc);
  ASSERT_LT(slot, kProtectedMusicEnd);

  auto* rom = manager_->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  const uint8_t original = (*rom)[slot];
  const uint8_t edited =
      static_cast<uint8_t>(original == 0xFF ? 0x00 : original + 1);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::EditBeginningMusic(
      *overworld, kProtectedSelfParent, edited));
  EXPECT_EQ(map->area_music(0), edited);
  // On native layouts the map owns this edit until Save. A refused save
  // must preserve both the pending value and the original protected bytes.
  const auto expected_slot =
      rom::IsNativeSpecialOverworldLayout(
          overworld->overworld().resolved_layout().lyra_layout)
          ? original
          : edited;
  EXPECT_EQ((*rom)[slot], expected_slot);

  const auto destination = fixture.root / "protected-music-slot.sfc";
  const auto refused = manager_->SaveRomAs(destination.string());
  EXPECT_TRUE(IsProtectionRefusal(refused)) << refused;
  EXPECT_TRUE(ConflictCoversPc(manager_->pending_write_conflicts(),
                               kProtectedMusicPc, kProtectedMusicEnd))
      << "pending conflicts=" << manager_->pending_write_conflicts().size();
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  EXPECT_EQ((*rom)[slot], expected_slot);
  EXPECT_EQ(
      overworld->overworld().overworld_map(kProtectedSelfParent)->area_music(0),
      edited);

  const auto pending = manager_->SaveRomAs(destination.string());
  EXPECT_EQ(std::string(pending.message()), "Save pending confirmation")
      << pending;

  manager_->CancelRomWriteConfirm();
  const auto retried = manager_->SaveRomAs(destination.string());
  EXPECT_NE(std::string(retried.message()), "Save pending confirmation")
      << retried;
  EXPECT_TRUE(IsProtectionRefusal(retried)) << retried;
  EXPECT_TRUE(ConflictCoversPc(manager_->pending_write_conflicts(),
                               kProtectedMusicPc, kProtectedMusicEnd));
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  EXPECT_EQ((*rom)[slot], expected_slot);
  EXPECT_EQ(
      overworld->overworld().overworld_map(kProtectedSelfParent)->area_music(0),
      edited);
}

TEST_F(AuthoringSaveWorkflowTest,
       ParentMusicSaveReopenPreservesChildHookBytes) {
  const auto fixture = CopyProject("yaze_oracle_parent_music");
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
  auto* overworld = LoadedOverworld(manager_.get());
  ASSERT_NE(overworld, nullptr);

  constexpr int kMusicBase = zelda3::kOverworldMusicBeginning;
  constexpr int kHookStart = 0x14316;
  constexpr int kHookEnd = 0x14337;
  int parent_map = -1;
  int child_map = -1;
  for (int map_id = 0; map_id < zelda3::kDarkWorldMapIdStart; ++map_id) {
    const auto* map = overworld->overworld().overworld_map(map_id);
    ASSERT_NE(map, nullptr);
    const int slot = kMusicBase + map_id;
    const int parent = map->parent();
    if (parent == map_id || parent < 0 ||
        parent >= zelda3::kDarkWorldMapIdStart || slot < kHookStart ||
        slot >= kHookEnd) {
      continue;
    }
    const int parent_slot = kMusicBase + parent;
    if (parent_slot < kHookStart || parent_slot >= kHookEnd) {
      parent_map = parent;
      child_map = map_id;
      break;
    }
  }
  ASSERT_GE(parent_map, 0);
  ASSERT_GE(child_map, 0);
  ASSERT_EQ(overworld->overworld().overworld_map(child_map)->parent(),
            parent_map);
  ASSERT_EQ(overworld->overworld().overworld_map(parent_map)->parent(),
            parent_map);
  RecordProperty("parent_map", parent_map);
  RecordProperty("child_map", child_map);
  const auto before = ReadFile(fixture.rom);
  const uint8_t child_hook = before[kMusicBase + child_map];
  const uint8_t parent_music = before[kMusicBase + parent_map];
  const uint8_t edited_music =
      static_cast<uint8_t>(parent_music == 0x03 ? 0x02 : 0x03);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::EditBeginningMusic(
      *overworld, parent_map, edited_music));
  EXPECT_EQ(overworld->overworld().overworld_map(parent_map)->area_music(0),
            edited_music);
  EXPECT_EQ((*manager_->GetCurrentRom())[kMusicBase + child_map], child_hook);

  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  const auto saved = ReadFile(fixture.rom);
  ASSERT_EQ(saved.size(), before.size());
  EXPECT_EQ(saved[kMusicBase + parent_map], edited_music);
  EXPECT_TRUE(std::equal(before.begin() + kHookStart, before.begin() + kHookEnd,
                         saved.begin() + kHookStart));
  EXPECT_EQ(saved[kMusicBase + child_map], child_hook);

  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(fixture.project.string()));
  ASSERT_NE(reopened->GetCurrentRom(), nullptr);
  ASSERT_EQ(reopened->GetCurrentRom()->filename(), fixture.rom.string());
  auto* reopened_overworld = LoadedOverworld(reopened.get());
  ASSERT_NE(reopened_overworld, nullptr);
  ASSERT_EQ(reopened_overworld->overworld().overworld_map(child_map)->parent(),
            parent_map);
  EXPECT_EQ(
      reopened_overworld->overworld().overworld_map(child_map)->area_music(0),
      edited_music);
  EXPECT_EQ(
      reopened_overworld->overworld().overworld_map(parent_map)->area_music(0),
      edited_music);
  EXPECT_EQ((*reopened->GetCurrentRom())[kMusicBase + child_map], child_hook);
  const auto reopened_bytes = ReadFile(fixture.rom);
  EXPECT_TRUE(std::equal(before.begin() + kHookStart, before.begin() + kHookEnd,
                         reopened_bytes.begin() + kHookStart));
}

TEST_F(AuthoringSaveWorkflowTest,
       RevertRefusalKeepsPendingDungeonAndGraphicsEdits) {
  const auto fixture = CopyProject("yaze_failed_authoring_revert");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* editors = manager_->GetCurrentEditorSet();
  auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  auto* graphics = editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  constexpr int kRoom = 5;
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, kRoom);
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  ASSERT_NE(viewer, nullptr);
  auto& room = dungeon->rooms()[kRoom];
  ASSERT_FALSE(room.GetTileObjects().empty());
  const auto object = room.GetTileObjects().front();
  const int dx = object.x_ >= 63 ? -1 : 1;
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kRoom);
  viewer->object_interaction().entity_coordinator().tile_handler().MoveObjects(
      kRoom, {0}, dx, 0);
  ASSERT_TRUE(dungeon->CanUndo());
  ASSERT_EQ(room.GetTileObjects().front().x_, object.x_ + dx);

  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  for (const auto& candidate : room.GetTileObjects()) {
    AuthoringSaveWorkflowTestPeer::OpenObjectGraphics(*dungeon, kRoom,
                                                      candidate);
    if (state.SourceTarget())
      break;
  }
  ASSERT_TRUE(state.SourceTarget());
  const auto target = *state.SourceTarget();
  const int x = (target.tile_index % 16) * 8;
  const int y = (target.tile_index / 16) * 8;
  const int offset = y * 128 + x;
  const auto original =
      state.game_data->sheet_store.Sheet(target.sheet_id)[offset];
  const uint8_t changed = original == 1 ? 2 : 1;
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, x, y, changed);
  ASSERT_TRUE(graphics->HasPendingGraphicsChanges());
  ASSERT_TRUE(graphics->CanUndo());
  const auto raw = manager_->GetCurrentRom()->vector();
  const auto identity = manager_->GetCurrentRomHash();
  const auto project_path = manager_->GetCurrentProject()->filepath;

  // A loadable ROM header whose missing palette data fails asset loading.
  auto invalid = raw;
  invalid.resize(512 * 1024);
  {
    std::ofstream out(fixture.rom, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(invalid.data()), invalid.size());
    ASSERT_TRUE(out.good());
  }
  const auto disk_hash = util::ComputeFileSha1Hex(fixture.rom.string());
  ASSERT_OK(manager_->RevertRomToSaved());
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  const auto* toast = manager_->toast_manager()->GetPendingToast(
      manager_->toast_manager()->pending_count() - 1);
  ASSERT_NE(toast, nullptr);
  EXPECT_EQ(toast->type, ToastType::kError);
  EXPECT_NE(toast->message.find("Revert failed:"), std::string::npos);
  // The existing graphics-draft guard refuses before attempting asset reload.
  EXPECT_NE(toast->message.find("unsaved sheet edits"), std::string::npos)
      << toast->message;
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), raw);
  EXPECT_EQ(manager_->GetCurrentRomHash(), identity);
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, project_path);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()), disk_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  EXPECT_EQ(room.GetTileObjects().front().x_, object.x_ + dx);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id)[offset],
            changed);
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  EXPECT_TRUE(dungeon->CanUndo());
  EXPECT_TRUE(graphics->CanUndo());
  // Exercise both surviving histories, rather than checking only stack size.
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects().front().x_, object.x_);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.GetTileObjects().front().x_, object.x_ + dx);
  ASSERT_OK(graphics->Undo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id)[offset],
            original);
  ASSERT_OK(graphics->Redo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id)[offset],
            changed);
  ASSERT_TRUE(state.source_context);
  ASSERT_TRUE(state.source_context->return_to_source);
  state.source_context->return_to_source();
}

TEST_F(AuthoringSaveWorkflowTest, FailedRevertKeepsDungeonObjectAndUndo) {
  const auto fixture = CopyProject("yaze_failed_dungeon_revert");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  constexpr int kRoom = 5;
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, kRoom);
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  ASSERT_NE(viewer, nullptr);
  auto& room = dungeon->rooms()[kRoom];
  ASSERT_FALSE(room.GetTileObjects().empty());
  const auto object = room.GetTileObjects().front();
  const int dx = object.x_ >= 63 ? -1 : 1;
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kRoom);
  viewer->object_interaction().entity_coordinator().tile_handler().MoveObjects(
      kRoom, {0}, dx, 0);
  ASSERT_EQ(room.GetTileObjects().front().x_, object.x_ + dx);
  ASSERT_TRUE(dungeon->CanUndo());
  const auto raw = manager_->GetCurrentRom()->vector();
  const auto identity = manager_->GetCurrentRomHash();
  const auto project_path = manager_->GetCurrentProject()->filepath;
  auto invalid = raw;
  invalid.resize(512 * 1024);
  {
    std::ofstream out(fixture.rom, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(invalid.data()), invalid.size());
    ASSERT_TRUE(out.good());
  }
  const auto disk_hash = util::ComputeFileSha1Hex(fixture.rom.string());
  ASSERT_OK(manager_->RevertRomToSaved());
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  const auto* toast = manager_->toast_manager()->GetPendingToast(
      manager_->toast_manager()->pending_count() - 1);
  ASSERT_NE(toast, nullptr);
  EXPECT_EQ(toast->type, ToastType::kError);
  EXPECT_TRUE(absl::StrContainsIgnoreCase(toast->message, "palette"))
      << toast->message;
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), raw);
  EXPECT_EQ(manager_->GetCurrentRomHash(), identity);
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, project_path);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()), disk_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  EXPECT_EQ(room.GetTileObjects().front().x_, object.x_ + dx);
  ASSERT_TRUE(dungeon->CanUndo());
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects().front().x_, object.x_);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.GetTileObjects().front().x_, object.x_ + dx);
}

// Opt-in rehearsal on a complete, disposable copy of the real authoring project.
// This leaves artifacts for a separate Build Project and emulator acceptance.
TEST_F(AuthoringSaveWorkflowTest, OracleRoomTagCatalogSelectUndoSaveReopens) {
  const char* input = std::getenv("YAZE_ROOM_TAG_PROJECT");
  if (!input || !*input)
    GTEST_SKIP() << "Set YAZE_ROOM_TAG_PROJECT to a disposable Oracle project";
  const auto path = std::filesystem::weakly_canonical(input);
  ASSERT_NE(path.string().find("room_tag_authoring_"), std::string::npos);
  DisposableOracleProject fixture;
  fixture.root = path.parent_path();
  fixture.project = path;
  fixture.rom = fixture.root / "Roms/oos168.sfc";
  const auto before = ReadFile(fixture.rom);
  const auto shared_before = util::ComputeFileSha1Hex(kSharedRom);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  constexpr int kRoom = 0x89;
  dungeon->add_room(kRoom);
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, kRoom);
  auto* panel = AuthoringSaveWorkflowTestPeer::RoomTags(*dungeon);
  ASSERT_NE(panel, nullptr);
  auto* project = manager_->GetCurrentProject();
  const auto& manifest = project->hack_manifest;
  // The Song of Secrets and cart hooks changed between authoring projects.
  // Check the labels against the project on disk, independent of the loaded
  // manifest and the editor's global label provider.
  const auto disk =
      nlohmann::json::parse(ReadFile(fixture.root / "Roms/hack_manifest.json"));
  const auto& tags = disk.at("room_tags").at("tags");
  ASSERT_TRUE(tags.is_array());
  ASSERT_EQ(manifest.room_tags().size(), tags.size());
  for (const auto& tag : tags) {
    const auto id = std::stoi(tag.at("tag_id").get<std::string>(), nullptr, 0);
    ASSERT_GE(id, 0);
    ASSERT_LE(id, 0xFF);
    const auto entry = manifest.GetRoomTag(id);
    ASSERT_TRUE(entry.has_value()) << id;
    EXPECT_EQ(entry->enabled, tag.value("enabled", true)) << id;
    EXPECT_EQ(zelda3::GetRoomTagLabel(id), tag.at("name").get<std::string>())
        << id;
  }
  EXPECT_EQ(zelda3::GetRoomTagLabel(0x34), "CrumbleFloor");
  for (int id : {0x33, 0x38}) {
    EXPECT_FALSE(manifest.GetRoomTag(id).has_value());
    EXPECT_EQ(zelda3::GetRoomTagLabel(id),
              zelda3::Zelda3Labels::GetRoomTagNames()[id]);
  }
  ASSERT_TRUE(manifest.GetRoomTag(0x37).has_value());
  EXPECT_FALSE(manifest.GetRoomTag(0x37)->enabled);
  auto& room = dungeon->rooms()[kRoom];
  const auto original = room.tag1();
  ASSERT_NE(original, static_cast<zelda3::TagKey>(0x34));
  const auto undo_count = dungeon->undo_manager().UndoStackSize();
  auto& io = ImGui::GetIO();
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  std::string text;
  auto frame = [&] {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(950, 650), ImGuiCond_Always);
    ImGui::Begin("OracleTagCatalog", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToBuffer();
    panel->Draw(nullptr);
    text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
  };
  auto widget = [&](const std::string& label)
      -> std::optional<gui::WidgetIdRegistry::WidgetInfo> {
    for (const auto& [key, item] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (key.starts_with("Dungeon/RoomTags/") &&
          item.label == gui::WidgetIdRegistry::NormalizeLabel(label))
        return item;
    }
    return std::nullopt;
  };
  auto click = [&](const std::string& label) {
    auto item = widget(label);
    ASSERT_TRUE(item) << label;
    // Scroll the actual combo instead of changing its selected value in code.
    for (int tries = 0; !item->visible && tries < 30; ++tries) {
      auto* popup = ImGui::FindWindowByName("##Combo_00");
      ASSERT_NE(popup, nullptr);
      io.AddMousePosEvent(popup->Pos.x + 30, popup->Pos.y + 30);
      io.AddMouseWheelEvent(0, item->bounds.min_y < popup->Pos.y ? 3 : -3);
      frame();
      frame();
      item = widget(label);
      ASSERT_TRUE(item) << label;
    }
    ASSERT_TRUE(item->visible) << label;
    ASSERT_TRUE(item->enabled) << label;
    io.AddMousePosEvent((item->bounds.min_x + item->bounds.max_x) / 2,
                        (item->bounds.min_y + item->bounds.max_y) / 2);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
  };
  frame();
  frame();
  click("Tag1");
  frame();
  EXPECT_NE(text.find("CrumbleFloor"), std::string::npos);
  EXPECT_NE(text.find("disabled by !ENABLE_MINECART_CART_SHUTTERS"),
            std::string::npos);
  click("Tag1/52");
  ASSERT_EQ(room.tag1(), static_cast<zelda3::TagKey>(0x34));
  EXPECT_EQ(dungeon->undo_manager().UndoStackSize(), undo_count + 1);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.tag1(), original);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.tag1(), static_cast<zelda3::TagKey>(0x34));
  const auto saved_path = fixture.root / "tag-selector-saved.sfc";
  ASSERT_OK(manager_->SaveRomAs(saved_path.string()));
  ExpectProtectedRegionsMatch(before, ReadFile(saved_path),
                              manifest.protected_regions());
  EXPECT_EQ(ReadFile(fixture.rom), before);
  project->resource_labels["room_tag"]["52"] = "Weekend Crumble";
  project->InitializeResourceLabelProvider();
  frame();
  EXPECT_EQ(zelda3::GetRoomTagLabel(0x34), "Weekend Crumble");
  EXPECT_NE(text.find("Weekend Crumble"), std::string::npos);
  manager_.reset();
  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(saved_path.string()));
  ASSERT_OK(reopened->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* fresh = reopened->GetCurrentEditorSet()->GetDungeonEditor();
  fresh->add_room(kRoom);
  EXPECT_EQ(fresh->rooms()[kRoom].tag1(), static_cast<zelda3::TagKey>(0x34));
  // Check the decoded headers of every room, not only the selected room.
  Rom original_rom;
  ASSERT_OK(original_rom.LoadFromFile(fixture.rom.string()));
  for (int id = 0; id < 0x128; ++id) {
    auto prior = zelda3::LoadRoomFromRom(&original_rom, id);
    auto saved = zelda3::LoadRoomFromRom(reopened->GetCurrentRom(), id);
    EXPECT_EQ(saved.tag1(), id == kRoom ? 0x34 : prior.tag1());
    EXPECT_EQ(saved.tag2(), prior.tag2());
  }
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), shared_before);
  RecordProperty("saved_rom_sha1",
                 util::ComputeFileSha1Hex(saved_path.string()));
}

TEST_F(AuthoringSaveWorkflowTest,
       OracleRoomTagCatalogSurvivesProductBuildAndProjectReopen) {
  const char* input = std::getenv("YAZE_ROOM_TAG_BUILD_PROJECT");
  if (!input || !*input)
    GTEST_SKIP() << "Set YAZE_ROOM_TAG_BUILD_PROJECT to a disposable project";
  const auto path = std::filesystem::weakly_canonical(input);
  ASSERT_NE(path.string().find("room_tag_authoring_"), std::string::npos);
  DisposableOracleProject fixture;
  fixture.root = path.parent_path();
  fixture.project = path;
  const auto bytes = ReadFile(path);
  const std::string descriptor(bytes.begin(), bytes.end());
  project::YazeProject disk;
  ASSERT_OK(disk.LoadDescriptorFromString(descriptor, path.string()));
  // Use the bound inputs for both repository descriptors and native bundles.
  // Reject redirects to the shared project before opening the editor.
  const auto resolve = [&](const std::string& value) {
    return std::filesystem::weakly_canonical(disk.GetAbsolutePath(value));
  };
  fixture.rom = resolve(disk.rom_filename);
  const auto manifest_path = resolve(disk.hack_manifest_file);
  const auto target = resolve(disk.build_target);
  for (const auto& file :
       {fixture.rom, manifest_path, target, resolve(disk.code_folder)}) {
    const auto rel = file.lexically_relative(fixture.root);
    ASSERT_FALSE(rel.empty());
    ASSERT_NE(*rel.begin(), "..") << file;
  }
  ASSERT_TRUE(std::filesystem::is_regular_file(fixture.rom));
  ASSERT_TRUE(std::filesystem::is_regular_file(manifest_path));
  ASSERT_FALSE(std::filesystem::exists(target))
      << "Use a fresh copy without compiled output";
  const auto manifest_before = ReadFile(manifest_path);
  const auto rom_before = ReadFile(fixture.rom);
  Open(fixture);
  EXPECT_EQ(zelda3::GetRoomTagLabel(0x34), "CrumbleFloor");
  // Legacy descriptors get their missing minecart mapping on open. Confirm
  // that Build still rejects an unsaved binding, then persist the mapping
  // using the normal project save on this disposable copy.
  const auto status =
      manager_->GetCurrentProject()->ValidateSavedSourceBindings(descriptor);
  if (!status.ok()) {
    ASSERT_TRUE(absl::IsFailedPrecondition(status));
    ASSERT_NE(status.message().find("[custom_objects] object_0x31"),
              absl::string_view::npos)
        << status;
    const auto refused = manager_->BuildCurrentProject();
    ASSERT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
    EXPECT_EQ(ReadFile(path), bytes);
    ASSERT_OK(manager_->SaveProject(false));
    const auto saved = ReadFile(path);
    ASSERT_OK(manager_->GetCurrentProject()->ValidateSavedSourceBindings(
        std::string(saved.begin(), saved.end())));
  }
  // A fresh project copy has no native save receipt at its new location.
  // Establish one through the editor before invoking the product build.
  ASSERT_OK(manager_->SaveRom());
  ASSERT_EQ(ReadFile(fixture.rom), rom_before);
  ASSERT_EQ(ReadFile(manifest_path), manifest_before);
  ASSERT_OK(manager_->BuildCurrentProject());
  EXPECT_EQ(ReadFile(fixture.rom), rom_before);
  EXPECT_EQ(ReadFile(manifest_path), manifest_before);
  ASSERT_TRUE(std::filesystem::is_regular_file(target));
  manager_.reset();
  Open(fixture);
  EXPECT_EQ(zelda3::GetRoomTagLabel(0x34), "CrumbleFloor");
  const auto cart =
      manager_->GetCurrentProject()->hack_manifest.GetRoomTag(0x37);
  ASSERT_TRUE(cart);
  EXPECT_FALSE(cart->enabled);
  RecordProperty("compiled_rom_sha1",
                 util::ComputeFileSha1Hex(target.string()));
}

TEST_F(AuthoringSaveWorkflowTest, GoronRouteRedesignSaveAsReopen) {
  QualifyGoronRouteRedesign(false);
}

TEST_F(AuthoringSaveWorkflowTest, GoronFloorRouteRedesignSaveAsReopen) {
  QualifyGoronRouteRedesign(true);
}

TEST_F(AuthoringSaveWorkflowTest, GoronCombinedEditingSaveBuildReopens) {
  QualifyGoronRouteRedesign(true, true);
}

// Deliberately reuse a real corner in another disposable room. This proves
// cross-room persistence; its placement is not a proposed gameplay layout.
void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    AddGoronSessionEdits(GoronSessionEdits* expected) {
  constexpr int kSourceRoom = 0x89;
  constexpr int kTargetRoom = 0x98;
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kSourceRoom);
  auto& source = dungeon->rooms()[kSourceRoom];
  const auto source_stream = source.EncodeObjects();
  const auto& objects = source.GetTileObjects();
  const auto corner =
      std::find_if(objects.begin(), objects.end(), [](const auto& object) {
        return object.id_ == 0x106 && object.x_ == 22 && object.y_ == 4;
      });
  ASSERT_NE(corner, objects.end());
  const auto selected_object = *corner;
  auto* source_viewer =
      AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kSourceRoom);
  ASSERT_NE(source_viewer, nullptr);
  source_viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(),
                                                     kSourceRoom);
  source_viewer->object_interaction().SetSelectedObjects(
      {static_cast<size_t>(corner - objects.begin())});
  ASSERT_OK(dungeon->Copy());

  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kTargetRoom);
  auto& target = dungeon->rooms()[kTargetRoom];
  const auto original_stream = target.EncodeObjects();
  const auto original_count = target.GetTileObjects().size();
  auto* target_viewer =
      AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kTargetRoom);
  ASSERT_NE(target_viewer, nullptr);
  target_viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(),
                                                     kTargetRoom);
  ImGui::GetIO().MousePos = ImVec2(-1000, -1000);
  ASSERT_OK(dungeon->Paste());
  ASSERT_EQ(target.GetTileObjects().size(), original_count + 1);
  const auto& pasted = target.GetTileObjects().back();
  EXPECT_EQ(pasted.id_, selected_object.id_);
  EXPECT_EQ(pasted.x_, selected_object.x_ + 1);
  EXPECT_EQ(pasted.y_, selected_object.y_ + 1);
  const auto authored_stream = target.EncodeObjects();
  ASSERT_NE(authored_stream, original_stream);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(target.EncodeObjects(), original_stream);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(target.EncodeObjects(), authored_stream);
  expected->copied_room_objects = authored_stream;
  EXPECT_EQ(source.EncodeObjects(), source_stream);

  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kSourceRoom);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  source.PrepareForRender();
  AuthoringSaveWorkflowTestPeer::OpenObjectGraphics(*dungeon, kSourceRoom,
                                                    selected_object);
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ASSERT_TRUE(state.source_context);
  ASSERT_TRUE(state.SourceTarget());
  const auto context = *state.source_context;
  EXPECT_EQ(context.resolved.id, kSourceRoom);
  EXPECT_EQ(context.owner, state.game_data);
  const auto target_tile = *state.SourceTarget();
  ASSERT_EQ(target_tile.palette.size(), 8u);
  const int x = (target_tile.tile_index % 16) * 8;
  const int y = (target_tile.tile_index / 16) * 8;
  const auto sheet = state.game_data->sheet_store.Sheet(target_tile.sheet_id);
  const std::vector<uint8_t> original_pixels(sheet.begin(), sheet.end());
  const uint8_t changed = original_pixels[y * 128 + x] == 1 ? 2 : 1;
  const auto before = context.render_preview();
  ASSERT_OK(before.status());
  const auto undo_count = graphics->undo_manager().UndoStackSize();
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, x, y, changed);
  ASSERT_EQ(graphics->undo_manager().UndoStackSize(), undo_count + 1);
  const auto painted = context.render_preview();
  ASSERT_OK(painted.status());
  EXPECT_NE(painted->ToRgba(), before->ToRgba());
  ASSERT_OK(graphics->Undo());
  const auto restored =
      state.game_data->sheet_store.Sheet(target_tile.sheet_id);
  EXPECT_EQ(std::vector<uint8_t>(restored.begin(), restored.end()),
            original_pixels);
  ASSERT_OK(graphics->Redo());
  const auto edited = state.game_data->sheet_store.Sheet(target_tile.sheet_id);
  expected->sheet_id = target_tile.sheet_id;
  expected->sheet_pixels.assign(edited.begin(), edited.end());
  EXPECT_NE(expected->sheet_pixels, original_pixels);
  ASSERT_TRUE(context.return_to_source);
  context.return_to_source();
  EXPECT_EQ(source.EncodeObjects(), source_stream);
  EXPECT_EQ(target.EncodeObjects(), authored_stream);
}

void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    VerifyGoronSessionEdits(Rom& rom, const GoronSessionEdits& expected) {
  auto room = zelda3::LoadRoomFromRom(&rom, 0x98);
  room.EnsureObjectsLoaded();
  EXPECT_EQ(room.EncodeObjects(), expected.copied_room_objects);
  ASSERT_GE(expected.sheet_id, 0);
  const auto encoded = zelda3::ReadGfxSheetData(rom, expected.sheet_id);
  ASSERT_OK(encoded.status());
  EXPECT_EQ(gfx::SnesTo8bppSheet(*encoded, 3), expected.sheet_pixels);
}

void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    QualifyGoronRouteRedesign(bool floor_art, bool combined_session) {
  const char* fixture_variable = combined_session
                                     ? "YAZE_GORON_COMBINED_PROJECT"
                                 : floor_art ? "YAZE_GORON_FLOOR_ROUTE_PROJECT"
                                             : "YAZE_GORON_ROUTE_PROJECT";
  const char* input = std::getenv(fixture_variable);
  if (!input || !*input)
    GTEST_SKIP() << "Set " << fixture_variable
                 << " to a disposable route project";
  const auto project_path = std::filesystem::weakly_canonical(input);
  ASSERT_NE(project_path.string().find("goron_route_redesign_"),
            std::string::npos);
  constexpr int kRoom = 0x89;
  constexpr int kTrack = 10;
  const auto root = project_path.parent_path();
  DisposableOracleProject fixture;
  fixture.root = root;
  fixture.project = project_path;
  fixture.rom = root / "Roms/oos168.sfc";
  Open(fixture);
  const auto rom_before = ReadFile(fixture.rom);
  const auto collision_path = root / "Data/dungeons/custom_collision.json";
  const auto source_path = root / "Sprites/Objects/data/minecart_tracks.asm";
  const auto source_before = ReadFile(source_path);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  dungeon->add_room(kRoom);
  auto& room = dungeon->rooms()[kRoom];
  room.EnsureObjectsLoaded();
  room.EnsureSpritesLoaded();
  const auto collision_before = room.custom_collision();
  const auto objects_before = room.GetTileObjects();
  const auto sprites_before = room.GetSprites();
  auto panel_or = AuthoringSaveWorkflowTestPeer::MinecartPanel(*dungeon);
  ASSERT_OK(panel_or.status());
  auto* panel = *panel_or;
  ASSERT_OK(panel->ReloadTracks());
  const auto tracks_before = panel->GetTracks();
  ASSERT_EQ(tracks_before.at(kTrack).start_x, 0x1270);
  ASSERT_EQ(tracks_before.at(kTrack).start_y, 0x1110);
  ASSERT_EQ(collision_before.tiles[34 * 64 + 14], 0xB8);
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, kRoom);
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  ASSERT_NE(viewer, nullptr);
  // This fixture hosts a standalone canvas. Workbench view controls are
  // intentionally supplied by its shared toolbar, not by this canvas.
  viewer->SetHeaderVisible(true);
  viewer->SetHeaderHiddenMetadataHudVisible(false);
  viewer->canvas().set_global_scale(1.0f);
  viewer->canvas().set_scrolling(ImVec2(0, 0));
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 900);
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGuiID stamp_id = 0, behavior_id = 0, tracks_id = 0;
  std::array<ImGuiID, 16> art_ids{};
  auto frame = [&](bool focus_tools = false) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(300, 870), ImGuiCond_Always);
    if (focus_tools)
      ImGui::SetNextWindowFocus();
    ImGui::Begin("RouteTools", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushID("MinecartRailPalette");
    for (int i = 0; i < 16; ++i)
      art_ids[i] = ImGui::GetID(absl::StrFormat("##Rail%d", i).c_str());
    ImGui::PopID();
    stamp_id = ImGui::GetID("Stamp rail behavior");
    behavior_id = ImGui::GetID("##RailBehavior");
    panel->DrawRailTools();
    ImGui::End();
    ImGui::SetNextWindowPos(ImVec2(320, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(940, 870), ImGuiCond_Always);
    ImGui::Begin("RouteCanvas", nullptr, ImGuiWindowFlags_NoSavedSettings);
    tracks_id = ImGui::GetID("Tracks##canvas_tracks");
    viewer->DrawDungeonCanvas(kRoom);
    ImGui::End();
    ImGui::Render();
  };
  auto key = [&](ImGuiKey k) {
    io.AddKeyEvent(k, true);
    frame();
    io.AddKeyEvent(k, false);
    frame();
  };
  auto activate = [&](ImGuiID id, bool focus_tools = true) {
    frame(focus_tools);
    for (int step = 0; step < 80 && ImGui::GetCurrentContext()->NavId != id;
         ++step)
      key(ImGuiKey_Tab);
    ASSERT_EQ(ImGui::GetCurrentContext()->NavId, id);
    key(ImGuiKey_Space);
  };
  auto point = [&](int x, int y, int offset = 1) {
    const auto& canvas = viewer->canvas();
    io.AddMousePosEvent(canvas.zero_point().x + canvas.scrolling().x +
                            (x * 8 + offset) * canvas.global_scale(),
                        canvas.zero_point().y + canvas.scrolling().y +
                            (y * 8 + offset) * canvas.global_scale());
    frame();
  };
  auto click = [&] {
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
  };
  frame();
  frame(true);
  RoomCompositeOutput room_output;
  std::vector<uint8_t> before_pixels;
  if (floor_art) {
    auto& image = PrepareCanonicalRoomComposite(room, room_output);
    before_pixels = image.ToRgba();
    ASSERT_EQ(before_pixels.size(), 512u * 512u * 4u);
    ASSERT_EQ(SDL_SaveBMP(image.surface(),
                          (root / "before-ground.bmp").string().c_str()),
              0);
  }
  auto click_widget = [&](const char* label) {
    frame();
    std::optional<gui::WidgetIdRegistry::WidgetInfo> widget;
    for (const auto& [path, info] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets())
      if (info.label == gui::WidgetIdRegistry::NormalizeLabel(label))
        widget = info;
    ASSERT_TRUE(widget.has_value()) << label;
    io.AddMousePosEvent((widget->bounds.min_x + widget->bounds.max_x) / 2,
                        (widget->bounds.min_y + widget->bounds.max_y) / 2);
    frame();
    click();
    frame();
  };
  auto choose_behavior = [&](const char* label, uint8_t value) {
    ASSERT_NO_FATAL_FAILURE(click_widget("RailBehavior"));
    auto* popup = ImGui::FindWindowByName("##Combo_00");
    ASSERT_NE(popup, nullptr);
    ASSERT_TRUE(popup->Active);
    const auto target = popup->GetID(label);
    for (int step = 0; step < 26 && ImGui::GetCurrentContext()->NavId != target;
         ++step)
      key(ImGuiKey_DownArrow);
    ASSERT_EQ(ImGui::GetCurrentContext()->NavId, target) << label;
    frame();
    ASSERT_NO_FATAL_FAILURE(click_widget(label));
    ASSERT_EQ(panel->collision_stamp_value(), value);
    ASSERT_TRUE(panel->collision_stamping());
    std::cout << "behavior=" << label
              << " value=" << static_cast<int>(panel->collision_stamp_value())
              << " active=" << panel->collision_stamping() << std::endl;
  };

  // Turn the original south stop into a curved spur, retaining the north route.
  ASSERT_NO_FATAL_FAILURE(click_widget("Stamp rail behavior"));
  ASSERT_TRUE(panel->collision_stamping());
  ASSERT_NO_FATAL_FAILURE(choose_behavior("Erase rail behavior", 0));
  point(14, 34);
  click();
  EXPECT_EQ(room.custom_collision().tiles[34 * 64 + 14], 0);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.custom_collision().tiles, collision_before.tiles);
  ASSERT_OK(dungeon->Redo());
  ASSERT_NO_FATAL_FAILURE(choose_behavior("Corner: right / up", 0xB3));
  point(14, 34);
  click();
  ASSERT_NO_FATAL_FAILURE(choose_behavior("Straight: horizontal", 0xB0));
  point(16, 34);
  click();
  point(18, 34);
  click();
  ASSERT_NO_FATAL_FAILURE(choose_behavior("Stop: depart west", 0xBA));
  point(20, 34);
  click();
  auto expected_collision = collision_before;
  for (int y = 34; y < 36; ++y)
    for (int x = 14; x < 22; ++x)
      expected_collision.tiles[y * 64 + x] = x < 16   ? 0xB3
                                             : x < 20 ? 0xB0
                                                      : 0xBA;
  for (size_t i = 0; i < expected_collision.tiles.size(); ++i)
    if (room.custom_collision().tiles[i] != expected_collision.tiles[i])
      std::cout << "collision mismatch " << i % 64 << "," << i / 64
                << " actual="
                << static_cast<int>(room.custom_collision().tiles[i])
                << " expected=" << static_cast<int>(expected_collision.tiles[i])
                << std::endl;
  ASSERT_EQ(room.custom_collision().tiles, expected_collision.tiles);
  key(ImGuiKey_Escape);
  ASSERT_FALSE(panel->collision_stamping());

  // Existing object-delete action, then real palette clicks and canvas stamps.
  auto& handler =
      viewer->object_interaction().entity_coordinator().tile_handler();
  size_t old_art = objects_before.size();
  for (size_t i = 0; i < objects_before.size(); ++i)
    if (objects_before[i].id_ == 0x31 && objects_before[i].x_ == 14 &&
        objects_before[i].y_ == 34)
      old_art = i;
  ASSERT_LT(old_art, objects_before.size());
  ASSERT_TRUE(handler.DeleteObjects(kRoom, {old_art}));
  ASSERT_OK(dungeon->Undo());
  ASSERT_EQ(room.GetTileObjects().size(), objects_before.size());
  ASSERT_OK(dungeon->Redo());
  const int corner_art = floor_art ? 10 : 4;
  const int straight_art = floor_art ? 7 : 0;
  for (const auto& [subtype, x] :
       std::array<std::pair<int, int>, 4>{{{corner_art, 14},
                                           {straight_art, 16},
                                           {straight_art, 18},
                                           {straight_art, 20}}}) {
    ASSERT_NO_FATAL_FAILURE(
        click_widget(absl::StrFormat("Rail%d", subtype).c_str()));
    const auto count = room.GetTileObjects().size();
    point(x, 34);
    click();
    ASSERT_EQ(room.GetTileObjects().size(), count + 1);
    const auto& placed = room.GetTileObjects().back();
    EXPECT_EQ(placed.id_, 0x31);
    EXPECT_EQ(placed.size_, subtype);
    EXPECT_EQ(placed.x_, x);
    EXPECT_EQ(placed.y_, 34);
    ASSERT_OK(dungeon->Undo());
    EXPECT_EQ(room.GetTileObjects().size(), count);
    ASSERT_OK(dungeon->Redo());
  }
  EXPECT_EQ(room.custom_collision().tiles, expected_collision.tiles);
  std::vector<uint8_t> expected_pixels;
  if (floor_art) {
    auto& image = PrepareCanonicalRoomComposite(room, room_output);
    expected_pixels = image.ToRgba();
    ASSERT_EQ(expected_pixels.size(), before_pixels.size());
    int inside_changes = 0;
    int outside_changes = 0;
    for (int y = 0; y < 512; ++y) {
      for (int x = 0; x < 512; ++x) {
        const auto pixel = (y * 512 + x) * 4;
        if (std::equal(expected_pixels.begin() + pixel,
                       expected_pixels.begin() + pixel + 4,
                       before_pixels.begin() + pixel))
          continue;
        if (x >= 14 * 8 && x < 22 * 8 && y >= 34 * 8 && y < 36 * 8)
          ++inside_changes;
        else
          ++outside_changes;
      }
    }
    EXPECT_GT(inside_changes, 0);
    EXPECT_EQ(outside_changes, 0)
        << "Rail artwork must not repaint surrounding floors or walls";
    ASSERT_EQ(SDL_SaveBMP(image.surface(),
                          (root / "floor-route.bmp").string().c_str()),
              0);
  }

  // Enable Tracks through the same control a designer uses, then drag the pair.
  point(14, 34, 8);
  click();  // Focus the canvas after leaving one-shot artwork placement.
  ASSERT_NO_FATAL_FAILURE(activate(tracks_id, false));
  ASSERT_TRUE(panel->canvas_editing());
  point(14, 34, 8);
  io.AddMouseButtonEvent(0, true);
  frame();
  point(20, 34, 8);
  io.AddMouseButtonEvent(0, false);
  frame();
  const auto revised = panel->GetTracks().at(kTrack);
  EXPECT_EQ(revised.start_x, 0x12A0);
  EXPECT_EQ(revised.start_y, 0x1110);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(panel->GetTracks(), tracks_before);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(panel->GetTracks().at(kTrack), revised);
  ASSERT_OK(panel->SaveTracks());
  EXPECT_NE(ReadFile(source_path), source_before);
  const auto published = ReadFile(source_path);
  ASSERT_OK(panel->ReloadTracks());
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(panel->GetTracks(), tracks_before);
  EXPECT_TRUE(panel->HasUnpublishedChanges());
  // The last rail placement precedes the paired move in the same history.
  const auto placed_count = room.GetTileObjects().size();
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects().size(), placed_count - 1);
  EXPECT_EQ(ReadFile(source_path), published);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.GetTileObjects().size(), placed_count);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(panel->GetTracks().at(kTrack), revised);
  EXPECT_FALSE(panel->HasUnpublishedChanges());
  EXPECT_EQ(ReadFile(source_path), published);
  const auto parsed = MinecartTrackSourceDocument::Parse(
      std::string(published.begin(), published.end()));
  ASSERT_OK(parsed.status());
  EXPECT_EQ(parsed->tracks(), panel->GetTracks());
  auto expected_tracks = tracks_before;
  expected_tracks.at(kTrack) = revised;
  EXPECT_EQ(panel->GetTracks(), expected_tracks);
  auto original_cart = sprites_before.size();
  for (size_t i = 0; i < sprites_before.size(); ++i)
    if (sprites_before[i].id() == 0xA3 &&
        sprites_before[i].subtype() == kTrack && sprites_before[i].x() == 7 &&
        sprites_before[i].y() == 17) {
      ASSERT_EQ(original_cart, sprites_before.size());
      original_cart = i;
    }
  ASSERT_LT(original_cart, sprites_before.size());
  EXPECT_EQ(sprites_before[original_cart].x(), 7);
  EXPECT_EQ(sprites_before[original_cart].y(), 17);
  ASSERT_EQ(room.GetSprites().size(), sprites_before.size());
  for (size_t i = 0; i < sprites_before.size(); ++i) {
    const auto& actual = room.GetSprites()[i];
    const auto& before = sprites_before[i];
    EXPECT_EQ(actual.id(), before.id());
    EXPECT_EQ(actual.subtype(), before.subtype());
    EXPECT_EQ(actual.layer(), before.layer());
    EXPECT_EQ(actual.key_drop(), before.key_drop());
    EXPECT_EQ(actual.deleted(), before.deleted());
    EXPECT_EQ(actual.x(), i == original_cart ? 10 : before.x());
    EXPECT_EQ(actual.y(), before.y());
  }
  ASSERT_EQ(room.GetTileObjects().size(), objects_before.size() + 3);
  for (size_t i = 0, j = 0; i < objects_before.size(); ++i) {
    if (i == old_art)
      continue;
    const auto& before = objects_before[i];
    const auto& actual = room.GetTileObjects()[j++];
    EXPECT_EQ(std::make_tuple(actual.id_, actual.x_, actual.y_, actual.size_,
                              actual.layer_),
              std::make_tuple(before.id_, before.x_, before.y_, before.size_,
                              before.layer_));
  }
  const auto expected_objects = room.GetTileObjects();
  const auto expected_sprites = room.GetSprites();

  std::optional<GoronSessionEdits> combined_edits;
  if (combined_session) {
    combined_edits.emplace();
    ASSERT_NO_FATAL_FAILURE(AddGoronSessionEdits(&*combined_edits));
    expected_pixels = PrepareCanonicalRoomComposite(room, room_output).ToRgba();
    const auto output = root / "Roms/oos168x.sfc";
    const auto old_output = ReadFile(output);
    const auto pending_build = manager_->BuildCurrentProject();
    ASSERT_TRUE(absl::IsFailedPrecondition(pending_build)) << pending_build;
    EXPECT_NE(pending_build.message().find(
                  "Save project and ROM changes before building:"),
              absl::string_view::npos);
    EXPECT_EQ(ReadFile(output), old_output);
  }

  // Commit collision source with the bound disposable ROM. Save As produces
  // a spare copy; the fixed manifest still binds the project's editable source.
  // Reopen that source for the remaining edit/save/build workflow.
  ASSERT_OK(manager_->SaveRom());
  if (combined_edits) {
    const auto saved = ReadFile(fixture.rom);
    ASSERT_NO_FATAL_FAILURE(
        VerifyGoronSessionEdits(*manager_->GetCurrentRom(), *combined_edits));
    // Build from this same manager while it is still bound to the saved base.
    // The project runner, not this test, owns the heavy-job lock during build.
    ASSERT_OK(manager_->BuildCurrentProject());
    EXPECT_EQ(ReadFile(fixture.rom), saved);
    Rom compiled;
    ASSERT_OK(compiled.LoadFromFile((root / "Roms/oos168x.sfc").string()));
    ASSERT_NO_FATAL_FAILURE(VerifyGoronSessionEdits(compiled, *combined_edits));
    auto compiled_room = zelda3::LoadRoomFromRom(&compiled, kRoom);
    compiled_room.EnsureObjectsLoaded();
    compiled_room.EnsureSpritesLoaded();
    EXPECT_EQ(compiled_room.EncodeObjects(), room.EncodeObjects());
    EXPECT_EQ(compiled_room.EncodeSprites(), room.EncodeSprites());
    EXPECT_EQ(compiled_room.custom_collision().tiles, expected_collision.tiles);
    RecordProperty("combined_sheet_id", combined_edits->sheet_id);
    RecordProperty(
        "compiled_rom_sha1",
        util::ComputeFileSha1Hex((root / "Roms/oos168x.sfc").string()));
  }
  const auto canonical =
      zelda3::DumpCustomCollisionSourceFromRom(manager_->GetCurrentRom());
  ASSERT_OK(canonical.status());
  const auto published_collision = ReadFile(collision_path);
  EXPECT_EQ(std::string(published_collision.begin(), published_collision.end()),
            *canonical);
  const auto destination = root / "Roms/goron-route.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_EQ(ReadFile(fixture.rom), ReadFile(destination));
  ExpectProtectedRegionsMatch(
      rom_before, ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  ASSERT_OK(manager_->SwapProjectRom(fixture.rom.string()));
  manager_.reset();
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  dungeon->add_room(kRoom);
  auto& fresh = dungeon->rooms()[kRoom];
  fresh.EnsureObjectsLoaded();
  fresh.EnsureSpritesLoaded();
  EXPECT_EQ(fresh.custom_collision().tiles, expected_collision.tiles);
  ASSERT_EQ(fresh.GetTileObjects().size(), expected_objects.size());
  for (size_t i = 0; i < expected_objects.size(); ++i) {
    const auto& expected = expected_objects[i];
    const auto& actual = fresh.GetTileObjects()[i];
    EXPECT_EQ(std::make_tuple(actual.id_, actual.x_, actual.y_, actual.size_,
                              actual.layer_),
              std::make_tuple(expected.id_, expected.x_, expected.y_,
                              expected.size_, expected.layer_));
  }
  ASSERT_EQ(fresh.GetSprites().size(), expected_sprites.size());
  for (size_t i = 0; i < expected_sprites.size(); ++i) {
    const auto& expected = expected_sprites[i];
    const auto& actual = fresh.GetSprites()[i];
    EXPECT_EQ(std::make_tuple(actual.id(), actual.x(), actual.y(),
                              actual.subtype(), actual.layer()),
              std::make_tuple(expected.id(), expected.x(), expected.y(),
                              expected.subtype(), expected.layer()));
  }
  panel_or = AuthoringSaveWorkflowTestPeer::MinecartPanel(*dungeon);
  ASSERT_OK(panel_or.status());
  ASSERT_OK((*panel_or)->ReloadTracks());
  EXPECT_EQ((*panel_or)->GetTracks(), parsed->tracks());
  EXPECT_EQ(ReadFile(collision_path), published_collision);
  EXPECT_EQ(ReadFile(source_path), published);
  ASSERT_OK(manager_->SaveRom());
  if (combined_edits) {
    ASSERT_NO_FATAL_FAILURE(
        VerifyGoronSessionEdits(*manager_->GetCurrentRom(), *combined_edits));
  }
  if (floor_art) {
    RoomCompositeOutput reopened_output;
    auto& image = PrepareCanonicalRoomComposite(fresh, reopened_output);
    EXPECT_EQ(image.ToRgba(), expected_pixels);
    ASSERT_EQ(SDL_SaveBMP(image.surface(),
                          (root / "reopened-floor-route.bmp").string().c_str()),
              0);
  }
  ASSERT_FALSE(HasFailure());
  std::ofstream(root / "route-authoring-passed.txt")
      << "room=089 track=10 start=12A0,1110 corner=14,34/B3 stop=20,34/BA art="
      << (floor_art ? "floor" : "pit") << '\n';
}

// Invoked separately so the product build runner can acquire the heavy-job lock.
TEST_F(AuthoringSaveWorkflowTest, GoronRouteSavedProjectBuild) {
  QualifyGoronRouteBuild(false);
}

TEST_F(AuthoringSaveWorkflowTest, GoronFloorRouteSavedProjectBuild) {
  QualifyGoronRouteBuild(true);
}

void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    QualifyGoronRouteBuild(bool floor_art) {
  const char* fixture_variable =
      floor_art ? "YAZE_GORON_FLOOR_ROUTE_PROJECT" : "YAZE_GORON_ROUTE_PROJECT";
  const char* input = std::getenv(fixture_variable);
  if (!input || !*input)
    GTEST_SKIP() << "Set " << fixture_variable << " to the authored project";
  const auto project_path = std::filesystem::weakly_canonical(input);
  ASSERT_NE(project_path.string().find("goron_route_redesign_"),
            std::string::npos);
  const auto root = project_path.parent_path();
  ASSERT_TRUE(std::filesystem::exists(root / "route-authoring-passed.txt"));
  DisposableOracleProject fixture;
  fixture.root = root;
  fixture.project = project_path;
  Open(fixture);
  const auto* project = manager_->GetCurrentProject();
  const auto rom = project->GetAbsolutePath(project->rom_filename);
  const auto before = ReadFile(rom);
  ASSERT_OK(manager_->BuildCurrentProject());
  EXPECT_EQ(ReadFile(rom), before);
  const auto output = project->GetAbsolutePath(project->build_target);
  ASSERT_TRUE(std::filesystem::exists(output));
  Rom compiled;
  ASSERT_OK(compiled.LoadFromFile(output));
  auto room = zelda3::LoadRoomFromRom(&compiled, 0x89);
  room.EnsureObjectsLoaded();
  room.EnsureSpritesLoaded();
  for (int x : {14, 16, 18, 20}) {
    const int subtype = x == 14 ? (floor_art ? 10 : 4) : (floor_art ? 7 : 0);
    EXPECT_EQ(std::count_if(
                  room.GetTileObjects().begin(), room.GetTileObjects().end(),
                  [&](const auto& object) {
                    return object.id_ == 0x31 && object.x_ == x &&
                           object.y_ == 34 && object.size_ == subtype &&
                           object.GetLayerValue() == 0;
                  }),
              1)
        << "Compiled route artwork at " << x << ",34";
  }
  EXPECT_EQ(room.custom_collision().tiles[34 * 64 + 14], 0xB3);
  EXPECT_EQ(room.custom_collision().tiles[34 * 64 + 16], 0xB0);
  EXPECT_EQ(room.custom_collision().tiles[34 * 64 + 20], 0xBA);
  EXPECT_EQ(std::count_if(room.GetSprites().begin(), room.GetSprites().end(),
                          [](const auto& sprite) {
                            return sprite.id() == 0xA3 &&
                                   sprite.subtype() == 10 && sprite.x() == 10 &&
                                   sprite.y() == 17;
                          }),
            1);
  std::cout << "Authored runtime ROM: " << output << std::endl;
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceProjectSaveMovesSwappedRoomNamesAndDungeons) {
  const auto fixture = CopyProject("source-room-swap-save");
  ASSERT_NO_FATAL_FAILURE(BindGraphicsSources(fixture));
  const auto planning = fixture.root / "Docs/Dev/Planning";
  std::filesystem::create_directories(planning);
  const auto list = planning / "dungeons.json";
  std::ofstream(list, std::ios::binary) << R"json({
  "dungeons": [
    {"id": "D1", "name": "Grotto", "vanilla_name": "", "rooms": [
      {"id": "0x25", "name": "Grotto - Hall", "grid_row": 2, "grid_col": 5,
       "type": "normal", "palette": 0, "blockset": 0, "spriteset": 0,
       "tag1": 0, "tag2": 0}],
     "stairs": [], "holewarps": [], "doors": []},
    {"id": "D2", "name": "Castle", "vanilla_name": "", "rooms": [
      {"id": "0x30", "name": "Castle - Gate", "grid_row": 3, "grid_col": 0,
       "type": "normal", "palette": 0, "blockset": 0, "spriteset": 0,
       "tag1": 0, "tag2": 0}],
     "stairs": [], "holewarps": [], "doors": []}]
})json";
  {
    project::YazeProject project;
    ASSERT_OK(project.Open(fixture.project.string()));
    dungeon_project_labels::ClearRoomLabel(&project, 0x25);
    dungeon_project_labels::ClearRoomLabel(&project, 0x30);
    dungeon_project_labels::SetRoomLabel(&project, 0x25, "My Hall");
    project.experimental_page_tile16 = true;
    ASSERT_OK(project.Save());
  }
  const auto list_before = ReadFile(list);
  ASSERT_NO_FATAL_FAILURE(Open(fixture));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  const auto owner = [&](int room) {
    return dungeon_project_labels::GetDungeonNameForRoom(
        manager_->GetCurrentProject(), room);
  };
  const auto grotto = owner(0x25);
  const auto castle = owner(0x30);
  ASSERT_FALSE(grotto.empty());
  ASSERT_NE(grotto, castle);

  const auto edit_and_save = [&] {
    if (!dungeon->rooms().GetIfLoaded(0x25)) {
      dungeon->rooms()[0x25] =
          zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), 0x25);
    }
    const auto& room = dungeon->rooms()[0x25];
    ASSERT_TRUE(room.IsLoaded());
    const uint8_t holewarp = room.holewarp() == 0x26 ? 0x27 : 0x26;
    ASSERT_OK(dungeon->EditRoomMetadataBatch(
        {{0x25, {RoomMetadataField::kHolewarp, holewarp}}}));
    ASSERT_OK(manager_->SaveCurrentSession());
    EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  };
  dungeon->TrackRoomSwap(0x25, 0x30);
  EXPECT_EQ(ReadFile(list), list_before);
  ASSERT_NO_FATAL_FAILURE(edit_and_save());
  EXPECT_FALSE(dungeon->HasPendingRoomSwapOwnership());
  EXPECT_NE(ReadFile(list), list_before);
  EXPECT_EQ(owner(0x25), castle);
  EXPECT_EQ(owner(0x30), grotto);
  const auto expect_names = [](const project::YazeProject* project) {
    EXPECT_EQ(dungeon_project_labels::FindRoomOverride(project, 0x30),
              "My Hall");
    EXPECT_TRUE(
        dungeon_project_labels::FindRoomOverride(project, 0x25).empty());
  };
  expect_names(manager_->GetCurrentProject());
  project::YazeProject saved;
  ASSERT_OK(saved.Open(fixture.project.string()));
  expect_names(&saved);

  // The next Save has no swap left to apply.
  const auto list_after = ReadFile(list);
  ASSERT_NO_FATAL_FAILURE(edit_and_save());
  EXPECT_EQ(ReadFile(list), list_after);
  expect_names(manager_->GetCurrentProject());

  // A dungeon room that trades with an unlisted one leaves no name behind.
  dungeon->TrackRoomSwap(0x25, 0x60);
  ASSERT_NO_FATAL_FAILURE(edit_and_save());
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(fixture.project.string()));
  for (const auto* project :
       {static_cast<const project::YazeProject*>(manager_->GetCurrentProject()),
        static_cast<const project::YazeProject*>(&reopened)}) {
    EXPECT_EQ(dungeon_project_labels::GetRoomLabel(project, 0x60),
              "Castle - Gate");
    EXPECT_EQ(dungeon_project_labels::GetRoomLabel(project, 0x25).find("Gate"),
              std::string::npos);
  }

  // An unreadable list never blocks the rooms, and the swap waits for it.
  dungeon->TrackRoomSwap(0x25, 0x30);
  std::ofstream(list, std::ios::binary) << "{";
  const auto rom_before = ReadFile(fixture.rom);
  ASSERT_NO_FATAL_FAILURE(edit_and_save());
  EXPECT_NE(ReadFile(fixture.rom), rom_before);
  EXPECT_TRUE(dungeon->HasPendingRoomSwapOwnership());
  expect_names(manager_->GetCurrentProject());
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceDfNormalSaveUndoAndFreshReopenKeepLegacyRom) {
  const auto fixture = CopyProject("source-df-normal-save");
  ASSERT_NO_FATAL_FAILURE(BindGraphicsSources(fixture));
  const auto rom_before = ReadFile(fixture.rom);
  const auto manifest_before = ReadFile(fixture.root / "hack_manifest.json");
  const auto png_before =
      ReadFile(fixture.root / "Data/graphics/legacy-100.png");
  const auto spec_path =
      fixture.root / "Data/graphics/source_sprite_sheets.json";
  const auto spec_before_bytes = ReadFile(spec_path);
  const auto spec_before = nlohmann::json::parse(spec_before_bytes);
  ASSERT_NO_FATAL_FAILURE(Open(fixture));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ASSERT_TRUE(state.game_data->gfx_sheet_source);
  ASSERT_TRUE(state.game_data->sheet_store.HasSheet(0xDF));
  EXPECT_TRUE(state.game_data->gfx_bitmaps[0xDF].is_active());
  EXPECT_FALSE(manager_->GetCurrentProject()
                   ->hack_manifest.graphics_sheet_layout()
                   .pointer_layout);
  state.SelectSheet(0xDF);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 6);
  EXPECT_TRUE(manager_->IsCurrentProjectDirty());
  auto plan = graphics->PlanGraphicsSave();
  ASSERT_OK(plan.status());
  ASSERT_EQ(plan->size(), 1u);
  EXPECT_FALSE(plan->front().source_path.empty());
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(state.HasUnsavedChanges());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0xDF)[0], 6);
  ASSERT_OK(graphics->Undo());
  EXPECT_TRUE(state.HasUnsavedChanges());
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0xDF)[0], 0);
  ASSERT_OK(graphics->Redo());
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadFile(fixture.rom), rom_before);
  EXPECT_EQ(ReadFile(fixture.root / "hack_manifest.json"), manifest_before);
  EXPECT_EQ(ReadFile(fixture.root / "Data/graphics/legacy-100.png"),
            png_before);
  const auto spec_after = nlohmann::json::parse(ReadFile(spec_path));
  ASSERT_EQ(spec_after["sheets"].size(), 10u);
  for (int entry = 0; entry < 4; ++entry)
    EXPECT_EQ(spec_after["sheets"][entry], spec_before["sheets"][entry]);
  manager_.reset();
  ASSERT_NO_FATAL_FAILURE(Open(fixture));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto& reopened = AuthoringSaveWorkflowTestPeer::GraphicsState(
      *manager_->GetCurrentEditorSet()->GetGraphicsEditor());
  EXPECT_EQ(reopened.game_data->sheet_store.Sheet(0xDF)[0], 6);
  EXPECT_EQ(reopened.game_data->sheet_store.Sheet(0xE4)[0], 0);
  EXPECT_FALSE(reopened.game_data->sheet_store.HasSheet(0xFF));
  EXPECT_FALSE(reopened.HasUnsavedChanges());
  EXPECT_EQ(ReadFile(fixture.rom), rom_before);
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceCasFailureKeepsPixelsUndoAndLiveBaseline) {
  const auto fixture = CopyProject("source-df-cas-failure");
  BindGraphicsSources(fixture);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  state.SelectSheet(0xDF);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 3);
  const auto before_project = ReadFile(fixture.project);
  const auto baseline =
      manager_->GetCurrentProject()->graphics_sheets.source_spec_sha1;
  const auto source = fixture.root / "Data/graphics/global-223.txt";
  const auto before_source = ReadFile(source);
  {
    std::ofstream output(source, std::ios::app);
    output << "# external writer\n";
  }
  const auto external = ReadFile(source);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_EQ(ReadFile(source), external);
  EXPECT_EQ(ReadFile(fixture.project), before_project);
  EXPECT_EQ(manager_->GetCurrentProject()->graphics_sheets.source_spec_sha1,
            baseline);
  EXPECT_TRUE(state.HasUnsavedChanges());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0xDF)[0], 3);
  ASSERT_OK(graphics->Undo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0xDF)[0], 0);
  EXPECT_NE(before_source, external);
}

TEST_F(AuthoringSaveWorkflowTest, SourceSaveAsRefusesBeforeAnySourceWrite) {
  const auto fixture = CopyProject("source-df-mixed-stop");
  BindGraphicsSources(fixture);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  state.SelectSheet(0xDF);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 4);
  const auto before_project = ReadFile(fixture.project);
  const auto spec = fixture.root / "Data/graphics/source_sprite_sheets.json";
  const auto before_spec = ReadFile(spec);
  const auto source = fixture.root / "Data/graphics/global-223.txt";
  const auto before_source = ReadFile(source);
  const auto destination = fixture.root / "independent.yaze";
  EXPECT_FALSE(manager_->SaveProjectAs(destination.string()).ok());
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_TRUE(state.HasUnsavedChanges());
  EXPECT_EQ(ReadFile(fixture.project), before_project);
  EXPECT_EQ(ReadFile(spec), before_spec);
  EXPECT_EQ(ReadFile(source), before_source);
  EXPECT_FALSE(std::filesystem::exists(destination));
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceFailedReloadPreservesDirtyPixelsAndSurfaces) {
  const auto fixture = CopyProject("source-df-reload-stop");
  ASSERT_NO_FATAL_FAILURE(BindGraphicsSources(fixture));
  ASSERT_NO_FATAL_FAILURE(Open(fixture));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  state.SelectSheet(0xDF);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 5);
  const auto dirty_revision = state.game_data->sheet_store.Revision(0xDF);
  EXPECT_FALSE(
      manager_->ReloadProjectRom().ok());  // Dirty model refuses before reset.
  EXPECT_EQ(state.game_data->sheet_store.Revision(0xDF), dirty_revision);
  EXPECT_TRUE(state.HasUnsavedChanges());
  ASSERT_OK(manager_->SaveCurrentSession());
  const auto revision = state.game_data->sheet_store.Revision(0xDF);
  const auto source_hash = state.game_data->gfx_sheet_source->spec_sha1();
  const auto unpooled = gfx::Arena::Get().GetSurfaceCount() -
                        gfx::Arena::Get().GetPooledSurfaceCount();
  {
    std::ofstream output(fixture.root / "Data/graphics/global-223.txt");
    output << "malformed";
  }
  // Prove the public reload reaches source validation, not only its dirty guard.
  ASSERT_FALSE(graphics->HasPendingSourceChanges());
  ASSERT_FALSE(graphics->HasPendingRomGraphicsChanges());
  ASSERT_FALSE(manager_->IsCurrentProjectDirty());
  ASSERT_FALSE(manager_->GetCurrentRom()->dirty());
  ASSERT_FALSE(manager_->session_coordinator()
                   ->GetActiveRomSession()
                   ->HasPendingGfxGroupChanges());
  ASSERT_FALSE(gfx::PaletteManager::Get().HasUnsavedChanges(state.game_data));
  const auto failed = manager_->ReloadProjectRom();
  EXPECT_FALSE(failed.ok());
  EXPECT_NE(failed.message().find("128 columns"), absl::string_view::npos);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0xDF)[0], 5);
  EXPECT_EQ(state.game_data->sheet_store.Revision(0xDF), revision);
  EXPECT_EQ(state.game_data->gfx_sheet_source->spec_sha1(), source_hash);
  EXPECT_FALSE(state.HasUnsavedChanges());
  EXPECT_EQ(gfx::Arena::Get().GetSurfaceCount() -
                gfx::Arena::Get().GetPooledSurfaceCount(),
            unpooled);
  ASSERT_OK(graphics->Undo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0xDF)[0], 0);
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceRefusesOtherProjectDraftBeforeCasOrPreparation) {
  const auto fixture = CopyProject("source-df-other-draft-stop");
  BindGraphicsSources(fixture);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  state.SelectSheet(0xDF);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 4);
  auto* overworld =
      manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  const auto scratch = fixture.root / "other-project-draft.json";
  AuthoringSaveWorkflowTestPeer::MarkPendingOverworldScratch(*overworld,
                                                             scratch);
  const auto before_project = ReadFile(fixture.project);
  const auto source = fixture.root / "Data/graphics/global-223.txt";
  {
    std::ofstream output(source, std::ios::app);
    output << "# external writer makes later CAS fail\n";
  }
  const auto external = ReadFile(source);
  const auto refused = manager_->SaveCurrentSession();
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_NE(refused.message().find("project-source drafts"),
            absl::string_view::npos);
  EXPECT_TRUE(overworld->HasPendingProjectDraftChanges());
  EXPECT_TRUE(state.HasUnsavedChanges());
  EXPECT_FALSE(std::filesystem::exists(scratch));
  EXPECT_EQ(ReadFile(source), external);
  EXPECT_EQ(ReadFile(fixture.project), before_project);
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceActivePasteAndHeldStrokeAreNotDroppedBySave) {
  const auto fixture = CopyProject("source-df-gesture-stop");
  BindGraphicsSources(fixture);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  state.SelectSheet(0xDF);
  const auto source = fixture.root / "Data/graphics/global-223.txt";
  const auto before = ReadFile(source), descriptor = ReadFile(fixture.project);
  state.selection.is_floating = true;
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_TRUE(state.selection.is_floating);
  state.selection.is_floating = false;
  ImGui::GetIO().MouseDown[0] = true;
  auto mouse_restore =
      absl::MakeCleanup([] { ImGui::GetIO().MouseDown[0] = false; });
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 2, false);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_TRUE(
      AuthoringSaveWorkflowTestPeer::HasActiveGraphicsStroke(*graphics));
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0xDF)[0], 2);
  EXPECT_EQ(ReadFile(source), before);
  EXPECT_EQ(ReadFile(fixture.project), descriptor);
  ImGui::GetIO().MouseDown[0] = false;
  AuthoringSaveWorkflowTestPeer::EndGraphicsStroke(*graphics);
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceArenaOwnerCannotPublishAnotherSessionsStore) {
  const auto fixture = CopyProject("source-df-owner-stop");
  BindGraphicsSources(fixture);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  state.SelectSheet(0xDF);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 3);
  const auto before = ReadFile(fixture.root / "Data/graphics/global-223.txt");
  auto& arena = gfx::Arena::Get();
  const auto owner = arena.gfx_sheets_owner();
  auto owner_restore =
      absl::MakeCleanup([&] { arena.set_gfx_sheets_owner(owner); });
  zelda3::GameData other_session;
  arena.set_gfx_sheets_owner(&other_session);
  EXPECT_FALSE(graphics->PrepareSourceProjectSave().ok());
  EXPECT_EQ(ReadFile(fixture.root / "Data/graphics/global-223.txt"), before);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0xDF)[0], 3);
  EXPECT_TRUE(state.HasUnsavedChanges());
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceSaveAfterGeneratorManifestRefreshRemainsEditable) {
  const auto fixture = CopyProject("source-df-generated-reservations");
  BindGraphicsSources(fixture);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& first_state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  first_state.SelectSheet(0xDF);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 6);
  ASSERT_OK(manager_->SaveCurrentSession());
  const auto rom_before = ReadFile(fixture.rom);
  const auto spec_path =
      fixture.root / "Data/graphics/source_sprite_sheets.json";
  const auto spec_bytes = ReadFile(spec_path);
  const auto spec = nlohmann::json::parse(spec_bytes);
  const auto manifest_path = fixture.root / "hack_manifest.json";
  auto manifest = nlohmann::json::parse(ReadFile(manifest_path));
  // The fixture replaces the source spec. Regenerate its declared
  // reservations as a set, retaining every independent ROM reservation.
  auto& reserved = manifest["graphics_sheet_regions"]["reserved_sheets"];
  if (manifest.contains("source_sprite_sheets")) {
    const auto& old_ids =
        manifest.at("source_sprite_sheets").at("global_sheet_ids");
    reserved.erase(std::remove_if(reserved.begin(), reserved.end(),
                                  [&](const auto& id) {
                                    return std::find(old_ids.begin(),
                                                     old_ids.end(),
                                                     id) != old_ids.end();
                                  }),
                   reserved.end());
  }
  auto global_ids = nlohmann::json::array(),
       sprite_ids = nlohmann::json::array();
  for (const auto& entry : spec["sheets"]) {
    const int id = entry.contains("global_sheet")
                       ? entry["global_sheet"].get<int>()
                       : entry["sprite_sheet"].get<int>() + 0x73;
    const auto global = absl::StrFormat("0x%02X", id);
    global_ids.push_back(global);
    sprite_ids.push_back(absl::StrFormat("0x%02X", id - 0x73));
    if (std::find(reserved.begin(), reserved.end(), global) == reserved.end())
      reserved.push_back(global);
  }
  // Exact producer field shape: build-output provenance and ROM reservations,
  // never a source write grant or a manufactured native pointer_layout.
  manifest["source_sprite_sheets"] = {
      {"schema_version", 1},
      {"spec", "Data/graphics/source_sprite_sheets.json"},
      {"spec_sha256", core::ComputeSourceArtifactSha256(
                          std::string(spec_bytes.begin(), spec_bytes.end()))},
      {"feature_flag", "ENABLE_SOURCE_SPRITE_SHEETS"},
      {"sprite_sheet_ids", sprite_ids},
      {"global_sheet_ids", global_ids},
      {"owned_region",
       {{"start", "0x40D000"},
        {"end", "0x418000"},
        {"end_exclusive", true},
        {"pc_start", "0x205000"},
        {"pc_end", "0x208000"},
        {"size", 0x3000}}},
      {"global_region",
       {{"start", "0x478000"},
        {"end", "0x480000"},
        {"end_exclusive", true},
        {"pc_start", "0x238000"},
        {"pc_end", "0x240000"},
        {"size", 0x8000},
        {"global_sheet_ids", "0xDF-0xFE"}}},
      {"generated_include",
       "Core/Generated/source_sprite_sheets/sheet_overrides.asm"}};
  const auto refreshed = manifest.dump(2) + "\n";
  {
    std::ofstream output(manifest_path, std::ios::binary);
    output << refreshed;
    ASSERT_TRUE(output.good());
  }
  manager_.reset();
  Open(fixture);
  ASSERT_TRUE(manager_->GetCurrentProject()->hack_manifest.loaded());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& second_state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ASSERT_EQ(second_state.game_data->sheet_store.Sheet(0xDF)[0], 6);
  auto raw_policy =
      core::BuildGfxSheetWritePolicy(*manager_->GetCurrentProject());
  ASSERT_OK(raw_policy.status());
  EXPECT_EQ(raw_policy->reserved_sheets.count(0xDF), 1u);
  EXPECT_FALSE(manager_->GetCurrentProject()
                   ->hack_manifest.graphics_sheet_layout()
                   .pointer_layout);
  second_state.SelectSheet(0xDF);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0, 7);
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadFile(fixture.rom), rom_before);
  EXPECT_EQ(ReadFile(manifest_path),
            std::vector<uint8_t>(refreshed.begin(), refreshed.end()));
  auto current_source =
      core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_OK(current_source.status());
  EXPECT_EQ(current_source->sheets().at(0xDF).pixels[0], 7);
  auto after_policy =
      core::BuildGfxSheetWritePolicy(*manager_->GetCurrentProject());
  ASSERT_OK(after_policy.status());
  EXPECT_EQ(after_policy->reserved_sheets.count(0xDF), 1u);
}

TEST_F(AuthoringSaveWorkflowTest,
       OverworldAnnotationToggleMovesToToolbarAndAreaGraphicsUsesTabs) {
  const auto fixture = CopyProject("yaze-ow-annot-and-gfx-tabs");
  // Exercise toolbar controls against a validated disposable project. The
  // shared project may describe an earlier revision of the authoring ROM.
  const auto image = ReadFile(fixture.rom);
  const auto layout = rom::InspectLyraLayout(image.data(), image.size());
  ASSERT_NE(layout.presence, rom::LyraLayoutPresence::kInvalid) << layout.error;
  if (layout.presence == rom::LyraLayoutPresence::kValid &&
      layout.revision == 5) {
    ASSERT_FALSE(fixture.source_hash.empty());
    ASSERT_EQ(fixture.source_hash, fixture.shared_hash);
    project::YazeProject copy;
    ASSERT_OK(copy.Open(fixture.project.string()));
    copy.experimental_page_tile16 = true;
    copy.rom_metadata.expected_hash = fixture.source_hash;
    ASSERT_OK(copy.Save());
    ASSERT_EQ(image, ReadFile(fixture.rom));
  }
  Open(fixture);
  auto* overworld = LoadedOverworld(manager_.get());
  ASSERT_NE(overworld, nullptr);
  overworld->SelectMapForEditing(0, false);
  ASSERT_EQ(overworld->current_map_id(), 0);

  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  auto& toolbar = AuthoringSaveWorkflowTestPeer::ToolbarOf(*overworld);
  ASSERT_TRUE(toolbar.on_toggle_annotate);
  ASSERT_TRUE(toolbar.on_toggle_annotation_notes);
  ASSERT_TRUE(toolbar.are_annotation_notes_visible);
  ASSERT_TRUE(toolbar.is_annotating);
  ASSERT_TRUE(toolbar.can_annotate);

  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(ImVec2(980, 600), ImGuiCond_Always);
  ImGui::Begin("OwCanvasSyncHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  AuthoringSaveWorkflowTestPeer::DrawOverworldCanvas(*overworld);
  ImGui::End();
  ImGui::Render();
  EXPECT_TRUE(toolbar.can_annotate());

  const auto draw_annot = [&]() -> float {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(980, 400), ImGuiCond_Always);
    ImGui::Begin("OwAnnotStripHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    AuthoringSaveWorkflowTestPeer::DrawToolbar(*overworld);
    const float y_before = ImGui::GetCursorScreenPos().y;
    AuthoringSaveWorkflowTestPeer::DrawAnnotationControls(*overworld);
    const float y_after = ImGui::GetCursorScreenPos().y;
    ImGui::End();
    ImGui::Render();
    return y_after - y_before;
  };

  EXPECT_FALSE(toolbar.is_annotating());
  EXPECT_FLOAT_EQ(draw_annot(), 0.0f);

  toolbar.on_toggle_annotate();
  EXPECT_TRUE(toolbar.is_annotating());
  EXPECT_GT(draw_annot(), ImGui::GetFrameHeight());

  toolbar.on_set_mode(EditingMode::DRAW_TILE);
  EXPECT_FALSE(toolbar.is_annotating());
  EXPECT_FLOAT_EQ(draw_annot(), 0.0f);

  const bool initial_notes_visible = toolbar.are_annotation_notes_visible();
  toolbar.on_toggle_annotation_notes();
  EXPECT_EQ(toolbar.are_annotation_notes_visible(), !initial_notes_visible);
  toolbar.on_toggle_annotation_notes();
  EXPECT_EQ(toolbar.are_annotation_notes_visible(), initial_notes_visible);

  auto render_area_gfx = [&](int focus_tab_index,
                             float width = 640.0f) -> std::string {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(width, 720));
    ImGui::Begin("OwAreaGfxHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    auto* window = ImGui::GetCurrentWindow();
    ImGuiTabBar* tab_bar = ImGui::GetCurrentContext()->TabBars.GetByKey(
        window->GetID("##OverworldAreaGraphicsTabs"));
    if (tab_bar != nullptr && focus_tab_index >= 0 &&
        focus_tab_index < tab_bar->Tabs.Size) {
      ImGui::TabBarQueueFocus(tab_bar, &tab_bar->Tabs[focus_tab_index]);
    }
    ImGui::LogToBuffer();
    EXPECT_OK(AuthoringSaveWorkflowTestPeer::DrawAreaGraphics(*overworld));
    const std::string text(ImGui::GetCurrentContext()->LogBuffer.c_str());
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
    return text;
  };

  // Frame 1: Banner + Tab 1 ("Sheets & Palettes", with combined Palettes).
  EXPECT_FALSE(overworld->show_tile_hover_tooltips());
  const std::string sheets_text = render_area_gfx(-1);
  EXPECT_NE(sheets_text.find("Area $00"), std::string::npos);
  EXPECT_EQ(sheets_text.find("Hover Details"), std::string::npos);
  EXPECT_NE(sheets_text.find("S0 Main"), std::string::npos);
  EXPECT_NE(sheets_text.find("Palettes"), std::string::npos);
  EXPECT_NE(sheets_text.find("R0"), std::string::npos);
  EXPECT_NE(sheets_text.find("R7"), std::string::npos);

  ImGuiTabBar* tab_bar = nullptr;
  for (int i = 0; i < ImGui::GetCurrentContext()->TabBars.GetMapSize(); ++i) {
    if (ImGuiTabBar* candidate =
            ImGui::GetCurrentContext()->TabBars.TryGetMapData(i)) {
      if (candidate->Tabs.Size == 2 &&
          std::string(ImGui::TabBarGetTabName(
              candidate, &candidate->Tabs[0])) == "Sheets & Palettes") {
        tab_bar = candidate;
        break;
      }
    }
  }
  ASSERT_NE(tab_bar, nullptr);
  ASSERT_EQ(tab_bar->Tabs.Size, 2);
  EXPECT_STREQ(ImGui::TabBarGetTabName(tab_bar, &tab_bar->Tabs[0]),
               "Sheets & Palettes");
  EXPECT_STREQ(ImGui::TabBarGetTabName(tab_bar, &tab_bar->Tabs[1]),
               "Tile8 Grid");

  // A 420px dock used to squeeze in three 112px sheets. Check the
  // actual table after the scrollbar settles, then widen it again.
  const ImGuiID grid_id =
      ImHashStr("##OwSheetSlotGrid", 0, tab_bar->Tabs[0].ID);
  for (float width : {420.0f, 640.0f}) {
    render_area_gfx(-1, width);
    const auto text = render_area_gfx(-1, width);
    EXPECT_NE(text.find("S0 Main"), std::string::npos);
    auto* grid = ImGui::TableFindByID(grid_id);
    ASSERT_NE(grid, nullptr);
    EXPECT_EQ(grid->LastFrameActive, ImGui::GetFrameCount());
    EXPECT_LE(grid->ColumnsCount, width < 500.0f ? 2 : 3);
    EXPECT_GT(grid->Columns[0].WidthGiven, 144.0f);
    EXPECT_LE(grid->OuterWindow->ScrollMax.x, 2.0f);
  }

  // Frame 2: Switch to Tab 2 ("Tile8 Grid") and verify action bar + slot jumps.
  render_area_gfx(1);
  const std::string tile8_text = render_area_gfx(-1);
  EXPECT_NE(tile8_text.find("Tile8 $"), std::string::npos);
  EXPECT_NE(tile8_text.find("S0:$"), std::string::npos);
  EXPECT_EQ(tile8_text.find("Hover Details"), std::string::npos);
  const gfx::Bitmap* area_gfx =
      AuthoringSaveWorkflowTestPeer::CurrentAreaGraphicsBitmap(*overworld, 0);
  ASSERT_NE(area_gfx, nullptr);
  const auto* ow_map = overworld->overworld().overworld_map(0);
  ASSERT_NE(ow_map, nullptr);
  // Independently count page zero's quadrant palette votes, including
  // local Tile16 overrides. Animated tiles do not select a resident row.
  auto& page_model = overworld->overworld();
  const auto definitions = page_model.Tiles16ForMap(0);
  const auto& grid = page_model.GetMapTiles(0);
  ASSERT_GE(grid.size(), 32u);
  int votes[8][8] = {};
  for (size_t x = 0; x < 32; ++x) {
    ASSERT_GE(grid[x].size(), 32u);
    for (size_t y = 0; y < 32; ++y) {
      const size_t id = grid[x][y];
      ASSERT_LT(id, definitions.size());
      for (const auto& quadrant : definitions[id].tiles_info) {
        const int tile = quadrant.id_;
        const int palette = quadrant.palette_;
        if (tile < 0 || tile >= 512 || (tile >= 448 && tile < 480) ||
            palette < 0 || palette >= 8)
          continue;
        ++votes[tile / 64][palette];
      }
    }
  }
  SheetPaletteRows expected_rows{};
  for (int slot = 0; slot < 8; ++slot) {
    const int fallback = OverworldSlotPreviewRow(slot);
    ASSERT_GE(fallback, 0);
    ASSERT_LT(fallback, 8);
    const int* counts = votes[slot];
    const auto* winner = std::max_element(counts, counts + 8);
    expected_rows[slot] = counts[fallback] == *winner
                              ? fallback
                              : static_cast<int>(winner - counts);
  }
  EXPECT_EQ(OverworldPagePaletteRows(page_model, 0), expected_rows);
  EXPECT_EQ(area_gfx->vector(),
            BuildRemappedTile8AreaGraphics(ow_map->current_graphics(),
                                           &expected_rows));
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
}

}  // namespace yaze::editor
