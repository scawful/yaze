#include "unit/editor/editor_manager_rom_write_policy_test_support.h"

namespace yaze::editor {
namespace {

using namespace rom_write_policy_test_support;

TEST(EditorManagerBackingFileIdentityTest,
     RawRomOpenActivatesLexicalAliasOfActiveBackingFile) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = MakeTempFilePath("yaze_lexical_identity.sfc");
  const auto alias_dir = MakeTempFilePath("yaze_lexical_alias_dir");
  ScopedFileCleanup rom_cleanup{rom_path};
  ScopedDirectoryCleanup alias_cleanup{alias_dir};
  WriteTestRom(rom_path, "LEXICAL IDENTITY");
  ASSERT_TRUE(std::filesystem::create_directory(alias_dir));

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_OK(active_rom->WriteByte(0x100, 0xA5));
  const auto alias_path = alias_dir / ".." / rom_path.filename();
  const auto status = manager->OpenRomOrProject(alias_path.string());

  EXPECT_TRUE(status.ok()) << status;
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->vector()[0x100], 0xA5);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom_path.string());
}

TEST(EditorManagerBackingFileIdentityTest,
     RawRomOpenActivatesEquivalentHardLinkOfActiveBackingFile) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = MakeTempFilePath("yaze_canonical_identity.sfc");
  const auto hard_link_path = MakeTempFilePath("yaze_canonical_alias.sfc");
  ScopedFileCleanup rom_cleanup{rom_path};
  ScopedFileCleanup hard_link_cleanup{hard_link_path};
  WriteTestRom(rom_path, "CANONICAL IDENTITY");

  std::error_code link_ec;
  std::filesystem::create_hard_link(rom_path, hard_link_path, link_ec);
  if (link_ec) {
    GTEST_SKIP() << "Hard links unavailable: " << link_ec.message();
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const active_rom = manager->GetCurrentRom();
  const auto status = manager->OpenRomOrProject(hard_link_path.string());

  EXPECT_TRUE(status.ok()) << status;
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
}

TEST(EditorManagerBackingFileIdentityTest,
     ProjectOpenRejectsRomOwnedByActiveSessionWithoutReplacingContext) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = MakeTempFilePath("yaze_project_identity.sfc");
  auto project_path = MakeTempFilePath("yaze_project_identity");
  project_path += ".yaze";
  ScopedFileCleanup rom_cleanup{rom_path};
  ScopedFileCleanup project_cleanup{project_path};
  WriteTestRom(rom_path, "PROJECT IDENTITY");
  WriteTestProject(project_path, rom_path);

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* const active_rom = manager->GetCurrentRom();
  const std::string active_project_path =
      manager->GetCurrentProject()->filepath;

  const auto status = manager->OpenRomOrProject(project_path.string());

  EXPECT_EQ(status.code(), absl::StatusCode::kAlreadyExists) << status;
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(manager->GetCurrentProject()->filepath, active_project_path);
}

TEST(EditorManagerBackingFileIdentityTest,
     SaveRomAsRejectsOtherSessionButAllowsCurrentBackingFileAlias) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_a = MakeTempFilePath("yaze_save_as_owner_a.sfc");
  const auto rom_b = MakeTempFilePath("yaze_save_as_owner_b.sfc");
  const auto alias_dir = MakeTempFilePath("yaze_save_as_alias_dir");
  ScopedFileCleanup cleanup_a{rom_a};
  ScopedFileCleanup cleanup_b{rom_b};
  ScopedDirectoryCleanup alias_cleanup{alias_dir};
  WriteTestRom(rom_a, "SAVE AS OWNER A");
  WriteTestRom(rom_b, "SAVE AS OWNER B");
  ASSERT_TRUE(std::filesystem::create_directory(alias_dir));
  const auto rom_a_alias = alias_dir / ".." / rom_a.filename();

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  Rom* const rom_b_buffer = manager->GetCurrentRom();
  ASSERT_NE(rom_b_buffer, nullptr);

  const auto collision = manager->SaveRomAs(rom_a_alias.string());
  EXPECT_EQ(collision.code(), absl::StatusCode::kAlreadyExists) << collision;
  EXPECT_EQ(rom_b_buffer->filename(), rom_b.string());
  auto* session_b =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(1));
  ASSERT_NE(session_b, nullptr);
  EXPECT_EQ(session_b->filepath, rom_b.string());

  manager->SwitchToSession(0);
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "Save As Current Owner";
  project->filepath =
      (rom_a.parent_path() / "save_as_current_owner.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  project->rom_metadata.expected_hash.clear();

  ASSERT_OK(manager->SaveRomAs(rom_a_alias.string()));
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom_a_alias.string());
}

TEST(EditorManagerRomWritePolicyTest,
     SaveRomWarnsOnHashMismatchAndConfirmsOnce) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_rom_write_policy_warn.sfc");
  ScopedFileCleanup cleanup{rom_path};

  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  const std::string title = "YAZE TEST ROM";
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(rom_data.data()),
              static_cast<std::streamsize>(rom_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();  // OpenRomOrProject resets feature flags.

  // Mark a project as opened so the save-time write policy check is active.
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "RomWritePolicyWarn";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;

  // Ensure we have a baseline ROM hash, then force a mismatch.
  ASSERT_FALSE(manager->GetCurrentRomHash().empty());
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(manager->IsRomHashMismatch());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(rom->is_loaded());

  constexpr uint32_t kPcOffset = 0x1234;
  const uint8_t original = rom_data[kPcOffset];
  const uint8_t mutated = static_cast<uint8_t>(original ^ 0xFF);
  ASSERT_OK(rom->WriteByte(static_cast<int>(kPcOffset), mutated));

  // First save attempt should be blocked awaiting confirmation.
  auto status = manager->SaveRom();
  EXPECT_EQ(status.code(), absl::StatusCode::kCancelled) << status;
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(rom_path, static_cast<std::streamoff>(kPcOffset)),
            original);

  // Confirm once and resume the bound request: should save successfully.
  manager->ConfirmRomWrite();
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());

  auto status2 = manager->ResumePendingRomSave();
  EXPECT_TRUE(status2.ok()) << status2.message();
  EXPECT_EQ(ReadByteAt(rom_path, static_cast<std::streamoff>(kPcOffset)),
            mutated);
}

TEST(EditorManagerBackupRestoreTest,
     AutomaticBackupRestoreStagesAndCommitsAReversibleRoundTrip) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_round_trip");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "BACKUP RESTORE");
  {
    std::ofstream labels(rom_path.string() + ".labels",
                         std::ios::out | std::ios::trunc);
    ASSERT_TRUE(labels.is_open());
    labels << "[rooms]\n0=On-disk room label\n";
    ASSERT_TRUE(labels.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);
  active_rom->resource_label()->EditLabel("rooms", "0", "In-memory room label");
  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(active_rom->dirty());
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);

  const auto initial_backups = manager->GetRomBackups();
  ASSERT_EQ(initial_backups.size(), 1u);
  EXPECT_EQ(ReadByteAt(initial_backups.front().path, kPcOffset), kOriginal);

  ASSERT_OK(manager->RestoreRomBackup(initial_backups.front().path));
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->filename(),
            std::filesystem::absolute(rom_path).string());
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_EQ(active_rom->resource_label()->GetLabel("rooms", "0"),
            "In-memory room label");
  EXPECT_EQ(active_rom->resource_label()->filename_,
            std::filesystem::absolute(rom_path).string() + ".labels");
  // Restore is staged: the backing file remains untouched until Save ROM.
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  EXPECT_TRUE(session->backup_restore_pending);

  // Autosave is enabled by default, but a staged restore must require an
  // explicit decision even when automatic backups are disabled.
  manager->user_settings().prefs().backup_before_save = false;
  const auto autosave_status = manager->AutosaveActiveSession();
  EXPECT_EQ(autosave_status.code(), absl::StatusCode::kCancelled)
      << autosave_status;
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
  manager->user_settings().prefs().backup_before_save = true;

  // Backup names include millisecond precision; ensure this second save gets
  // its own entry even on very fast filesystems.
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(active_rom->dirty());
  EXPECT_FALSE(session->backup_restore_pending);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kOriginal);

  const auto final_backups = manager->GetRomBackups();
  ASSERT_EQ(final_backups.size(), 2u);
  bool preserved_original = false;
  bool preserved_edited = false;
  for (const auto& backup : final_backups) {
    const uint8_t value = ReadByteAt(backup.path, kPcOffset);
    preserved_original |= value == kOriginal;
    preserved_edited |= value == kEdited;
  }
  EXPECT_TRUE(preserved_original);
  EXPECT_TRUE(preserved_edited);
}

TEST(EditorManagerBackupRestoreTest,
     RestoreRefreshesMaterializedDungeonStateInPlace) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_dungeon_state");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  constexpr uint8_t kBackupPalette = 0x03;
  constexpr uint8_t kEditedPalette = 0x2A;
  constexpr uint16_t kBackupEntranceRoom = 0x0012;
  constexpr uint16_t kEditedEntranceRoom = 0x0023;
  constexpr uint16_t kBackupSpawnRoom = 0x0034;
  constexpr uint16_t kEditedSpawnRoom = 0x0045;
  WriteDungeonHeaderTestRom(rom_path, kBackupPalette, kBackupEntranceRoom,
                            kBackupSpawnRoom);

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kUseWorkbench = false;
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));

  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);
  auto* dungeon = static_cast<DungeonEditorV2*>(
      manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon));
  ASSERT_NE(dungeon, nullptr);

  dungeon->rooms()[0] = zelda3::LoadRoomHeaderFromRom(active_rom, 0);
  dungeon->rooms()[0].ClearSaveDirtyState();
  ASSERT_EQ(dungeon->rooms()[0].palette(), kBackupPalette);
  auto* const room_before = dungeon->rooms().GetIfMaterialized(0);
  auto* const viewer_before =
      DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0);
  ASSERT_NE(room_before, nullptr);
  ASSERT_NE(viewer_before, nullptr);
  DungeonEditorV2ReloadTestPeer::SyncPanelsToRoom(dungeon, 0);
  auto* const overlay_panel_before =
      DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon);
  ASSERT_NE(overlay_panel_before, nullptr);
  bool* const overlay_toggle_before = viewer_before->mutable_show_grid();
  ASSERT_NE(overlay_toggle_before, nullptr);
  ASSERT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayGridBinding(dungeon),
            overlay_toggle_before);
  ASSERT_TRUE(DungeonEditorV2ReloadTestPeer::HasRoomViewer(*dungeon, 0));
  ASSERT_OK(dungeon->RefreshRomBackedState());

  auto* const entrance_before =
      DungeonEditorV2ReloadTestPeer::GetRegularEntrance(dungeon, 0);
  auto* const spawn_before =
      DungeonEditorV2ReloadTestPeer::GetSpawnPoint(dungeon, 0);
  auto object_editor_before =
      DungeonEditorV2ReloadTestPeer::GetObjectEditor(dungeon);
  ASSERT_NE(object_editor_before, nullptr);
  ASSERT_EQ(dungeon->rooms().GetIfMaterialized(0), room_before);
  ASSERT_EQ(DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0),
            viewer_before);
  ASSERT_EQ(viewer_before->mutable_show_grid(), overlay_toggle_before);
  ASSERT_EQ(object_editor_before->GetMutableRoom(), room_before);
  ASSERT_EQ(entrance_before->room_, kBackupEntranceRoom);
  ASSERT_EQ(spawn_before->room_id, kBackupSpawnRoom);

  ASSERT_OK(active_rom->WriteByte(kDungeonRoom0HeaderPc + 1, kEditedPalette));
  ASSERT_OK(active_rom->WriteShort(zelda3::kEntranceRoom, kEditedEntranceRoom));
  ASSERT_OK(
      active_rom->WriteShort(zelda3::kDungeonSpawnRoom, kEditedSpawnRoom));
  ASSERT_OK(manager->SaveRom());
  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_EQ(ReadByteAt(backups.front().path, kDungeonRoom0HeaderPc + 1),
            kBackupPalette);

  ASSERT_OK(dungeon->RefreshRomBackedState());
  ASSERT_EQ(room_before->palette(), kEditedPalette);
  ASSERT_EQ(entrance_before->room_, kEditedEntranceRoom);
  ASSERT_EQ(spawn_before->room_id, kEditedSpawnRoom);
  ASSERT_EQ(dungeon->rooms().GetIfMaterialized(0), room_before);
  ASSERT_EQ(DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0),
            viewer_before);
  ASSERT_TRUE(DungeonEditorV2ReloadTestPeer::HasRoomViewer(*dungeon, 0));

  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kDungeonRoom0HeaderPc + 1).ok());
  EXPECT_EQ(*active_rom->ReadByte(kDungeonRoom0HeaderPc + 1), kBackupPalette);
  EXPECT_EQ(dungeon->rooms().GetIfMaterialized(0), room_before);
  EXPECT_EQ(room_before->palette(), kBackupPalette);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0),
            viewer_before);
  EXPECT_EQ(viewer_before->mutable_show_grid(), overlay_toggle_before);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon),
            overlay_panel_before);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayGridBinding(dungeon),
            overlay_toggle_before);
  EXPECT_EQ(viewer_before->rom(), active_rom);
  EXPECT_EQ(viewer_before->rooms(), &dungeon->rooms());
  auto object_editor_after =
      DungeonEditorV2ReloadTestPeer::GetObjectEditor(dungeon);
  EXPECT_EQ(object_editor_after.get(), object_editor_before.get());
  EXPECT_EQ(object_editor_after->GetMutableRoom(), room_before);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetRegularEntrance(dungeon, 0),
            entrance_before);
  EXPECT_EQ(entrance_before->room_, kBackupEntranceRoom);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetSpawnPoint(dungeon, 0),
            spawn_before);
  EXPECT_EQ(spawn_before->room_id, kBackupSpawnRoom);

  // Desktop/full asset loading reconstructs the dungeon panels and editor
  // system before applying the same in-place room/viewer refresh. Exercise
  // that path explicitly so the replacement panels cannot retain stale
  // bindings after restore.
  object_editor_before.reset();
  ASSERT_OK(active_rom->WriteByte(kDungeonRoom0HeaderPc + 1, kEditedPalette));
  ASSERT_OK(active_rom->WriteShort(zelda3::kEntranceRoom, kEditedEntranceRoom));
  ASSERT_OK(
      active_rom->WriteShort(zelda3::kDungeonSpawnRoom, kEditedSpawnRoom));
  ASSERT_OK(manager->SaveRom());
  AppConfig full_mode_config;
  full_mode_config.startup_editor = "dungeon";
  manager->SetStartupLoadHints(full_mode_config);
  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));

  EXPECT_EQ(dungeon->rooms().GetIfMaterialized(0), room_before);
  EXPECT_EQ(room_before->palette(), kBackupPalette);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetViewerForRoom(dungeon, 0),
            viewer_before);
  auto* const full_mode_overlay_panel =
      DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon);
  ASSERT_NE(full_mode_overlay_panel, nullptr);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayGridBinding(dungeon),
            overlay_toggle_before);
  auto full_mode_object_editor =
      DungeonEditorV2ReloadTestPeer::GetObjectEditor(dungeon);
  ASSERT_NE(full_mode_object_editor, nullptr);
  EXPECT_EQ(full_mode_object_editor->GetMutableRoom(), room_before);
  EXPECT_EQ(entrance_before->room_, kBackupEntranceRoom);
  EXPECT_EQ(spawn_before->room_id, kBackupSpawnRoom);

  // A full reload can skip an already-initialized dungeon editor when another
  // startup surface is active. Its refreshed state must remain marked loaded,
  // otherwise the next activation reconstructs the preserved panels again.
  auto* const full_mode_object_editor_ptr = full_mode_object_editor.get();
  full_mode_object_editor.reset();
  ASSERT_OK(active_rom->WriteByte(kDungeonRoom0HeaderPc + 1, kEditedPalette));
  ASSERT_OK(active_rom->WriteShort(zelda3::kEntranceRoom, kEditedEntranceRoom));
  ASSERT_OK(
      active_rom->WriteShort(zelda3::kDungeonSpawnRoom, kEditedSpawnRoom));
  ASSERT_OK(manager->SaveRom());
  AppConfig inactive_dungeon_config;
  inactive_dungeon_config.startup_editor = "assembly";
  manager->SetStartupLoadHints(inactive_dungeon_config);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));

  auto* const restored_session =
      manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(restored_session, nullptr);
  const size_t dungeon_index = EditorTypeIndex(EditorType::kDungeon);
  EXPECT_TRUE(restored_session->editor_initialized[dungeon_index]);
  EXPECT_TRUE(restored_session->editor_assets_loaded[dungeon_index]);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon),
            full_mode_overlay_panel);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayManagerPanel(dungeon),
            full_mode_overlay_panel);
  auto inactive_full_mode_object_editor =
      DungeonEditorV2ReloadTestPeer::GetObjectEditor(dungeon);
  EXPECT_EQ(inactive_full_mode_object_editor.get(),
            full_mode_object_editor_ptr);
  EXPECT_EQ(inactive_full_mode_object_editor->GetMutableRoom(), room_before);
  EXPECT_EQ(DungeonEditorV2ReloadTestPeer::GetOverlayGridBinding(dungeon),
            overlay_toggle_before);
  EXPECT_EQ(room_before->palette(), kBackupPalette);
  EXPECT_EQ(entrance_before->room_, kBackupEntranceRoom);
  EXPECT_EQ(spawn_before->room_id, kBackupSpawnRoom);
}

TEST(EditorManagerBackupRestoreTest,
     RestoreRejectsDirtySessionAndAllowsManagedSizeChange) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_guards");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  const auto backup_path = temp_dir / "oracle-copy_backup_manual.sfc";
  const auto corrupt_backup_path = temp_dir / "oracle-copy_backup_corrupt.sfc";
  const auto expanded_backup_path =
      temp_dir / "oracle-copy_backup_size-change.sfc";
  const auto unrelated_path = temp_dir / "unrelated.sfc";
  WriteTestRom(rom_path, "RESTORE GUARDS");
  std::filesystem::copy_file(rom_path, backup_path);
  std::filesystem::copy_file(rom_path, unrelated_path);
  {
    std::ofstream corrupt(corrupt_backup_path,
                          std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(corrupt.is_open());
    corrupt.put('\0');
    ASSERT_TRUE(corrupt.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);
  constexpr uint32_t kPcOffset = 0x1234;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, 0xA5));

  const auto dirty_status = manager->RestoreRomBackup(backup_path.string());
  EXPECT_EQ(dirty_status.code(), absl::StatusCode::kFailedPrecondition)
      << dirty_status;
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), 0xA5);
  active_rom->ClearDirty();

  const auto unrelated_status =
      manager->RestoreRomBackup(unrelated_path.string());
  EXPECT_EQ(unrelated_status.code(), absl::StatusCode::kInvalidArgument)
      << unrelated_status;
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->size(), 512u * 1024u);

  const std::string title_before_corrupt_restore = active_rom->title();
  const auto corrupt_status =
      manager->RestoreRomBackup(corrupt_backup_path.string());
  EXPECT_EQ(corrupt_status.code(), absl::StatusCode::kInvalidArgument)
      << corrupt_status;
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->size(), 512u * 1024u);
  EXPECT_EQ(active_rom->title(), title_before_corrupt_restore);
  EXPECT_FALSE(active_rom->dirty());

  std::vector<uint8_t> expanded_data(1024 * 1024, 0x00);
  const std::string expanded_title = "RESTORE EXPANDED";
  for (size_t i = 0; i < expanded_title.size(); ++i) {
    expanded_data[0x7FC0 + i] = static_cast<uint8_t>(expanded_title[i]);
  }
  {
    std::ofstream out(expanded_backup_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(expanded_data.data()),
              static_cast<std::streamsize>(expanded_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->RestoreRomBackup(expanded_backup_path.string()));
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->size(), 1024u * 1024u);
  EXPECT_NE(active_rom->title().find(expanded_title), std::string::npos);
  EXPECT_TRUE(active_rom->dirty());
}

TEST(EditorManagerBackupRestoreTest,
     RestoreRejectsProjectBuildOutputBackingPath) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_build_output");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto dev_rom_path = temp_dir / "oracle-dev.sfc";
  const auto build_rom_path = temp_dir / "oracle-build.sfc";
  WriteTestRom(dev_rom_path, "RESTORE DEV");
  WriteTestRom(build_rom_path, "RESTORE BUILD");

  ASSERT_OK(manager->OpenRomOrProject(build_rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "Backup Restore Build Output";
  project->filepath = (temp_dir / "project.yaze").string();
  project->rom_filename = dev_rom_path.filename().string();
  project->build_target = build_rom_path.filename().string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;

  const auto restore_status = manager->RestoreRomBackup(backups.front().path);

  EXPECT_EQ(restore_status.code(), absl::StatusCode::kFailedPrecondition)
      << restore_status;
  EXPECT_NE(std::string(restore_status.message()).find("build output"),
            std::string::npos);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kEdited);
  EXPECT_FALSE(active_rom->dirty());
  EXPECT_FALSE(manager->IsRomBackupRestorePending());
  EXPECT_EQ(ReadByteAt(build_rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerBackupRestoreTest,
     DiscardPendingRomBackupRestoreReloadsBackingWithoutWriting) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_discard");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "RESTORE DISCARD");
  {
    std::ofstream labels(rom_path.string() + ".labels",
                         std::ios::out | std::ios::trunc);
    ASSERT_TRUE(labels.is_open());
    labels << "[rooms]\n0=On-disk room label\n";
    ASSERT_TRUE(labels.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);
  active_rom->resource_label()->EditLabel("rooms", "0", "In-memory room label");

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());
  const std::string backing_hash = manager->GetCurrentRomHash();
  const size_t session_id = manager->GetCurrentSessionId();

  const auto no_restore_status = manager->DiscardPendingRomBackupRestore();
  EXPECT_EQ(no_restore_status.code(), absl::StatusCode::kFailedPrecondition)
      << no_restore_status;
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
  EXPECT_NE(manager->GetCurrentRomHash(), backing_hash);

  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);
  ASSERT_TRUE(active_rom->dirty());

  ASSERT_OK(manager->DiscardPendingRomBackupRestore());

  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(manager->GetCurrentSessionId(), session_id);
  EXPECT_EQ(active_rom->filename(),
            std::filesystem::absolute(rom_path).string());
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kEdited);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
  EXPECT_FALSE(active_rom->dirty());
  EXPECT_FALSE(session->backup_restore_pending);
  EXPECT_EQ(manager->GetCurrentRomHash(), backing_hash);
  EXPECT_EQ(active_rom->resource_label()->GetLabel("rooms", "0"),
            "In-memory room label");
}

TEST(EditorManagerBackupRestoreTest,
     DiscardPendingRomBackupRestoreRejectsPendingDungeonMetadata) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir =
      MakeTempFilePath("yaze_backup_restore_discard_pending_room");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "DISCARD PENDING ROOM");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));

  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);
  const std::string staged_hash = manager->GetCurrentRomHash();

  auto* const game_data = manager->GetCurrentGameData();
  ASSERT_NE(game_data, nullptr);
  game_data->pit_damage_table.MarkDirty();
  ASSERT_TRUE(game_data->pit_damage_table.dirty());
  auto* const dungeon =
      manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
          EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  ASSERT_EQ(dungeon->PendingRoomCount(), 0);
  ASSERT_TRUE(dungeon->HasPendingDungeonChanges());

  const auto discard_status = manager->DiscardPendingRomBackupRestore();

  EXPECT_EQ(discard_status.code(), absl::StatusCode::kFailedPrecondition)
      << discard_status;
  EXPECT_NE(std::string(discard_status.message())
                .find("pending graphics, screen, dungeon, or palette edits"),
            std::string::npos);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_EQ(manager->GetCurrentRomHash(), staged_hash);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_TRUE(game_data->pit_damage_table.dirty());
  EXPECT_TRUE(dungeon->HasPendingDungeonChanges());
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerBackupRestoreTest,
     DiscardPendingRomBackupRestoreRejectsPendingPaletteWrite) {
  FeatureFlagsGuard guard;
  PaletteManagerGuard palette_guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir =
      MakeTempFilePath("yaze_backup_restore_discard_pending_palette");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "DISCARD PENDING PALETTE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));

  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);
  const std::string staged_hash = manager->GetCurrentRomHash();

  auto* const game_data = manager->GetCurrentGameData();
  ASSERT_NE(game_data, nullptr);
  auto* const group = game_data->palette_groups.get_group("dungeon_main");
  ASSERT_NE(group, nullptr);
  group->clear();
  gfx::SnesPalette palette;
  palette.AddColor(gfx::SnesColor(0x0100));
  group->AddPalette(palette);
  gfx::PaletteManager::Get().Initialize(game_data);
  ASSERT_OK(gfx::PaletteManager::Get().SetColor("dungeon_main", 0, 0,
                                                gfx::SnesColor(0x1111)));
  ASSERT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(game_data));

  const auto discard_status = manager->DiscardPendingRomBackupRestore();

  EXPECT_EQ(discard_status.code(), absl::StatusCode::kFailedPrecondition)
      << discard_status;
  EXPECT_NE(std::string(discard_status.message())
                .find("pending graphics, screen, dungeon, or palette edits"),
            std::string::npos);
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_EQ(manager->GetCurrentRomHash(), staged_hash);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges(game_data));
  EXPECT_EQ(gfx::PaletteManager::Get().GetColor("dungeon_main", 0, 0).snes(),
            0x1111);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerBackupRestoreTest,
     DiscardPendingRomBackupRestoreFailureKeepsStagedState) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_discard_failure");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  const auto moved_rom_path = temp_dir / "oracle-copy-moved.sfc";
  WriteTestRom(rom_path, "DISCARD FAILURE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));
  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);
  const std::string staged_hash = manager->GetCurrentRomHash();
  const std::string staged_title = active_rom->title();
  const size_t staged_size = active_rom->size();

  std::filesystem::rename(rom_path, moved_rom_path);
  const auto discard_status = manager->DiscardPendingRomBackupRestore();

  EXPECT_FALSE(discard_status.ok()) << discard_status;
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  EXPECT_EQ(active_rom->filename(),
            std::filesystem::absolute(rom_path).string());
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_EQ(active_rom->title(), staged_title);
  EXPECT_EQ(active_rom->size(), staged_size);
  EXPECT_EQ(manager->GetCurrentRomHash(), staged_hash);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_EQ(ReadByteAt(moved_rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerBackupRestoreTest,
     SingleSessionCloseDoesNotOfferImpossibleRestoreDiscard) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = true;

  const auto temp_dir = MakeTempFilePath("yaze_backup_restore_single_close");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "oracle-copy.sfc";
  WriteTestRom(rom_path, "RESTORE CLOSE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  Rom* const active_rom = manager->GetCurrentRom();
  ASSERT_NE(active_rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kOriginal = 0x00;
  constexpr uint8_t kEdited = 0xA5;
  ASSERT_OK(active_rom->WriteByte(kPcOffset, kEdited));
  ASSERT_OK(manager->SaveRom());

  const auto backups = manager->GetRomBackups();
  ASSERT_EQ(backups.size(), 1u);
  ASSERT_OK(manager->RestoreRomBackup(backups.front().path));
  auto* const session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->backup_restore_pending);

  manager->CloseCurrentSession();

  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetCurrentRom(), active_rom);
  ASSERT_TRUE(active_rom->ReadByte(kPcOffset).ok());
  EXPECT_EQ(*active_rom->ReadByte(kPcOffset), kOriginal);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_TRUE(session->backup_restore_pending);
  EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), kEdited);
}

TEST(EditorManagerRomWritePolicyTest,
     ReadOnlyBlocksSaveAndSaveAsForConfiguredEditableSource) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const auto path = MakeTempFilePath("yaze_readonly_project.sfc");
  const auto out = MakeTempFilePath("yaze_readonly_refused.sfc");
  ScopedFileCleanup cleanup{path};
  ScopedFileCleanup out_cleanup{out};
  WriteTestRom(path);
  const auto size_before = std::filesystem::file_size(path);
  const auto byte_before = ReadByteAt(path, 0x1234);
  ASSERT_OK(manager->OpenRomOrProject(path.string()));
  DisableRomWritesForTest();
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "ReadOnlyReference";
  project->filepath = (path.parent_path() / "readonly.yaze").string();
  project->rom_filename = path.string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kReadOnly;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, byte_before ^ 0xFF));
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(manager->SaveRomAs(out.string()).code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_FALSE(std::filesystem::exists(out));
  EXPECT_EQ(ReadByteAt(path, 0x1234), byte_before);
  EXPECT_EQ(std::filesystem::file_size(path), size_before);
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());
}

TEST(EditorManagerRomWritePolicyTest,
     SaveRomBlocksOnHashMismatchWhenPolicyBlock) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path rom_path =
      MakeTempFilePath("yaze_rom_write_policy_block.sfc");
  ScopedFileCleanup cleanup{rom_path};

  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  const std::string title = "YAZE TEST ROM";
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out.write(reinterpret_cast<const char*>(rom_data.data()),
              static_cast<std::streamsize>(rom_data.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "RomWritePolicyBlock";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;

  ASSERT_FALSE(manager->GetCurrentRomHash().empty());
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(manager->IsRomHashMismatch());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);

  constexpr uint32_t kPcOffset = 0x1234;
  const uint8_t original = rom_data[kPcOffset];
  const uint8_t mutated = static_cast<uint8_t>(original ^ 0xFF);
  ASSERT_OK(rom->WriteByte(static_cast<int>(kPcOffset), mutated));

  auto status = manager->SaveRom();
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(rom_path, static_cast<std::streamoff>(kPcOffset)),
            original);
}

TEST(EditorManagerRomWritePolicyTest,
     EditableProjectTargetBypassesHashMismatchChecks) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path dev_rom_path =
      MakeTempFilePath("yaze_project_dev_target.sfc");
  const std::filesystem::path build_rom_path =
      MakeTempFilePath("yaze_project_build_target.sfc");
  ScopedFileCleanup dev_cleanup{dev_rom_path};
  ScopedFileCleanup build_cleanup{build_rom_path};
  WriteTestRom(dev_rom_path, "YAZE DEV TARGET");
  WriteTestRom(build_rom_path, "YAZE BUILD OUT");

  ASSERT_OK(manager->OpenRomOrProject(dev_rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "EditableProjectTarget";
  project->filepath = (dev_rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_filename = dev_rom_path.filename().string();
  project->build_target = build_rom_path.filename().string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  ASSERT_TRUE(
      project->hack_manifest
          .LoadFromString(absl::StrFormat(R"json(
{
  "manifest_version": 2,
  "hack_name": "Editable Project Target",
  "build_pipeline": {
    "dev_rom": "%s",
    "patched_rom": "%s"
  }
}
)json",
                                          dev_rom_path.filename().string(),
                                          build_rom_path.filename().string()))
          .ok());

  ASSERT_FALSE(manager->GetCurrentRomHash().empty());
  project->rom_metadata.expected_hash = "deadbeef";
  EXPECT_FALSE(manager->IsRomHashMismatch());
}

TEST(EditorManagerRomWritePolicyTest,
     SaveRomBlocksWhenLoadedRomMatchesProjectBuildOutput) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const std::filesystem::path dev_rom_path =
      MakeTempFilePath("yaze_build_output_editable.sfc");
  const std::filesystem::path build_rom_path =
      MakeTempFilePath("yaze_build_output_loaded.sfc");
  ScopedFileCleanup dev_cleanup{dev_rom_path};
  ScopedFileCleanup build_cleanup{build_rom_path};
  WriteTestRom(dev_rom_path, "YAZE DEV TARGET");
  WriteTestRom(build_rom_path, "YAZE BUILD OUT");

  ASSERT_OK(manager->OpenRomOrProject(build_rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildOutputLoaded";
  project->filepath = (build_rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_filename = dev_rom_path.filename().string();
  project->build_target = build_rom_path.filename().string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  ASSERT_TRUE(
      project->hack_manifest
          .LoadFromString(absl::StrFormat(R"json(
{
  "manifest_version": 2,
  "hack_name": "Build Output Loaded",
  "build_pipeline": {
    "dev_rom": "%s",
    "patched_rom": "%s"
  }
}
)json",
                                          dev_rom_path.filename().string(),
                                          build_rom_path.filename().string()))
          .ok());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(rom->is_loaded());

  constexpr uint32_t kPcOffset = 0x1234;
  const uint8_t original =
      ReadByteAt(build_rom_path, static_cast<std::streamoff>(kPcOffset));
  const uint8_t mutated = static_cast<uint8_t>(original ^ 0xFF);
  ASSERT_OK(rom->WriteByte(static_cast<int>(kPcOffset), mutated));

  auto status = manager->SaveRom();
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_FALSE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(build_rom_path, static_cast<std::streamoff>(kPcOffset)),
            original);
}

TEST(EditorManagerRomWritePolicyTest,
     SaveRomAsPreservesTargetAcrossWriteConfirmation) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_path = MakeTempFilePath("yaze_save_as_confirm_source.sfc");
  const auto target_path = MakeTempFilePath("yaze_save_as_confirm_target.sfc");
  ScopedFileCleanup source_cleanup{source_path};
  ScopedFileCleanup target_cleanup{target_path};
  WriteTestRom(source_path);

  ASSERT_OK(manager->OpenRomOrProject(source_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "SaveAsConfirmation";
  project->filepath = (source_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kMutated = 0xA5;
  ASSERT_OK(rom->WriteByte(kPcOffset, kMutated));

  auto status = manager->SaveRomAs(target_path.string());
  EXPECT_EQ(status.code(), absl::StatusCode::kCancelled) << status;
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(source_path, kPcOffset), 0x00);
  EXPECT_FALSE(std::filesystem::exists(target_path));

  manager->ConfirmRomWrite();
  auto resumed = manager->ResumePendingRomSave();
  ASSERT_OK(resumed);

  EXPECT_EQ(ReadByteAt(source_path, kPcOffset), 0x00);
  EXPECT_EQ(ReadByteAt(target_path, kPcOffset), kMutated);
  EXPECT_EQ(rom->filename(), target_path.string());
}

TEST(EditorManagerRomWritePolicyTest, SaveRomAsCannotTargetProjectBuildOutput) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto dev_rom_path = MakeTempFilePath("yaze_save_as_policy_dev.sfc");
  const auto build_rom_path = MakeTempFilePath("yaze_save_as_policy_build.sfc");
  ScopedFileCleanup dev_cleanup{dev_rom_path};
  ScopedFileCleanup build_cleanup{build_rom_path};
  WriteTestRom(dev_rom_path, "YAZE DEV TARGET");
  WriteTestRom(build_rom_path, "YAZE BUILD OUT");

  ASSERT_OK(manager->OpenRomOrProject(dev_rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "SaveAsBuildOutputPolicy";
  project->filepath = (dev_rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_filename = dev_rom_path.filename().string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(project->hack_manifest.LoadFromString(absl::StrFormat(
      R"json({
        "manifest_version": 2,
        "hack_name": "Save As Build Output Policy",
        "build_pipeline": {
          "dev_rom": "%s",
          "patched_rom": "%s"
        }
      })json",
      dev_rom_path.filename().string(), build_rom_path.filename().string())));

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  constexpr uint32_t kPcOffset = 0x1234;
  ASSERT_OK(rom->WriteByte(kPcOffset, 0xA5));

  auto status = manager->SaveRomAs(build_rom_path.string());
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_EQ(ReadByteAt(dev_rom_path, kPcOffset), 0x00);
  EXPECT_EQ(ReadByteAt(build_rom_path, kPcOffset), 0x00);
  EXPECT_EQ(rom->filename(), dev_rom_path.string());
}

TEST(EditorManagerRomWritePolicyTest, SaveRomAsRefreshesLifecycleHashAndPath) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_path = MakeTempFilePath("yaze_save_as_hash_source.sfc");
  const auto target_path = MakeTempFilePath("yaze_save_as_hash_target.sfc");
  ScopedFileCleanup source_cleanup{source_path};
  ScopedFileCleanup target_cleanup{target_path};
  WriteTestRom(source_path);

  ASSERT_OK(manager->OpenRomOrProject(source_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "SaveAsLifecycleRefresh";
  project->filepath = (source_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_filename = source_path.string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  project->rom_metadata.expected_hash = manager->GetCurrentRomHash();
  const std::string expected_hash = project->rom_metadata.expected_hash;
  EXPECT_FALSE(manager->IsRomHashMismatch());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager->SaveRomAs(target_path.string()));

  EXPECT_EQ(rom->filename(), target_path.string());
  // Our Save As retains the canonical editing-source exemption, while the
  // baseline hash follows committed bytes and the project expectation stays put.
  EXPECT_FALSE(manager->IsRomHashMismatch());
  EXPECT_NE(manager->GetCurrentRomHash(), expected_hash);
  EXPECT_EQ(project->rom_metadata.expected_hash, expected_hash);
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(target_path.string()));
  EXPECT_EQ(manager->GetCurrentRomHash(),
            util::ComputeRomHash(reopened.data(), reopened.size()));
}

TEST(EditorManagerRomWritePolicyTest,
     FailedResumeConsumesHashConfirmationBypass) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_path = MakeTempFilePath("yaze_resume_failure_source.sfc");
  const auto target_path = MakeTempFilePath("yaze_resume_failure_target.sfc");
  ScopedFileCleanup source_cleanup{source_path};
  ScopedFileCleanup target_cleanup{target_path};
  WriteTestRom(source_path);

  ASSERT_OK(manager->OpenRomOrProject(source_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "ResumeFailureConsumesBypass";
  project->filepath = (source_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";
  project->hack_manifest.Clear();
  project->hack_manifest_file =
      (source_path.parent_path() / "missing-save-manifest.json").string();

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));

  EXPECT_TRUE(absl::IsCancelled(manager->SaveRomAs(target_path.string())));
  manager->ConfirmRomWrite();
  const auto failed_resume = manager->ResumePendingRomSave();
  EXPECT_EQ(failed_resume.code(), absl::StatusCode::kFailedPrecondition)
      << failed_resume;

  // Removing the downstream failure must not let the next, unrelated save
  // inherit the prior confirmation.
  project->hack_manifest_file.clear();
  const auto retry = manager->SaveRom();
  EXPECT_TRUE(absl::IsCancelled(retry)) << retry;
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadByteAt(source_path, 0x1234), 0x00);
  EXPECT_FALSE(std::filesystem::exists(target_path));
}

TEST(EditorManagerRomWritePolicyTest,
     EnabledPotScopeWithoutEditsDoesNotAddUnloadedRoomPrompt) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_path = MakeTempFilePath("yaze_prompt_cancel_source.sfc");
  const auto target_path = MakeTempFilePath("yaze_prompt_cancel_target.sfc");
  ScopedFileCleanup source_cleanup{source_path};
  ScopedFileCleanup target_cleanup{target_path};
  WriteTestRom(source_path);

  ASSERT_OK(manager->OpenRomOrProject(source_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kSavePotItems = true;
  ASSERT_NE(manager->GetCurrentEditorSet()->GetEditor(EditorType::kDungeon),
            nullptr);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "LaterPromptCancelConsumesBypass";
  project->filepath = (source_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));

  EXPECT_TRUE(absl::IsCancelled(manager->SaveRomAs(target_path.string())));
  manager->ConfirmRomWrite();
  ASSERT_OK(manager->ResumePendingRomSave());
  EXPECT_FALSE(manager->HasPendingPotItemSaveConfirmation());
  EXPECT_EQ(ReadByteAt(source_path, 0x1234), 0x00);
  EXPECT_EQ(ReadByteAt(target_path, 0x1234), 0xA5);
}

TEST(EditorManagerRomWritePolicyTest,
     PendingSaveAsCannotResumeAfterSessionSwitch) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto source_a = MakeTempFilePath("yaze_session_a.sfc");
  const auto source_b = MakeTempFilePath("yaze_session_b.sfc");
  const auto target_a = MakeTempFilePath("yaze_session_a_target.sfc");
  ScopedFileCleanup cleanup_a{source_a};
  ScopedFileCleanup cleanup_b{source_b};
  ScopedFileCleanup cleanup_target{target_a};
  WriteTestRom(source_a, "YAZE SESSION A");
  WriteTestRom(source_b, "YAZE SESSION B");

  ASSERT_OK(manager->OpenRomOrProject(source_a.string()));
  const size_t session_a = manager->GetCurrentSessionIndex();
  ASSERT_OK(manager->OpenRomOrProject(source_b.string()));
  const size_t session_b = manager->GetCurrentSessionIndex();
  const std::string session_b_hash = manager->GetCurrentRomHash();
  ASSERT_NE(session_a, session_b);

  manager->SwitchToSession(session_a);
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "PendingSaveSessionBinding";
  project->filepath = (source_a.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  EXPECT_TRUE(absl::IsCancelled(manager->SaveRomAs(target_a.string())));
  EXPECT_TRUE(manager->IsRomWriteConfirmPending());

  manager->SwitchToSession(session_b);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), session_b);
  EXPECT_EQ(manager->GetCurrentRomHash(), session_b_hash);

  // Simulate a stale confirmation callback after the session switch. It must
  // not serialize session B or write it to session A's Save As target.
  manager->ConfirmRomWrite();
  const auto stale_resume = manager->ResumePendingRomSave();
  EXPECT_EQ(stale_resume.code(), absl::StatusCode::kFailedPrecondition)
      << stale_resume;
  EXPECT_FALSE(std::filesystem::exists(target_a));
  EXPECT_EQ(ReadByteAt(source_a, 0x1234), 0x00);
  EXPECT_EQ(ReadByteAt(source_b, 0x1234), 0x00);
}

TEST(GraphicsSaveStoplossTest,
     CleanSaveDoesNotMaterializeTheLazyGraphicsEditor) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_path = MakeTempFilePath("yaze_clean_graphics_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteTestRom(rom_path, "CLEAN GRAPHICS SAVE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kGraphics), nullptr);
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kGraphics), nullptr);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kGraphics), nullptr);
}

TEST(EditorManagerRomWritePolicyTest,
     CleanSavePreservesContextBoundUnloadedOverworldEditor) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_path = MakeTempFilePath("yaze_clean_lazy_editor_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteTestRom(rom_path, "CLEAN LAZY EDITOR SAVE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* dungeon_editor = editor_set->GetEditor(EditorType::kDungeon);
  ASSERT_NE(dungeon_editor, nullptr);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kDungeon),
            dungeon_editor);
  // Project context binding may create the editor without loading its assets.
  auto* const overworld_editor = static_cast<OverworldEditor*>(
      editor_set->GetExistingEditor(EditorType::kOverworld));
  ASSERT_NE(overworld_editor, nullptr);
  EXPECT_FALSE(overworld_editor->overworld().is_loaded());
  const auto original_bytes = manager->GetCurrentRom()->vector();
  const auto original_hash = util::ComputeFileSha1Hex(rom_path.string());

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kDungeon),
            dungeon_editor);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kOverworld),
            overworld_editor);
  EXPECT_FALSE(overworld_editor->overworld().is_loaded());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), original_bytes);
  EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), original_hash);
}

TEST(EditorManagerRomWritePolicyTest,
     UnrelatedRomSaveAsSkipsContextBoundUnloadedOverworld) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  const auto source = MakeTempFilePath("yaze_unrelated_lazy_save_source.sfc");
  const auto destination =
      MakeTempFilePath("yaze_unrelated_lazy_save_copy.sfc");
  ScopedFileCleanup source_cleanup{source};
  ScopedFileCleanup destination_cleanup{destination};
  WriteTestRom(source, "UNRELATED LAZY SAVE");
  const auto source_hash = util::ComputeFileSha1Hex(source.string());
  ASSERT_OK(manager->OpenRomOrProject(source.string()));
  DisableRomWritesForTest();
  // Keep this unrelated save scope enabled. A context-only editor has no
  // loaded item model to publish, and must not try to read or write it.
  core::FeatureFlags::get().overworld.kSaveOverworldItems = true;
  auto* const editors = manager->GetCurrentEditorSet();
  ASSERT_NE(editors, nullptr);
  auto* const overworld = static_cast<OverworldEditor*>(
      editors->GetExistingEditor(EditorType::kOverworld));
  ASSERT_NE(overworld, nullptr);
  ASSERT_FALSE(overworld->overworld().is_loaded());
  auto* const rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x120, 0xA5));
  const auto edited = rom->vector();

  ASSERT_OK(manager->SaveRomAs(destination.string()));

  EXPECT_EQ(editors->GetExistingEditor(EditorType::kOverworld), overworld);
  EXPECT_FALSE(overworld->overworld().is_loaded());
  EXPECT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldItems);
  EXPECT_EQ(rom->vector(), edited);
  EXPECT_FALSE(rom->dirty());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(destination.string()));
  EXPECT_EQ(reopened.vector(), edited);
  EXPECT_EQ(util::ComputeFileSha1Hex(source.string()), source_hash);
}

TEST(GraphicsSaveStoplossTest,
     PendingSheetsBlockOrRollBackBeforeAnythingReachesDisk) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto rom_path = MakeTempFilePath("yaze_pending_graphics_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteTestRom(rom_path, "PENDING GRAPHICS");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, 0x20);
  ASSERT_TRUE(editor_set->HasPendingGraphicsChanges());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(rom->dirty());
  EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));

  manager->Quit();
  EXPECT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->CancelPendingUnsavedSessionAction();

  const bool screen_existed =
      editor_set->GetExistingEditor(EditorType::kScreen) != nullptr;
  const bool dungeon_existed =
      editor_set->GetExistingEditor(EditorType::kDungeon) != nullptr;
  const bool overworld_existed =
      editor_set->GetExistingEditor(EditorType::kOverworld) != nullptr;

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kPendingRomByte = 0xA5;
  ASSERT_OK(rom->WriteByte(kPcOffset, kPendingRomByte));

  // Disabled: blocked before any serializer runs. Enabled: the Graphics
  // editor joins the coordinated save, sheet 0x20 is not loaded, so its save
  // fails and the whole transaction rolls back. The Arena is process-global;
  // clear the sheet so an earlier test cannot leave it loaded.
  auto& arena_sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(0x20);
  ScopedGraphicsSheetRestore restore_sheet(&arena_sheet);
  arena_sheet = gfx::Bitmap();
  ASSERT_FALSE(arena_sheet.is_active());
  for (const bool graphics_scope_enabled : {false, true}) {
    core::FeatureFlags::get().kSaveGraphicsSheet = graphics_scope_enabled;
    const auto status = manager->SaveRom();

    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
    EXPECT_NE(std::string(status.message())
                  .find(graphics_scope_enabled
                            ? "Graphics save refused for sheet(s) 0x20"
                            : "graphics sheet edits are pending"),
              std::string::npos)
        << status;
    EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), 0x00);
    ASSERT_TRUE(rom->ReadByte(kPcOffset).ok());
    EXPECT_EQ(*rom->ReadByte(kPcOffset), kPendingRomByte);
    EXPECT_TRUE(editor_set->HasPendingGraphicsChanges());
  }

  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kScreen) != nullptr,
            screen_existed);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kDungeon) != nullptr,
            dungeon_existed);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kOverworld) != nullptr,
            overworld_existed);
}

TEST(GraphicsSaveStoplossTest,
     PaletteOnlyBindingReloadPreservesGroupAndGraphicsEditsWhenRemoved) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  auto fixture = test::BuildOracleGfxSheetTestRom();
  fixture.bytes.resize(0x240000, 0);
  const auto path = MakeTempFilePath("yaze_palette_only_reload.sfc");
  ScopedFileCleanup cleanup{path};
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(path.string()));
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  auto* project = manager->GetCurrentProject();
  project->rom_address_overrides.addresses = {
      {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, 0x22F900},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1}};
  session->project_context = *project;
  ASSERT_OK(manager->EnsureGameDataLoaded());
  ASSERT_EQ(session->game_data.palette_groups.overworld_aux.size(), 52);
  ASSERT_FALSE(session->HasPendingGfxGroupChanges());
  const auto original = session->game_data.main_blockset_ids[0][0];
  session->game_data.main_blockset_ids[0][0] ^= 1;
  ASSERT_TRUE(session->HasPendingGfxGroupChanges());
  const auto before = session->rom.vector();
  for (bool eager : {true, false}) {
    const auto status =
        eager ? ExpandedGraphicsLoadTestPeer::ReloadEager(*manager)
              : ExpandedGraphicsLoadTestPeer::ReloadLazy(*manager);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(session->game_data.main_blockset_ids[0][0], (original ^ 1));
    EXPECT_EQ(session->rom.vector(), before);
  }
  session->game_data.main_blockset_ids[0][0] = original;
  auto* graphics =
      session->editors.GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, 0x20);
  ASSERT_TRUE(session->editors.HasPendingGraphicsChanges());
  const auto revision = session->game_data.sheet_store.Revision(0x20);
  for (bool remove_binding : {false, true}) {
    if (remove_binding) {
      project->rom_address_overrides.addresses.clear();
      session->project_context = *project;
    }
    for (bool eager : {true, false}) {
      const auto status =
          eager ? ExpandedGraphicsLoadTestPeer::ReloadEager(*manager)
                : ExpandedGraphicsLoadTestPeer::ReloadLazy(*manager);
      EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
      EXPECT_TRUE(session->editors.HasPendingGraphicsChanges());
      EXPECT_EQ(session->game_data.sheet_store.Revision(0x20), revision);
      EXPECT_EQ(session->rom.vector(), before);
      ASSERT_TRUE(session->game_data.overworld_palette_layout);
      EXPECT_TRUE(
          session->game_data.overworld_palette_layout->has_aux_extension());
    }
  }
}

TEST(GraphicsSaveStoplossTest,
     ExpandedLayoutLoadsReadOnlyAndRefusesReloadAndSaveWithoutLosingEdits) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  const auto fixture = test::BuildOracleGfxSheetTestRom();
  const auto rom_path = MakeTempFilePath("yaze_expanded_read_only.sfc");
  const auto save_as = MakeTempFilePath("yaze_expanded_refused.sfc");
  ScopedFileCleanup cleanup{rom_path};
  ScopedFileCleanup target_cleanup{save_as};
  {
    std::ofstream out(rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  auto* project = manager->GetCurrentProject();
  project->rom_metadata.expected_hash.clear();
  project->rom_metadata.role = project::RomRole::kDev;
  project->workspace_settings.backup_on_save = false;
  ASSERT_OK(project->hack_manifest.LoadFromString(
      test::ExpandedGfxSheetTestManifest(session->rom)));
  session->project_context = *project;
  const auto baseline = *session->rom_baseline;
  const auto rom_before = session->rom.vector();
  const auto disk_hash = util::ComputeFileSha1Hex(rom_path.string());
  ASSERT_OK(manager->EnsureGameDataLoaded());
  ASSERT_TRUE(session->game_data.gfx_sheet_layout.has_value());
  EXPECT_EQ(session->game_data.diagnostics.sheets.size(), 255u);
  EXPECT_EQ(session->rom.vector(), rom_before);
  auto* graphics = manager->GetCurrentEditorSet()->GetEditorAs<GraphicsEditor>(
      EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  for (uint16_t id : {0x20, 0xFE}) {
    GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, id);
  }
  auto edited = std::vector<uint8_t>(4096, 3);
  ASSERT_OK(session->game_data.sheet_store.WriteSheet(0xFE, edited));
  session
      ->ReloadGraphicsDisplay();  // Rehydrate from decoded store, no ROM reload.
  const auto revision = session->game_data.sheet_store.Revision(0xFE);
  const auto pixels = session->game_data.graphics_buffer;
  auto* display = gfx::Arena::Get().mutable_gfx_sheet(0xFE);
  ASSERT_NE(display, nullptr);
  EXPECT_EQ(display->vector(), edited);
  session->ActivateGraphicsDisplay();
  EXPECT_EQ(gfx::Arena::Get().mutable_gfx_sheet(0xFE), display);
  EXPECT_EQ(graphics->PlanGraphicsSave().status().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ExpandedGraphicsLoadTestPeer::ReloadEager(*manager).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(session->game_data_loaded);
  EXPECT_TRUE(manager->GetCurrentEditorSet()->HasPendingGraphicsChanges());
  ASSERT_OK(session->rom.WriteByte(0x100, 0xA5));
  const auto dirty_rom = session->rom.vector();
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(manager->SaveRomAs(save_as.string()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(session->rom.vector(), dirty_rom);
  EXPECT_TRUE(session->rom.dirty());
  EXPECT_EQ(session->game_data.graphics_buffer, pixels);
  EXPECT_EQ(session->game_data.sheet_store.Revision(0xFE), revision);
  EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), disk_hash);
  EXPECT_FALSE(std::filesystem::exists(save_as));
  EXPECT_EQ(session->rom_baseline->hashes.sha1, baseline.hashes.sha1);
  EXPECT_EQ(session->rom_baseline->editing_source_path,
            baseline.editing_source_path);
}

}  // namespace
}  // namespace yaze::editor
