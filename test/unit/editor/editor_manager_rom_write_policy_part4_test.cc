#include "unit/editor/editor_manager_rom_write_policy_test_support.h"

namespace yaze::editor {
namespace {

using namespace rom_write_policy_test_support;

// These exercise the product lifecycle with strict hash gating. Serializer
// opt-outs isolate raw-byte edits; the screen-model test retains its existing
// save refusal. Every file and project context belongs to this fixture.
class SessionRomIdentityTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root = MakeTempFilePath("yaze_session_identity");
    ASSERT_TRUE(std::filesystem::create_directories(root));
    a = root / "A.sfc";
    b = root / "B.sfc";
    WriteScreenModelTestRom(a, "IDENTITY A");
    WriteScreenModelTestRom(b, "IDENTITY B");
    manager = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager, &renderer);
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_OK(manager->OpenRomOrProject(a.string()));
    StrictProject();
    ASSERT_OK(manager->OpenRomOrProject(b.string()));
    StrictProject();
    Switch(0);
  }

  void TearDown() override {
    manager.reset();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }

  void StrictProject() {
    DisableRomWritesForTest();
    core::FeatureFlags::get().kSaveAllPalettes = false;
    core::FeatureFlags::get().kSaveGfxGroups = false;
    auto* project = manager->GetCurrentProject();
    project->name = "Strict identity";
    project->filepath =
        (root /
         ("strict-" + std::to_string(manager->GetCurrentSessionId()) + ".yaze"))
            .string();
    // Explicitly avoid the editable-target exemption.
    project->rom_filename = (root / "different-edit-target.sfc").string();
    project->workspace_settings.backup_on_save = false;
    project->feature_flags = core::FeatureFlags::get();
    project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
    project->rom_metadata.expected_hash = manager->GetCurrentRomHash();
    ASSERT_FALSE(manager->IsRomHashMismatch());
  }

  void Switch(size_t index) {
    manager->SwitchToSession(index);
    if (manager->HasPendingUnsavedSessionAction()) {
      EXPECT_EQ(manager->GetPendingUnsavedSessionActionContinueLabel(),
                "Switch Without Saving");
      manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
    }
    ASSERT_EQ(manager->GetCurrentSessionIndex(), index);
  }

  RomSession* Session() {
    return manager->session_coordinator()->GetActiveRomSession();
  }

  void ExpectBaseline(const RomBaselineIdentity& baseline) {
    ASSERT_TRUE(Session()->rom_baseline.has_value());
    const auto& actual = *Session()->rom_baseline;
    EXPECT_EQ(actual.normalized_path, baseline.normalized_path);
    EXPECT_EQ(actual.editing_source_path, baseline.editing_source_path);
    EXPECT_EQ(actual.hashes.crc32, baseline.hashes.crc32);
    EXPECT_EQ(actual.hashes.legacy_crc32, baseline.hashes.legacy_crc32);
    EXPECT_EQ(actual.hashes.sha1, baseline.hashes.sha1);
    EXPECT_EQ(manager->GetCurrentRomHash(), baseline.hashes.crc32);
  }

  void CheckFailedRevertPreservesScreenModelAndUndo() {

    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kScreen));
    auto* screen = manager->GetCurrentEditorSet()->GetScreenEditor();
    ASSERT_NE(screen, nullptr);
    const auto baseline = *Session()->rom_baseline;
    const auto raw = manager->GetCurrentRom()->vector();
    const uint16_t before =
        ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen);
    ASSERT_NE(before, 0x0123);
    ScreenEditorSaveStoplossTestPeer::EditLoadedBossRoom(screen, 0x0123);
    ASSERT_TRUE(screen->HasPendingScreenChanges());
    ASSERT_TRUE(screen->CanUndo());
    const auto undo_description = screen->GetUndoDescription();
    EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);

    WriteTooSmallForAssetsTestRom(a);
    const auto disk_hash = util::ComputeFileSha1Hex(a.string());
    ASSERT_OK(manager->RevertRomToSaved());
    ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
    manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
    EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
    const auto* toast = manager->toast_manager()->GetPendingToast(
        manager->toast_manager()->pending_count() - 1);
    ASSERT_NE(toast, nullptr);
    EXPECT_EQ(toast->type, ToastType::kError);
    EXPECT_NE(toast->message.find("Revert failed:"), std::string::npos);
    EXPECT_NE(absl::AsciiStrToLower(toast->message).find("palette"),
              std::string::npos);
    ExpectBaseline(baseline);
    EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);
    EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), disk_hash);
    EXPECT_EQ(manager->GetCurrentEditorSet()->GetScreenEditor(), screen);
    EXPECT_TRUE(screen->HasPendingScreenChanges());
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
    EXPECT_EQ(screen->GetUndoDescription(), undo_description);
    ASSERT_TRUE(screen->CanUndo());
    ASSERT_OK(screen->Undo());
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), before);
    ASSERT_OK(screen->Redo());
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
  }

  FeatureFlagsGuard flags;
  ScopedImGuiContext imgui;
  gfx::NullRenderer renderer;
  std::unique_ptr<EditorManager> manager;
  std::filesystem::path root, a, b;
};

TEST_F(SessionRomIdentityTest, SwitchedRawEditSavesAndFreshReopens) {
  const auto baseline = *Session()->rom_baseline;
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto bytes = manager->GetCurrentRom()->vector();
  Switch(1);
  Switch(0);
  ExpectBaseline(baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  ASSERT_OK(manager->SaveRom());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(a.string()));
  EXPECT_EQ(reopened.vector(), bytes);
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(manager->GetCurrentRomHash(),
            util::ComputeRomHash(reopened.data(), reopened.size()));
  EXPECT_EQ(Session()->rom_baseline->normalized_path, a.string());
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);
}

TEST_F(SessionRomIdentityTest, SwitchedRawEditSaveAsRebindsOnlyAfterCommit) {
  const auto baseline = *Session()->rom_baseline;
  const auto source_hash = util::ComputeFileSha1Hex(a.string());
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto bytes = manager->GetCurrentRom()->vector();
  Switch(1);
  Switch(0);
  ExpectBaseline(baseline);
  const auto destination = root / "saved.sfc";
  ASSERT_OK(manager->SaveRomAs(destination.string()));
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(destination.string()));
  EXPECT_EQ(reopened.vector(), bytes);
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), source_hash);
  const auto committed = *Session()->rom_baseline;
  EXPECT_EQ(committed.normalized_path, destination.string());
  EXPECT_EQ(committed.hashes.crc32,
            util::ComputeRomHash(reopened.data(), reopened.size()));
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);
  // The committed identity must survive another edit/activation unchanged.
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1235, 0x72));
  Switch(1);
  Switch(0);
  ExpectBaseline(committed);
}

TEST_F(SessionRomIdentityTest,
       EditableSaveAsRetainsSourceAcrossFailureSwitchAndRepeatedSaves) {
  auto* project = manager->GetCurrentProject();
  project->rom_filename = a.string();
  project->build_target = (root / "patched.sfc").string();
  const auto expected_hash = project->rom_metadata.expected_hash;
  const auto project_path = project->filepath;
  const auto source_hash = util::ComputeFileSha1Hex(a.string());
  const auto first = root / "first.sfc";
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager->SaveRomAs(first.string()));
  const auto committed = *Session()->rom_baseline;
  EXPECT_EQ(committed.normalized_path, first.string());
  EXPECT_EQ(committed.editing_source_path, a.string());
  EXPECT_FALSE(manager->IsRomHashMismatch());
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1235, 0x72));
  const auto pending = manager->GetCurrentRom()->vector();
  const auto first_hash = util::ComputeFileSha1Hex(first.string());
  const auto second = root / "second.sfc";
  {
    test::ScopedRomStagingFailure fault;
    const auto failed = manager->SaveRomAs(second.string());
    EXPECT_FALSE(failed.ok());
    EXPECT_NE(failed.message().find("staging failure injected for testing"),
              absl::string_view::npos)
        << failed;
  }
  ExpectBaseline(committed);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), pending);
  EXPECT_TRUE(manager->GetCurrentRom()->dirty());
  EXPECT_FALSE(std::filesystem::exists(second));
  EXPECT_EQ(util::ComputeFileSha1Hex(first.string()), first_hash);
  Switch(1);
  EXPECT_EQ(Session()->rom_baseline->editing_source_path, b.string());
  Switch(0);
  ExpectBaseline(committed);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  ASSERT_OK(manager->SaveRomAs(second.string()));
  EXPECT_EQ(Session()->rom_baseline->editing_source_path, a.string());
  EXPECT_EQ(Session()->rom_baseline->normalized_path, second.string());
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1236, 0x31));
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(second, 0x1236), 0x31);
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), source_hash);
  EXPECT_EQ(project->rom_metadata.expected_hash, expected_hash);
  EXPECT_EQ(project->filepath, project_path);

  // The session's own Save As does not authorize writing a build output.
  const auto saved = *Session()->rom_baseline;
  const auto blocked = manager->SaveRomAs(project->build_target);
  EXPECT_EQ(blocked.code(), absl::StatusCode::kPermissionDenied) << blocked;
  EXPECT_NE(blocked.message().find("build output"), absl::string_view::npos);
  EXPECT_FALSE(std::filesystem::exists(project->build_target));
  ExpectBaseline(saved);
  // Changing the configured editable target also removes this exemption.
  project->rom_filename = (root / "different-edit-target.sfc").string();
  EXPECT_TRUE(manager->IsRomHashMismatch());
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  ExpectBaseline(saved);
}

TEST_F(SessionRomIdentityTest,
       HashMatchedForeignSaveDoesNotAcquireEditableSource) {
  // StrictProject deliberately configures a different editable target. A hash
  // match permits the first save but must not turn it into a trusted lineage.
  const auto expected_hash =
      manager->GetCurrentProject()->rom_metadata.expected_hash;
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto first = root / "foreign-copy.sfc";
  ASSERT_OK(manager->SaveRomAs(first.string()));
  EXPECT_TRUE(manager->IsRomHashMismatch());
  const auto saved = *Session()->rom_baseline;
  const auto disk_hash = util::ComputeFileSha1Hex(first.string());
  const auto second = root / "refused-copy.sfc";
  EXPECT_EQ(manager->SaveRomAs(second.string()).code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_FALSE(std::filesystem::exists(second));
  EXPECT_EQ(util::ComputeFileSha1Hex(first.string()), disk_hash);
  ExpectBaseline(saved);
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            expected_hash);
}

TEST_F(SessionRomIdentityTest, ReloadingSavedCopyResetsEditableSource) {
  ASSERT_OK(manager->EnsureGameDataLoaded());
  manager->GetCurrentProject()->rom_filename = a.string();
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto destination = root / "saved-copy.sfc";
  ASSERT_OK(manager->SaveRomAs(destination.string()));
  EXPECT_EQ(Session()->rom_baseline->editing_source_path, a.string());
  const auto saved = *Session()->rom_baseline;
  // Failed external replacement preserves our own committed lineage.
  WriteTooSmallForAssetsTestRom(destination);
  EXPECT_FALSE(manager->RevertRomToSaved().ok());
  ExpectBaseline(saved);
  // Once different disk bytes are loaded successfully, their source is the
  // replacement file, not the original editable target.
  WriteScreenModelTestRom(destination, "EXTERNAL REPLACEMENT");
  ASSERT_OK(manager->RevertRomToSaved());
  EXPECT_EQ(Session()->rom_baseline->editing_source_path, destination.string());
  EXPECT_TRUE(manager->IsRomHashMismatch());
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
}

TEST_F(SessionRomIdentityTest, TwoDirtySessionsKeepTheirOwnPolicyAndIdentity) {
  auto* a_rom = manager->GetCurrentRom();
  const auto a_baseline = *Session()->rom_baseline;
  ASSERT_OK(a_rom->WriteByte(0x1234, 0xA5));
  Switch(1);
  auto* b_rom = manager->GetCurrentRom();
  const auto b_baseline = *Session()->rom_baseline;
  ASSERT_NE(a_baseline.hashes.crc32, b_baseline.hashes.crc32);
  ASSERT_OK(b_rom->WriteByte(0x1234, 0x72));
  for (int repeat = 0; repeat < 2; ++repeat) {
    Switch(0);
    ExpectBaseline(a_baseline);
    EXPECT_FALSE(manager->IsRomHashMismatch());
    EXPECT_TRUE(a_rom->dirty());
    EXPECT_EQ(a_rom->vector()[0x1234], 0xA5);
    Switch(1);
    ExpectBaseline(b_baseline);
    EXPECT_FALSE(manager->IsRomHashMismatch());
    EXPECT_TRUE(b_rom->dirty());
    EXPECT_EQ(b_rom->vector()[0x1234], 0x72);
  }
  // The pointer-selection entry point is activation too, including same ROM.
  ASSERT_OK(manager->SetCurrentRom(a_rom));
  ExpectBaseline(a_baseline);
  ASSERT_OK(manager->SetCurrentRom(a_rom));
  ExpectBaseline(a_baseline);
  // The frame loop visits both sessions through transient activation.
  ImGui::NewFrame();
  manager->session_coordinator()->UpdateSessions();
  ImGui::Render();
  EXPECT_EQ(manager->GetCurrentRom(), a_rom);
  ExpectBaseline(a_baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  EXPECT_EQ(ReadByteAt(a, 0x1234), 0);
  EXPECT_EQ(ReadByteAt(b, 0x1234), 0);
}

TEST_F(SessionRomIdentityTest, FailedSaveAsKeepsBaselineAndPendingRawBytes) {
  const auto baseline = *Session()->rom_baseline;
  const auto disk_hash = util::ComputeFileSha1Hex(a.string());
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto bytes = manager->GetCurrentRom()->vector();
  Switch(1);
  Switch(0);
  const auto parent_file = root / "not-a-directory";
  std::ofstream(parent_file) << "PRESERVE";
  const auto destination_hash = util::ComputeFileSha1Hex(parent_file.string());
  const auto status = manager->SaveRomAs((parent_file / "fail.sfc").string());
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_NE(
      std::string(status.message()).find("Could not create temp ROM file"),
      std::string::npos)
      << status;
  ExpectBaseline(baseline);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  EXPECT_TRUE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(manager->GetCurrentRom()->filename(), a.string());
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), disk_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(parent_file.string()), destination_hash);
}

TEST_F(SessionRomIdentityTest, FailedRevertRestoresDirtyBytesAndPriorBaseline) {
  ASSERT_OK(manager->EnsureGameDataLoaded());
  const auto baseline = *Session()->rom_baseline;
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto bytes = manager->GetCurrentRom()->vector();
  const auto id = manager->GetCurrentSessionId();
  // Pass file loading, then fail shared-asset validation on the palette table.
  WriteTooSmallForAssetsTestRom(a);
  const auto external_disk_hash = util::ComputeFileSha1Hex(a.string());
  ASSERT_OK(manager->RevertRomToSaved());
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  const auto* toast = manager->toast_manager()->GetPendingToast(
      manager->toast_manager()->pending_count() - 1);
  ASSERT_NE(toast, nullptr);
  EXPECT_EQ(toast->type, ToastType::kError);
  EXPECT_NE(toast->message.find("Revert failed:"), std::string::npos);
  EXPECT_NE(absl::AsciiStrToLower(toast->message).find("palette"),
            std::string::npos);
  EXPECT_EQ(manager->GetCurrentSessionId(), id);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  EXPECT_TRUE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(manager->GetCurrentRom()->filename(), a.string());
  EXPECT_TRUE(Session()->game_data_loaded);
  ExpectBaseline(baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), external_disk_hash);
  Switch(1);
  Switch(0);
  ExpectBaseline(baseline);
}

TEST_F(SessionRomIdentityTest, FailedRevertPreservesScreenModelAndUndo) {
  CheckFailedRevertPreservesScreenModelAndUndo();
}

TEST_F(SessionRomIdentityTest,
       FailedFullLoadRevertPreservesScreenModelAndUndo) {
  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  CheckFailedRevertPreservesScreenModelAndUndo();
}

TEST_F(SessionRomIdentityTest,
       SuccessfulRevertAndSwapCaptureReplacementIdentity) {
  const auto baseline = *Session()->rom_baseline;
  WriteByteAt(a, 0x2000, 0x5A);
  ASSERT_OK(manager->RevertRomToSaved());
  EXPECT_NE(manager->GetCurrentRomHash(), baseline.hashes.crc32);
  EXPECT_EQ(manager->GetCurrentRomHash(),
            util::ComputeRomHash(manager->GetCurrentRom()->data(),
                                 manager->GetCurrentRom()->size()));
  const auto replacement = *Session()->rom_baseline;
  EXPECT_EQ(replacement.normalized_path, a.string());
  EXPECT_EQ(replacement.editing_source_path, a.string());
  Switch(1);
  Switch(0);
  ExpectBaseline(replacement);
  // Capturing does not silently rewrite the project's expected hash.
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);

  const auto replacement_file = root / "replacement.sfc";
  WriteScreenModelTestRom(replacement_file, "REBOUND IDENTITY");
  const auto source_hash = util::ComputeFileSha1Hex(a.string());
  ASSERT_OK(manager->SwapProjectRom(replacement_file.string()));
  const auto rebound = *Session()->rom_baseline;
  EXPECT_EQ(rebound.normalized_path, replacement_file.string());
  EXPECT_EQ(rebound.editing_source_path, replacement_file.string());
  EXPECT_EQ(rebound.hashes.crc32,
            util::ComputeRomHash(manager->GetCurrentRom()->data(),
                                 manager->GetCurrentRom()->size()));
  EXPECT_NE(rebound.hashes.crc32, replacement.hashes.crc32);
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), source_hash);
  Switch(1);
  Switch(0);
  ExpectBaseline(rebound);
}

TEST_F(SessionRomIdentityTest,
       CloseToDirtySurvivorAndEmptyDuplicateClearIdentity) {
  const auto baseline = *Session()->rom_baseline;
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  Switch(1);
  manager->CloseCurrentSession();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
  ExpectBaseline(baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  manager->DuplicateCurrentSession();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  ASSERT_EQ(manager->GetCurrentSessionIndex(), 1u);
  EXPECT_FALSE(Session()->rom.is_loaded());
  EXPECT_FALSE(Session()->rom_baseline.has_value());
  EXPECT_TRUE(manager->GetCurrentRomHash().empty());
  manager->CloseCurrentSession();
  ExpectBaseline(baseline);
  manager->CloseRom();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(manager->GetCurrentRomHash().empty());
  manager->CreateNewSession();
  ASSERT_NE(Session(), nullptr);
  EXPECT_FALSE(Session()->rom_baseline.has_value());
  EXPECT_TRUE(manager->GetCurrentRomHash().empty());
}

TEST_F(SessionRomIdentityTest,
       ModelOnlyEditAndUndoSurviveSwitchAndSaveRefusal) {
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* screen = manager->GetCurrentEditorSet()->GetScreenEditor();
  ASSERT_NE(screen, nullptr);
  // Load a valid model before injecting the unsupported Save layout.
  ASSERT_FALSE(manager->GetCurrentRom()->dirty());
  ASSERT_OK(
      manager->GetCurrentRom()->WriteByte(zelda3::kDungeonMapExpCheck, 0xEA));
  // Fault setup must not turn this model-only scenario into raw ROM work.
  manager->GetCurrentRom()->ClearDirty();
  ASSERT_FALSE(manager->GetCurrentRom()->dirty());
  const auto baseline = *Session()->rom_baseline;
  const auto raw = manager->GetCurrentRom()->vector();
  const uint16_t before =
      ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen);
  ASSERT_NE(before, 0x0123);
  ScreenEditorSaveStoplossTestPeer::EditLoadedBossRoom(screen, 0x0123);
  ASSERT_TRUE(screen->HasPendingScreenChanges());
  ASSERT_TRUE(screen->CanUndo());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);
  core::FeatureFlags::get().kSaveDungeonMaps = true;
  Switch(1);
  Switch(0);
  EXPECT_EQ(manager->GetCurrentEditorSet()->GetScreenEditor(), screen);
  ExpectBaseline(baseline);
  EXPECT_FALSE(manager->IsRomHashMismatch());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
  ASSERT_OK(screen->Undo());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), before);
  ASSERT_OK(screen->Redo());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
  const auto undo_description = screen->GetUndoDescription();
  // This identity fixture has an unsupported map-layout marker. The failed
  // product save must preserve its edited model and history after switching.
  const auto destination = root / "model-refused.sfc";
  const auto source_hash = util::ComputeFileSha1Hex(a.string());
  const auto failed = manager->SaveRomAs(destination.string());
  EXPECT_EQ(failed.code(), absl::StatusCode::kFailedPrecondition) << failed;
  EXPECT_NE(std::string(failed.message()).find("Unsupported dungeon map"),
            std::string::npos);
  ExpectBaseline(baseline);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), raw);
  EXPECT_TRUE(screen->HasPendingScreenChanges());
  EXPECT_TRUE(screen->CanUndo());
  EXPECT_EQ(screen->GetUndoDescription(), undo_description);
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedBossRoom(screen), 0x0123);
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), source_hash);
  EXPECT_EQ(Session()->rom_baseline->normalized_path, a.string());
  EXPECT_EQ(manager->GetCurrentProject()->rom_metadata.expected_hash,
            baseline.hashes.crc32);
}

// Real coordinator activation with loaded ROMs, not manual Arena owner changes.
class GraphicsSessionActivationTest : public SessionRomIdentityTest {
 protected:
  void SetUp() override {
    SessionRomIdentityTest::SetUp();
    for (size_t i = 0; i < 2; ++i) {
      Switch(i);
      ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
      sessions[i] = Session();
      graphics[i] = manager->GetCurrentEditorSet()->GetEditorAs<GraphicsEditor>(
          EditorType::kGraphics);
      ASSERT_NE(graphics[i], nullptr);
      ASSERT_TRUE(Session()->game_data.sheet_store.HasSheet(0));
      // Distinct fixture colors make cross-session contamination observable.
      Session()->game_data.palette_groups.overworld_main.SetColor(
          0, 0, gfx::SnesColor(uint16_t(i == 0 ? 0x001F : 0x03E0)));
      *graphics[i]->active() = false;
    }
    Switch(0);
  }

  GraphicsEditorState& State(size_t i) {
    return GraphicsEditorSaveStoplossTestPeer::State(graphics[i]);
  }
  RomSession* sessions[2]{};
  GraphicsEditor* graphics[2]{};
};

TEST_F(GraphicsSessionActivationTest, SwitchPreservesPixelsPaletteAndUndo) {
  auto& arena = gfx::Arena::Get();
  ASSERT_EQ(arena.gfx_sheets_owner(), &sessions[0]->game_data);
  auto* sheet_a = arena.mutable_gfx_sheet(0);
  const auto original_a = sheet_a->vector();
  const auto rom_a = sessions[0]->rom.vector();
  const auto rom_b = sessions[1]->rom.vector();
  const auto baseline = *sessions[0]->rom_baseline;
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics[0], 3));
  ASSERT_OK(SetGraphicsPreviewPalette(State(0), 0,
                                      GraphicsPaletteSelection{"ow_main"}));
  Switch(1);
  ASSERT_EQ(arena.gfx_sheets_owner(), &sessions[1]->game_data);
  auto* sheet_b = arena.mutable_gfx_sheet(0);
  EXPECT_NE(sheet_a, sheet_b);
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics[1], 5));
  ASSERT_OK(SetGraphicsPreviewPalette(State(1), 0,
                                      GraphicsPaletteSelection{"ow_main"}));
  for (int repeat = 0; repeat < 3; ++repeat) {
    Switch(0);
    EXPECT_EQ(arena.mutable_gfx_sheet(0), sheet_a);
    EXPECT_EQ(sheet_a->vector()[0], 3);
    const auto* colors = platform::GetSurfacePalette(sheet_a->surface());
    ASSERT_NE(colors, nullptr);
    EXPECT_EQ(colors->colors[1].r, 255);
    EXPECT_EQ(colors->colors[1].g, 0);
    ASSERT_NE(State(0).PreviewPalette(0), nullptr);
    EXPECT_EQ(State(0).PreviewPalette(0)->group, "ow_main");
    ExpectBaseline(baseline);
    ASSERT_OK(graphics[0]->Undo());
    EXPECT_EQ(sheet_a->vector(), original_a);
    ASSERT_OK(graphics[0]->Redo());
    EXPECT_EQ(sheet_a->vector()[0], 3);
    Switch(1);
    EXPECT_EQ(arena.mutable_gfx_sheet(0), sheet_b);
    EXPECT_EQ(sheet_b->vector()[0], 5);
    colors = platform::GetSurfacePalette(sheet_b->surface());
    ASSERT_NE(colors, nullptr);
    EXPECT_EQ(colors->colors[1].g, 255);
    EXPECT_EQ(colors->colors[1].r, 0);
    EXPECT_TRUE(graphics[1]->CanUndo());
  }
  EXPECT_EQ(sessions[0]->game_data.sheet_store.Sheet(0)[0], 3);
  EXPECT_EQ(sessions[1]->game_data.sheet_store.Sheet(0)[0], 5);
  EXPECT_TRUE(graphics[0]->HasPendingGraphicsChanges());
  EXPECT_TRUE(graphics[1]->HasPendingGraphicsChanges());
  EXPECT_EQ(sessions[0]->rom.vector(), rom_a);
  EXPECT_EQ(sessions[1]->rom.vector(), rom_b);
}

TEST_F(GraphicsSessionActivationTest, FrameSwitchesAndCloseKeepCacheOwnership) {
  auto& arena = gfx::Arena::Get();
  auto* sheet_a = arena.mutable_gfx_sheet(0);
  Switch(1);
  auto* sheet_b = arena.mutable_gfx_sheet(0);
  ASSERT_NE(sheet_a, sheet_b);
  // Both queued commands must still address their own live bitmap after the
  // real frame loop visits B and restores A.
  arena.ClearTextureQueue();
  arena.NotifySheetModified(0);
  Switch(0);
  arena.NotifySheetModified(0);
  auto* events = ContentRegistry::Context::event_bus();
  ASSERT_NE(events, nullptr);
  std::vector<size_t> visits;
  const auto observer = events->Subscribe<SessionSwitchedEvent>(
      [&](const SessionSwitchedEvent& event) {
        if (!event.transient)
          return;
        visits.push_back(event.new_index);
        EXPECT_EQ(arena.gfx_sheets_owner(), &event.session->game_data);
        EXPECT_EQ(arena.mutable_gfx_sheet(0),
                  event.new_index == 0 ? sheet_a : sheet_b);
      });
  ImGui::NewFrame();
  manager->session_coordinator()->UpdateSessions();
  ImGui::Render();
  events->Unsubscribe(observer);
  EXPECT_EQ(visits, (std::vector<size_t>{1, 0}));
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0);
  EXPECT_EQ(arena.gfx_sheets_owner(), &sessions[0]->game_data);
  EXPECT_EQ(arena.mutable_gfx_sheet(0), sheet_a);
  EXPECT_TRUE(arena.HasPendingTextureCommand(
      gfx::Arena::TextureCommandType::CREATE, sheet_a));
  EXPECT_TRUE(arena.HasPendingTextureCommand(
      gfx::Arena::TextureCommandType::CREATE, sheet_b));
  manager->session_coordinator()->CloseSessionAllowingEmpty(1);
  EXPECT_EQ(arena.gfx_sheets_owner(), &sessions[0]->game_data);
  EXPECT_EQ(arena.texture_command_queue_size(), 1);
  manager->session_coordinator()->CloseSessionAllowingEmpty(0);
  EXPECT_EQ(arena.gfx_sheets_owner(), nullptr);
  EXPECT_EQ(arena.texture_command_queue_size(), 0);
}

TEST_F(GraphicsSessionActivationTest, QueuedUploadsKeepBothSessionsAlive) {
  class RecordingRenderer : public gfx::NullRenderer {
   public:
    gfx::TextureHandle CreateTexture(int, int) override {
      return reinterpret_cast<gfx::TextureHandle>(++next);
    }
    void UpdateTexture(gfx::TextureHandle texture,
                       const gfx::Bitmap& bitmap) override {
      uploads[texture] = bitmap.vector()[0];
    }
    void DestroyTexture(gfx::TextureHandle texture) override {
      destroyed.push_back(texture);
    }
    uintptr_t next = 0;
    std::map<gfx::TextureHandle, uint8_t> uploads;
    std::vector<gfx::TextureHandle> destroyed;
  } recorder;
  auto& arena = gfx::Arena::Get();
  // Limit this renderer trace to our two explicitly requested sheets.
  arena.ClearTextureQueue();
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics[0], 3));
  auto* sheet_a = arena.mutable_gfx_sheet(0);
  Switch(1);
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics[1], 5));
  auto* sheet_b = arena.mutable_gfx_sheet(0);
  Switch(0);
  arena.ProcessTextureQueue(&recorder);
  const auto texture_a = sheet_a->texture();
  const auto texture_b = sheet_b->texture();
  EXPECT_NE(texture_a, nullptr);
  EXPECT_NE(texture_b, nullptr);
  EXPECT_NE(texture_a, texture_b);
  EXPECT_EQ(recorder.uploads[texture_a], 3);
  EXPECT_EQ(recorder.uploads[texture_b], 5);
  EXPECT_TRUE(recorder.destroyed.empty());
  Switch(1);
  EXPECT_EQ(arena.mutable_gfx_sheet(0)->texture(), texture_b);
  Switch(0);
  EXPECT_EQ(arena.mutable_gfx_sheet(0)->texture(), texture_a);
  manager->session_coordinator()->CloseSessionAllowingEmpty(1);
  // Texture retirement is deferred until the frame has finished drawing.
  EXPECT_TRUE(recorder.destroyed.empty());
  arena.DrainRetiredBitmaps(&recorder);
  EXPECT_EQ(recorder.destroyed, (std::vector<gfx::TextureHandle>{texture_b}));
  manager->session_coordinator()->CloseSessionAllowingEmpty(0);
  arena.DrainRetiredBitmaps(&recorder);
  EXPECT_EQ(recorder.destroyed,
            (std::vector<gfx::TextureHandle>{texture_b, texture_a}));
  EXPECT_EQ(arena.gfx_sheets_owner(), nullptr);
}

// Exercise the registered workspace and real ImGui inputs on disposable ROMs.
class PaletteWorkspaceTest : public SessionRomIdentityTest {
 protected:
  void SetUp() override {
    SessionRomIdentityTest::SetUp();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1440, 1000);
    io.DeltaTime = 1.0f / 60;
    io.ConfigInputTrickleEventQueue = false;
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
    palette = manager->GetCurrentEditorSet()->GetEditorAs<PaletteEditor>(
        EditorType::kPalette);
    ASSERT_NE(palette, nullptr);
    workspace =
        manager->window_manager().GetWindowContent(0, "palette.control_panel");
    ASSERT_NE(workspace, nullptr);
    // Ordinary navigation should not open comparison windows.
    for (const char* id :
         {"palette.ow_main", "palette.ow_animated", "palette.dungeon_main"})
      manager->window_manager().CloseWindow(0, id);
    Frame();
    Frame();
  }
  void TearDown() override {
    gui::WidgetIdRegistry::Instance().Clear();
    SessionRomIdentityTest::TearDown();
  }
  void Frame(float width = 1000) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    if (visit_sessions_)
      manager->session_coordinator()->UpdateSessions();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, 820), ImGuiCond_Always);
    ImGui::Begin("PaletteWorkspaceTestHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    workspace->Draw(nullptr);
    ImGui::End();
    ImGui::Render();
  }
  std::optional<gui::WidgetIdRegistry::WidgetInfo> Widget(const char* name) {
    for (const auto& [path, item] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets())
      if (item.label == gui::WidgetIdRegistry::NormalizeLabel(name))
        return item;
    return std::nullopt;
  }
  void Click(const char* name, float width = 1000) {
    const auto item = Widget(name);
    ASSERT_TRUE(item) << name;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((item->bounds.min_x + item->bounds.max_x) / 2,
                        (item->bounds.min_y + item->bounds.max_y) / 2);
    Frame(width);
    io.AddMouseButtonEvent(0, true);
    Frame(width);
    io.AddMouseButtonEvent(0, false);
    Frame(width);
    Frame(width);
  }
  void EnterColor(const char* value) {
    Click("SNES color");
    auto& io = ImGui::GetIO();
    // AddKeyEvent takes physical modifiers; ImGui swaps Command internally.
    const ImGuiKey command =
        io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(command, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    Frame();
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(command, false);
    Frame();
    io.AddInputCharactersUTF8(value);
    Frame();
    io.AddKeyEvent(ImGuiKey_Enter, true);
    Frame();
    io.AddKeyEvent(ImGuiKey_Enter, false);
    Frame();
    Frame();
  }
  // Hit the rendered hue wheel, then move it across multiple actual frames.
  void MoveOnWheel(float angle) {
    const auto item = Widget("Palette color picker");
    ASSERT_TRUE(item);
    const float width = ImGui::GetFontSize() * 19;
    const float bar = ImGui::GetFrameHeight();
    const float size = width - bar - ImGui::GetStyle().ItemInnerSpacing.x;
    const ImVec2 center(item->bounds.min_x + (size + bar) * 0.5f,
                        item->bounds.min_y + size * 0.5f);
    ImGui::GetIO().AddMousePosEvent(center.x + size * 0.46f * std::cos(angle),
                                    center.y + size * 0.46f * std::sin(angle));
    Frame();
  }
  void StartWheelDrag() {
    MoveOnWheel(0.5f);
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    Frame();
  }
  void ReleaseWheel() {
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    Frame();
    Frame();
  }
  std::optional<ImU32> SwatchColor(const char* name) {
    auto item = Widget(name);
    if (!item)
      return std::nullopt;
    auto* window = ImGui::FindWindowByName(item->window_name.c_str());
    if (!window)
      return std::nullopt;
    const ImVec2 point(item->bounds.min_x + 7, item->bounds.min_y + 7);
    const auto& draw = *window->DrawList;
    std::optional<ImU32> result;
    for (const auto& cmd : draw.CmdBuffer) {
      for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
        const auto& a =
            draw.VtxBuffer[cmd.VtxOffset + draw.IdxBuffer[cmd.IdxOffset + i]];
        const auto& b = draw.VtxBuffer[cmd.VtxOffset +
                                       draw.IdxBuffer[cmd.IdxOffset + i + 1]];
        const auto& c = draw.VtxBuffer[cmd.VtxOffset +
                                       draw.IdxBuffer[cmd.IdxOffset + i + 2]];
        if (a.col == b.col && b.col == c.col &&
            ImTriangleContainsPoint(a.pos, b.pos, c.pos, point))
          result = a.col;
      }
    }
    return result;
  }
  bool visit_sessions_ = false;
  PaletteEditor* palette = nullptr;
  WindowContent* workspace = nullptr;
};

TEST_F(PaletteWorkspaceTest, NavigationFitsAndDoesNotMultiplyWindows) {
  const auto before = manager->GetCurrentRom()->vector();
  Click("Dungeon Main");
  EXPECT_FALSE(
      manager->window_manager().IsWindowOpen(0, "palette.dungeon_main"));
  auto* panel = dynamic_cast<DungeonMainPalettePanel*>(
      manager->window_manager().GetWindowContent(0, "palette.dungeon_main"));
  ASSERT_NE(panel, nullptr);
  for (float width : {720.f, 1000.f, 1280.f}) {
    Frame(width);
    Frame(width);
    Click("Palette color 14", width);
    EXPECT_EQ(panel->GetSelectedColorIndex(), 14);
    auto cell = Widget("Palette color 14");
    ASSERT_TRUE(cell);
    EXPECT_LT(cell->bounds.max_x, width + 10);
    for (auto* win : ImGui::GetCurrentContext()->Windows)
      if (win->Active && std::string(win->Name).find(
                             "PaletteWorkspaceTestHost") != std::string::npos)
        EXPECT_LE(win->ScrollMax.x, 0.f) << win->Name;
  }
  palette->JumpToPalette("dungeon_main", 2);
  Frame();
  Frame();
  EXPECT_EQ(panel->GetSelectedPaletteIndex(), 2);
  EXPECT_EQ(panel->GetSelectedColorIndex(), -1);
  EXPECT_FALSE(
      manager->window_manager().IsWindowOpen(0, "palette.dungeon_main"));
  Click("Open comparison window");
  EXPECT_TRUE(
      manager->window_manager().IsWindowOpen(0, "palette.dungeon_main"));
  EXPECT_EQ(manager->GetCurrentRom()->vector(), before);
  const auto preset = LayoutPresets::GetDefaultPreset(EditorType::kPalette);
  EXPECT_EQ(preset.default_visible_panels,
            (std::vector<std::string>{"palette.control_panel"}));
}

TEST_F(PaletteWorkspaceTest, ColorInputUndoAndOriginalUseTheSameModel) {
  Click("Dungeon Main");
  Click("Palette color 3");
  auto& pm = gfx::PaletteManager::Get();
  const auto original = pm.GetColor("dungeon_main", 0, 3);
  const auto bytes = manager->GetCurrentRom()->vector();
  EnterColor("001F");
  ASSERT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  EXPECT_EQ(pm.GetOriginalColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_EQ(SwatchColor("Current palette color"),
            ImGui::GetColorU32(
                gui::ConvertSnesColorToImVec4(gfx::SnesColor(0x001F))));
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_EQ(SwatchColor("Current palette color"),
            ImGui::GetColorU32(gui::ConvertSnesColorToImVec4(original)));
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  Click("Restore original palette color");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  EnterColor("FFFF");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
}

TEST_F(PaletteWorkspaceTest, LegacyAuxiliaryNavigationUsesAllTwentyOneColors) {
  auto& pm = gfx::PaletteManager::Get();
  ASSERT_EQ(Session()->game_data.palette_groups.overworld_aux.size(), 20);
  Click("Overworld Auxiliary");
  ASSERT_TRUE(Widget("Palette record"));
  Click("Palette color 20");
  EnterColor("1234");
  EXPECT_EQ(pm.GetColor("ow_aux", 0, 20).snes(), 0x1234);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("ow_aux", 0, 20).snes(), 0);
  EXPECT_FALSE(manager->window_manager().IsWindowOpen(0, "palette.ow_aux"));
}

TEST_F(PaletteWorkspaceTest,
       BoundAuxiliaryRecordUsesNormalColorHistorySaveAndFreshReopen) {
  auto fixture = test::BuildOracleGfxSheetTestRom();
  fixture.bytes.resize(4 * 1024 * 1024, 0);
  const auto path = root / "bound-aux.sfc";
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(path.string()));
  StrictProject();
  auto* project = manager->GetCurrentProject();
  project->rom_address_overrides.addresses = {
      {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, 0x22F900},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1}};
  Session()->project_context = *project;
  ASSERT_OK(manager->EnsureGameDataLoaded());
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  palette = manager->GetCurrentEditorSet()->GetEditorAs<PaletteEditor>(
      EditorType::kPalette);
  ASSERT_NE(palette, nullptr);
  workspace = manager->window_manager().GetWindowContent(
      manager->GetCurrentSessionId(), "palette.control_panel");
  ASSERT_NE(workspace, nullptr);
  ASSERT_EQ(Session()->game_data.palette_groups.overworld_aux.size(), 52);
  Frame();
  Frame();
  Click("Overworld Auxiliary");
  palette->JumpToPalette("ow_aux", 21);
  Frame();
  Click("Palette color 20");
  auto& pm = gfx::PaletteManager::Get();
  const auto original = pm.GetColor("ow_aux", 21, 20).snes();
  EnterColor("1234");
  ASSERT_EQ(pm.GetColor("ow_aux", 21, 20).snes(), 0x1234);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("ow_aux", 21, 20).snes(), original);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("ow_aux", 21, 20).snes(), 0x1234);
  auto expected = manager->GetCurrentRom()->vector();
  constexpr uint32_t kColorPc = 0x22F900 + 42 + 40;
  expected[kColorPc] = 0x34;
  expected[kColorPc + 1] = 0x12;
  const auto layout = *Session()->game_data.overworld_palette_layout;
  core::FeatureFlags::get().kSaveAllPalettes = true;
  project->feature_flags = core::FeatureFlags::get();
  Click("Save ROM");
  ASSERT_FALSE(pm.HasUnsavedChanges());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(path.string()));
  EXPECT_EQ(reopened.vector(), expected);
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups, layout));
  ASSERT_EQ(groups.overworld_aux.size(), 52);
  EXPECT_EQ(groups.overworld_aux.palette_ref(21)[20].snes(), 0x1234);
}

TEST_F(PaletteWorkspaceTest,
       BoundMainAndAnimatedRecordsUseNormalColorHistorySaveAndFreshReopen) {
  auto fixture = test::BuildOracleGfxSheetTestRom();
  fixture.bytes.resize(4 * 1024 * 1024, 0);
  const auto path = root / "bound-main-anim.sfc";
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(path.string()));
  StrictProject();
  auto* project = manager->GetCurrentProject();
  project->rom_address_overrides.addresses = {
      {core::RomAddressKey::kOverworldMainPaletteExtensionPc, 0x22F400},
      {core::RomAddressKey::kOverworldMainPaletteExtensionCount, 16},
      {core::RomAddressKey::kOverworldMainPaletteExtensionAbi, 1},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, 0x22F900},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionPc, 0x22FE40},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionCount, 16},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionAbi, 1}};
  Session()->project_context = *project;
  ASSERT_OK(manager->EnsureGameDataLoaded());
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  palette = manager->GetCurrentEditorSet()->GetEditorAs<PaletteEditor>(
      EditorType::kPalette);
  ASSERT_NE(palette, nullptr);
  workspace = manager->window_manager().GetWindowContent(
      manager->GetCurrentSessionId(), "palette.control_panel");
  ASSERT_NE(workspace, nullptr);
  ASSERT_EQ(Session()->game_data.palette_groups.overworld_main.size(), 22);
  ASSERT_EQ(Session()->game_data.palette_groups.overworld_animated.size(), 30);

  auto& pm = gfx::PaletteManager::Get();
  Frame();
  Frame();
  Click("Overworld Main");
  palette->JumpToPalette("ow_main", 21);
  Frame();
  Click("Palette color 34");
  const auto main_orig = pm.GetColor("ow_main", 21, 34).snes();
  EnterColor("2345");
  ASSERT_EQ(pm.GetColor("ow_main", 21, 34).snes(), 0x2345);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("ow_main", 21, 34).snes(), main_orig);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("ow_main", 21, 34).snes(), 0x2345);

  Click("Overworld Animated");
  palette->JumpToPalette("ow_animated", 29);
  Frame();
  Click("Palette color 6");
  const auto anim_orig = pm.GetColor("ow_animated", 29, 6).snes();
  EnterColor("4567");
  ASSERT_EQ(pm.GetColor("ow_animated", 29, 6).snes(), 0x4567);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("ow_animated", 29, 6).snes(), anim_orig);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("ow_animated", 29, 6).snes(), 0x4567);

  auto expected = manager->GetCurrentRom()->vector();
  constexpr uint32_t kMainPc = 0x22F400 + 15 * 70 + 68;
  constexpr uint32_t kAnimPc = 0x22FE40 + 15 * 14 + 12;
  expected[kMainPc] = 0x45;
  expected[kMainPc + 1] = 0x23;
  expected[kAnimPc] = 0x67;
  expected[kAnimPc + 1] = 0x45;
  const auto layout = *Session()->game_data.overworld_palette_layout;
  core::FeatureFlags::get().kSaveAllPalettes = true;
  project->feature_flags = core::FeatureFlags::get();
  Click("Save ROM");
  ASSERT_FALSE(pm.HasUnsavedChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(path.string()));
  EXPECT_EQ(reopened.vector(), expected);
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups, layout));
  ASSERT_EQ(groups.overworld_main.size(), 22);
  ASSERT_EQ(groups.overworld_animated.size(), 30);
  EXPECT_EQ(groups.overworld_main.palette_ref(21)[34].snes(), 0x2345);
  EXPECT_EQ(groups.overworld_animated.palette_ref(29)[6].snes(), 0x4567);
}

TEST_F(PaletteWorkspaceTest, WheelDragCommitsOneUndoAndKeepsLiveColors) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("001F");
  auto& pm = gfx::PaletteManager::Get();
  pm.ClearHistory();
  const auto bytes = manager->GetCurrentRom()->vector();
  const auto start = pm.GetColor("dungeon_main", 0, 3).snes();
  const auto revision = pm.ColorRevision(&Session()->game_data);
  StartWheelDrag();
  ASSERT_TRUE(pm.HasColorEdit());
  // Render the normal picker in those same frames, retaining ImGui's active ID.
  visit_sessions_ = true;
  Frame();
  EXPECT_TRUE(pm.HasColorEdit());
  EXPECT_EQ(pm.GetUndoStackSize(), 0);
  for (float angle : {1.f, 1.5f, 2.f}) {
    MoveOnWheel(angle);
    EXPECT_EQ(pm.GetUndoStackSize(), 0);
    EXPECT_EQ(SwatchColor("Current palette color"),
              ImGui::GetColorU32(gui::ConvertSnesColorToImVec4(
                  pm.GetColor("dungeon_main", 0, 3))));
  }
  const auto end = pm.GetColor("dungeon_main", 0, 3).snes();
  ASSERT_NE(end, start);
  EXPECT_GT(pm.ColorRevision(&Session()->game_data), revision + 1);
  ReleaseWheel();
  EXPECT_FALSE(pm.HasColorEdit());
  EXPECT_EQ(pm.GetUndoStackSize(), 1);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), start);
  EXPECT_EQ(pm.GetUndoStackSize(), 0);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), end);
  StartWheelDrag();
  MoveOnWheel(4.f);
  ReleaseWheel();
  EXPECT_EQ(pm.GetUndoStackSize(), 2);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), end);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
}

TEST_F(PaletteWorkspaceTest,
       EscapeCancelsHeldDragAndPreservesRedoAndDirtyState) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("001F");
  EnterColor("03E0");
  Click("Undo palette edit");
  auto& pm = gfx::PaletteManager::Get();
  const auto bytes = manager->GetCurrentRom()->vector();
  const auto undo = pm.GetUndoStackSize();
  const auto redo = pm.GetRedoStackSize();
  const auto dirty = pm.GetModifiedColorCount();
  ASSERT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  StartWheelDrag();
  MoveOnWheel(2.f);
  ASSERT_NE(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  Frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  MoveOnWheel(4.f);  // Still held: must not start a replacement gesture.
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  EXPECT_FALSE(pm.HasColorEdit());
  ReleaseWheel();
  EXPECT_EQ(pm.GetUndoStackSize(), undo);
  EXPECT_EQ(pm.GetRedoStackSize(), redo);
  EXPECT_EQ(pm.GetModifiedColorCount(), dirty);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x03E0);
  // Cancellation must not leave the picker disabled on its next use.
  StartWheelDrag();
  MoveOnWheel(4.f);
  ReleaseWheel();
  EXPECT_EQ(pm.GetUndoStackSize(), undo + 2);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
}

TEST_F(PaletteWorkspaceTest,
       UnchangedGesturePreservesRedoAndCancelRestoresClean) {
  auto& pm = gfx::PaletteManager::Get();
  const auto original = pm.GetColor("dungeon_main", 0, 3);
  ASSERT_OK(pm.SetColor("dungeon_main", 0, 3, gfx::SnesColor(0x1234)));
  pm.Undo();
  ASSERT_FALSE(pm.HasUnsavedChanges());
  ASSERT_TRUE(pm.CanRedo());
  ASSERT_OK(pm.BeginColorEdit("dungeon_main", 0, 3));
  ASSERT_OK(pm.SetColor("dungeon_main", 0, 3, gfx::SnesColor(0x03E0)));
  ASSERT_OK(pm.SetColor("dungeon_main", 0, 3, original));
  pm.CommitColorEdit();
  EXPECT_FALSE(pm.HasUnsavedChanges());
  EXPECT_EQ(pm.GetUndoStackSize(), 0);
  EXPECT_EQ(pm.GetRedoStackSize(), 1);
  ASSERT_OK(pm.BeginColorEdit("dungeon_main", 0, 3, 17));
  ASSERT_OK(pm.SetColor("dungeon_main", 0, 3, gfx::SnesColor(0x001F)));
  pm.CommitColorEdit(18);
  pm.CancelColorEdit(18);
  EXPECT_TRUE(pm.HasColorEdit(17));
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  pm.CancelColorEdit(17);
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original.snes());
  EXPECT_FALSE(pm.HasUnsavedChanges());
  EXPECT_EQ(pm.GetUndoStackSize(), 0);
  EXPECT_EQ(pm.GetRedoStackSize(), 1);
}

TEST_F(PaletteWorkspaceTest, SessionSwitchCommitsOnlyTheOwningGesture) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("001F");
  auto& pm = gfx::PaletteManager::Get();
  pm.ClearHistory();
  StartWheelDrag();
  MoveOnWheel(2.f);
  const auto end = pm.GetColor("dungeon_main", 0, 3).snes();
  Switch(1);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  EXPECT_FALSE(pm.HasColorEdit());
  EXPECT_FALSE(pm.CanUndo());
  pm.CancelColorEdit();
  Switch(0);
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), end);
  EXPECT_EQ(pm.GetUndoStackSize(), 1);
  ReleaseWheel();
  pm.Undo();
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
}

TEST_F(PaletteWorkspaceTest, SavingDuringGestureCommitsOneStepAndReopensColor) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("001F");
  auto& pm = gfx::PaletteManager::Get();
  pm.ClearHistory();
  StartWheelDrag();
  MoveOnWheel(2.f);
  const auto end = pm.GetColor("dungeon_main", 0, 3).snes();
  ASSERT_TRUE(pm.HasColorEdit());
  core::FeatureFlags::get().kSaveAllPalettes = true;
  manager->GetCurrentProject()->feature_flags = core::FeatureFlags::get();
  const auto destination = root / "gesture-save.sfc";
  ASSERT_OK(manager->SaveRomAs(destination.string()));
  EXPECT_FALSE(pm.HasColorEdit());
  EXPECT_EQ(pm.GetUndoStackSize(), 1);
  EXPECT_FALSE(pm.HasUnsavedChanges());
  ReleaseWheel();
  EXPECT_EQ(pm.GetUndoStackSize(), 1);
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(destination.string()));
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups));
  EXPECT_EQ(groups.dungeon_main.palette_ref(0)[3].snes(), end);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x001F);
  EXPECT_TRUE(pm.HasUnsavedChanges());
}

TEST_F(PaletteWorkspaceTest,
       SaveButtonCommitsAndFreshPaletteLoaderReadsTheEdit) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("1234");
  auto& pm = gfx::PaletteManager::Get();
  ASSERT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x1234);
  auto before = manager->GetCurrentRom()->vector();
  const auto ranges = pm.GetModifiedColorWriteRanges();
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  ASSERT_EQ(ranges->size(), 1);
  ASSERT_EQ((*ranges)[0].second - (*ranges)[0].first, 2);
  before[(*ranges)[0].first] = 0x34;
  before[(*ranges)[0].first + 1] = 0x12;
  core::FeatureFlags::get().kSaveAllPalettes = true;
  manager->GetCurrentProject()->feature_flags = core::FeatureFlags::get();
  const auto save_toast_begin = manager->toast_manager()->pending_count();
  Click("Save ROM");
  for (size_t i = save_toast_begin;
       i < manager->toast_manager()->pending_count(); ++i) {
    const auto* toast = manager->toast_manager()->GetPendingToast(i);
    EXPECT_NE(toast->type, ToastType::kError) << toast->message;
  }
  ASSERT_FALSE(pm.HasUnsavedChanges());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(a.string()));
  EXPECT_EQ(reopened.vector(), before);
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups));
  EXPECT_EQ(groups.dungeon_main.palette_ref(0)[3].snes(), 0x1234);
  EXPECT_FALSE(pm.HasUnsavedChanges());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
}

TEST_F(PaletteWorkspaceTest, DiscardConfirmationCancelPreservesPendingEdit) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("1234");
  Click("Palette tools");
  Click("Discard palette changes");
  ASSERT_TRUE(Widget("Cancel discard"));
  Click("Cancel discard");
  EXPECT_EQ(gfx::PaletteManager::Get().GetColor("dungeon_main", 0, 3).snes(),
            0x1234);
  EXPECT_TRUE(palette->CanUndo());
}

TEST_F(PaletteWorkspaceTest, DisabledSavePreservesColorAndDisk) {
  Click("Dungeon Main");
  Click("Palette color 3");
  EnterColor("1234");
  const auto disk_hash = util::ComputeFileSha1Hex(a.string());
  const auto bytes = manager->GetCurrentRom()->vector();
  Click("Save ROM");
  bool refusal_shown = false;
  for (size_t i = 0; i < manager->toast_manager()->pending_count(); ++i) {
    const auto* toast = manager->toast_manager()->GetPendingToast(i);
    refusal_shown |=
        toast->type == ToastType::kError &&
        toast->message.find("palette saving is disabled") != std::string::npos;
  }
  EXPECT_TRUE(refusal_shown);
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), disk_hash);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges());
  EXPECT_TRUE(palette->CanUndo());
}

TEST_F(PaletteWorkspaceTest, FailedFileWriteRestoresBaselineAndAllowsRetry) {
  auto* dungeon_before =
      manager->GetCurrentEditorSet()->GetExistingEditor(EditorType::kDungeon);
  Click("Dungeon Main");
  Click("Palette color 3");
  auto& pm = gfx::PaletteManager::Get();
  const auto original = pm.GetOriginalColor("dungeon_main", 0, 3).snes();
  EnterColor("1234");
  const auto disk_hash = util::ComputeFileSha1Hex(a.string());
  const auto bytes = manager->GetCurrentRom()->vector();
  const auto baseline = *Session()->rom_baseline;
  // Force the new Palette transaction, not Dungeon's existing palette path.
  core::FeatureFlags::get().kSaveAllPalettes = true;
  manager->GetCurrentProject()->feature_flags = core::FeatureFlags::get();
  const auto parent_file = root / "not-a-directory";
  std::ofstream(parent_file) << "PRESERVE";
  const auto status = manager->SaveRomAs((parent_file / "fail.sfc").string());
  EXPECT_NE(
      std::string(status.message()).find("Could not create temp ROM file"),
      std::string::npos)
      << status;
  EXPECT_EQ(util::ComputeFileSha1Hex(a.string()), disk_hash);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), bytes);
  ExpectBaseline(baseline);
  EXPECT_TRUE(pm.HasUnsavedChanges());
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x1234);
  EXPECT_EQ(pm.GetOriginalColor("dungeon_main", 0, 3).snes(), original);
  Click("Undo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), original);
  Click("Redo palette edit");
  EXPECT_EQ(pm.GetColor("dungeon_main", 0, 3).snes(), 0x1234);
  Click("Save ROM");
  EXPECT_FALSE(pm.HasUnsavedChanges());
  EXPECT_EQ(
      manager->GetCurrentEditorSet()->GetExistingEditor(EditorType::kDungeon),
      dungeon_before);
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(a.string()));
  gfx::PaletteGroupMap groups;
  ASSERT_OK(gfx::LoadAllPalettes(reopened.vector(), groups));
  EXPECT_EQ(groups.dungeon_main.palette_ref(0)[3].snes(), 0x1234);
}

TEST_F(PaletteWorkspaceTest,
       OpenGroupPanelFloatingPinsAndOpensWithoutSwitchingEditor) {
  auto* const editor_before = manager->GetCurrentEditor();
  EXPECT_FALSE(manager->window_manager().IsWindowOpen(0, "palette.ow_main"));
  EXPECT_FALSE(manager->window_manager().IsWindowPinned(0, "palette.ow_main"));

  ASSERT_OK(palette->OpenGroupPanelFloating("ow_main", 2, 3));
  EXPECT_EQ(manager->GetCurrentEditor(), editor_before);
  EXPECT_TRUE(manager->window_manager().IsWindowOpen(0, "palette.ow_main"));
  EXPECT_TRUE(manager->window_manager().IsWindowPinned(0, "palette.ow_main"));
  auto* panel = dynamic_cast<OverworldMainPalettePanel*>(
      manager->window_manager().GetWindowContent(0, "palette.ow_main"));
  ASSERT_NE(panel, nullptr);
  EXPECT_EQ(panel->GetSelectedPaletteIndex(), 2);
  EXPECT_EQ(panel->GetSelectedColorIndex(), 3);

  EXPECT_EQ(palette->OpenGroupPanelFloating("nonexistent_group", 0).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(EditorManagerRomWritePolicyTest,
     PrivateDraftProjectsDefaultBlockToWarnWhilePreservingReadOnly) {
  ScopedImGuiContext imgui;
  const auto temp_dir = MakeTempFilePath("yaze_private_draft_policy");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);

  const auto rom_path = temp_dir / "game.sfc";
  const auto source_yaze = temp_dir / "project.yaze";
  const auto cloned_private = temp_dir / "project.scawful.private.yaze";
  const auto readonly_private = temp_dir / "readonly.private.yaze";
  WriteTestRom(rom_path, "PRIVATE DRAFT");

  project::YazeProject source;
  ASSERT_OK(source.Create("SharedBundle", temp_dir.string()));
  source.filepath = source_yaze.string();
  source.rom_filename = rom_path.string();
  source.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_OK(source.Save());

  // Cloning or saving a kBlock descriptor as *.private.yaze defaults to kWarn.
  ASSERT_OK(source.SaveAs(cloned_private.string()));
  EXPECT_EQ(source.rom_metadata.write_policy, project::RomWritePolicy::kWarn);

  project::YazeProject reopened_private;
  // Simulate an external copy from a kBlock bundle descriptor.
  {
    std::ofstream out(cloned_private, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=CopiedPrivate\n\n[files]\nrom_filename="
        << rom_path.string() << "\n\n[rom]\nwrite_policy=block\n";
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(reopened_private.Open(cloned_private.string()));
  EXPECT_EQ(reopened_private.rom_metadata.write_policy,
            project::RomWritePolicy::kWarn);

  // Explicit read_only must still be preserved on private drafts.
  {
    std::ofstream out(readonly_private, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=ReadOnlyPrivate\n\n[files]\nrom_filename="
        << rom_path.string() << "\n\n[rom]\nwrite_policy=read_only\n";
    ASSERT_TRUE(out.good());
  }
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager->OpenRomOrProject(readonly_private.string()));
  EXPECT_EQ(manager->GetProjectRomWritePolicy(),
            project::RomWritePolicy::kReadOnly);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0x5A));
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);
}

TEST(EditorManagerRomWritePolicyTest,
     GuiSaveRoutesBlockManifestConflictThroughSaveAnywayConfirmation) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_block_manifest_save_anyway");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);
  const auto rom_path = temp_dir / "dungeon.sfc";
  WriteDungeonHeaderTestRom(rom_path, /*room_palette=*/0x11,
                            /*entrance_room_id=*/0x0001,
                            /*spawn_room_id=*/0x0002);

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().dungeon.kSaveEntrances = true;

  constexpr int kEntranceId = 3;
  const uint32_t entrance_pc =
      static_cast<uint32_t>(zelda3::kEntranceRoom + kEntranceId * 2);
  const uint32_t entrance_snes = PcToSnes(entrance_pc);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BlockManifestSaveAnyway";
  project->filepath = (temp_dir / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(project->hack_manifest.LoadFromString(absl::StrFormat(
      R"json({
        "manifest_version": 3,
        "protected_regions": {
          "total_hooks": 1,
          "regions": [{
            "start": "0x%06X",
            "end": "0x%06X",
            "size": 2,
            "hook_count": 1,
            "module": "EntranceGuard"
          }]
        }
      })json",
      entrance_snes, entrance_snes + 2)));

  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto* entrance =
      DungeonEditorV2ReloadTestPeer::GetRegularEntrance(dungeon, kEntranceId);
  ASSERT_NE(entrance, nullptr);
  const uint16_t original_room = entrance->room_;
  entrance->room_ = 0x0123;
  entrance->MarkDirty();

  const absl::Status paused = manager->SaveRom();
  EXPECT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  EXPECT_TRUE(
      manager->popup_manager()->IsVisible(PopupID::kWriteConflictWarning));
  ASSERT_FALSE(manager->pending_write_conflicts().empty());
  EXPECT_EQ(manager->pending_write_conflicts()[0].address, entrance_snes);
  EXPECT_EQ(manager->pending_write_conflicts()[0].module, "EntranceGuard");
  EXPECT_EQ(ReadByteAt(rom_path, entrance_pc),
            static_cast<uint8_t>(original_room & 0xFF));
  EXPECT_TRUE(entrance->dirty());

  const auto& history = manager->toast_manager()->GetHistory();
  ASSERT_FALSE(history.empty());
  EXPECT_EQ(history.front().type, ToastType::kWarning);
  EXPECT_NE(
      history.front().message.find(absl::StrFormat("$%06X", entrance_snes)),
      std::string::npos);
  EXPECT_NE(history.front().message.find("EntranceGuard"), std::string::npos);

  // Confirming Save Anyway bypasses the manifest block once and writes disk.
  manager->BypassWriteConflictOnce();
  ASSERT_OK(manager->ResumePendingRomSave());
  EXPECT_TRUE(manager->pending_write_conflicts().empty());
  EXPECT_FALSE(entrance->dirty());
  EXPECT_EQ(ReadByteAt(rom_path, entrance_pc), 0x23);
  EXPECT_EQ(ReadByteAt(rom_path, entrance_pc + 1), 0x01);
}

TEST(GraphicsSaveStoplossTest,
     BatchSaveWritesSavableSheetsAndWarnsWithRefusedSheetReasons) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSavableSheet = 0x20;
  constexpr uint16_t kReservedSheet = 0x7B;
  auto fixture = test::BuildOracleGfxSheetTestRom();
  const auto rom_path = MakeTempFilePath("yaze_gfx_partial_batch.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveGraphicsSheet = true;

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "GraphicsPartialBatch";
  project->filepath = (rom_path.parent_path() / "project.yaze").string();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  project->graphics_sheets.reserved_sheets = {kReservedSheet};
  ASSERT_OK(project->hack_manifest.LoadFromString(
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json"));

  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager->GetCurrentEditorSet()->GetEditorAs<GraphicsEditor>(
      EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  ASSERT_NE(graphics->project(), nullptr);
  graphics->project()->graphics_sheets.reserved_sheets = {kReservedSheet};
  ASSERT_OK(graphics->project()->hack_manifest.LoadFromString(
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json"));

  auto& savable_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kSavableSheet);
  ScopedGraphicsSheetRestore restore_savable(&savable_sheet);
  const auto savable_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kSavableSheet), /*bpp=*/3),
      /*seed=*/0x4242);
  savable_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                       gfx::kTilesheetDepth, savable_edited);

  auto& reserved_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kReservedSheet);
  ScopedGraphicsSheetRestore restore_reserved(&reserved_sheet);
  const auto reserved_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kReservedSheet), /*bpp=*/3),
      /*seed=*/0x7B7B);
  reserved_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                        gfx::kTilesheetDepth, reserved_edited);

  gfx::Arena::Get().set_gfx_sheets_owner(graphics->game_data());
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kSavableSheet);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kReservedSheet);

  ASSERT_OK(manager->SaveRom());

  const auto& remaining_modified =
      GraphicsEditorSaveStoplossTestPeer::State(graphics).modified_sheets;
  EXPECT_EQ(remaining_modified.count(kSavableSheet), 0u);
  EXPECT_EQ(remaining_modified.count(kReservedSheet), 1u);

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto decoded_savable = zelda3::ReadGfxSheetData(reopened, kSavableSheet,
                                                  test::OracleGfxSheetTables());
  ASSERT_TRUE(decoded_savable.ok()) << decoded_savable.status();
  EXPECT_EQ(*decoded_savable,
            gfx::IndexedToSnesSheet(savable_edited, /*bpp=*/3));

  bool warned_reserved = false;
  for (const auto& entry : manager->toast_manager()->GetHistory()) {
    if (entry.type == ToastType::kWarning &&
        entry.message.find("0x7B") != std::string::npos &&
        entry.message.find("reserved") != std::string::npos) {
      warned_reserved = true;
    }
  }
  EXPECT_TRUE(warned_reserved);
}

TEST(EditorManagerRomWritePolicyTest,
     GuiSaveWithActiveLockLeaseWarnsWithDetailsAndAllowsSaveAnyway) {
#ifdef _WIN32
  // ProjectEditorLock::Acquire is UNIMPLEMENTED on Windows by design.
  GTEST_SKIP() << "editor lock needs macOS or Linux";
#endif
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto temp_dir = MakeTempFilePath("yaze_lock_lease_save_anyway");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);
  const auto rom_path = temp_dir / "locked.sfc";
  const auto project_path = temp_dir / "project.yaze";
  const auto lock_path = temp_dir / ".rom-editor.lock";
  const auto lease_path = core::ProjectEditorLock::LeaseSidecarPath(lock_path);
  WriteTestRom(rom_path, "LOCK LEASE TEST");
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=LockLeaseGuiTest\n\n[files]\nrom_filename="
        << rom_path.string()
        << "\n\n[rom]\nwrite_policy=warn\neditor_lock_file=.rom-editor.lock\n";
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  DisableRomWritesForTest();
  manager->GetCurrentProject()->workspace_settings.backup_on_save = false;
  ASSERT_TRUE(std::filesystem::exists(lock_path));

  {
    std::ofstream lease_out(lease_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(lease_out.is_open());
    lease_out << "{\"token\":\"lease-gui-1\",\"owner\":\"agent-harness\","
                 "\"pid\":4242,\"ttl_seconds\":60,"
                 "\"granted_at\":\"2026-11-27T00:00:00+00:00\","
                 "\"expires_at\":\"2099-01-01T12:34:56+00:00\","
                 "\"expires_epoch_ms\":4102490096000}";
    ASSERT_TRUE(lease_out.good());
  }

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const absl::Status paused = manager->SaveRom();
  EXPECT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  EXPECT_NE(std::string(paused.message()).find("agent-harness"),
            std::string::npos)
      << paused;
  EXPECT_NE(std::string(paused.message()).find("4242"), std::string::npos)
      << paused;
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  const Toast* action_toast = nullptr;
  for (size_t i = 0; i < manager->toast_manager()->pending_count(); ++i) {
    const Toast* candidate = manager->toast_manager()->GetPendingToast(i);
    if (candidate != nullptr && candidate->action_label == "Save Anyway" &&
        candidate->on_action) {
      action_toast = candidate;
    }
  }
  ASSERT_NE(action_toast, nullptr);
  EXPECT_EQ(action_toast->type, ToastType::kWarning);
  EXPECT_NE(action_toast->message.find("agent-harness"), std::string::npos);

  action_toast->on_action();
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0xA5);
  EXPECT_TRUE(core::ProjectEditorLock::ReadActiveLease(lock_path).has_value());
}

TEST(EditorManagerRomWritePolicyTest,
     UnpolledExternalRomWriteBlocksSaveUntilConfirmedForThatDiskRevision) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto temp_dir = MakeTempFilePath("yaze_external_overwrite_guard");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);
  const auto rom_path = temp_dir / "external.sfc";
  const auto project_path = temp_dir / "project.yaze";
  WriteTestRom(rom_path, "EXTERNAL GUARD");
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=ExternalGuardTest\n\n[files]\nrom_filename="
        << rom_path.string() << "\n\n[rom]\nwrite_policy=warn\n";
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  DisableRomWritesForTest();
  manager->GetCurrentProject()->workspace_settings.backup_on_save = false;
  const auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->rom_baseline.has_value());
  ASSERT_FALSE(session->rom_baseline->backing_sha256.empty());

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));

  // Another writer replaces the file; PollExternalRomChange() never runs, so
  // no watcher flag is set.
  WriteByteAt(rom_path, 0x2000, 0x77);
  ASSERT_FALSE(manager->kept_external_rom_overwrite_prompt_pending());
  ASSERT_FALSE(manager->external_rom_dirty_conflict_pending());
  EXPECT_TRUE(manager->HasExternalRomConflictForDestination(rom_path.string()));

  const absl::Status refused = manager->SaveCurrentSession(false);
  EXPECT_EQ(refused.code(), absl::StatusCode::kFailedPrecondition) << refused;
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x77);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  const absl::Status prompted = manager->SaveRom();
  EXPECT_EQ(prompted.code(), absl::StatusCode::kCancelled) << prompted;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x77);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  // A second external write after the confirmation voids that confirmation.
  manager->ConfirmOverwriteExternalRomSave();
  WriteByteAt(rom_path, 0x3000, 0x66);
  const absl::Status prompted_again = manager->SaveRom();
  EXPECT_EQ(prompted_again.code(), absl::StatusCode::kCancelled)
      << prompted_again;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x3000), 0x66);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  // Confirming the revision now on disk lets exactly one save through.
  manager->ConfirmOverwriteExternalRomSave();
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0xA5);
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x00);

  // The approval was single-use: a later external write prompts again.
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1235, 0xB6));
  WriteByteAt(rom_path, 0x4000, 0x55);
  const absl::Status third = manager->SaveRom();
  EXPECT_EQ(third.code(), absl::StatusCode::kCancelled) << third;
  EXPECT_EQ(ReadByteAt(rom_path, 0x4000), 0x55);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1235), 0x00);

  // Policy/writability refusals must precede any overwrite confirmation.
  manager->CancelOverwriteExternalRomSave();
  manager->GetCurrentProject()->rom_metadata.write_policy =
      project::RomWritePolicy::kReadOnly;
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x4000), 0x55);
}

TEST(EditorManagerRomWritePolicyTest,
     ExternalWriteWhileOverwriteDialogIsOpenInvalidatesConfirmAndReprompts) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto temp_dir = MakeTempFilePath("yaze_external_dialog_race");
  ScopedDirectoryCleanup cleanup{temp_dir};
  std::filesystem::create_directories(temp_dir);
  const auto rom_path = temp_dir / "external.sfc";
  const auto save_as_other_path = temp_dir / "other.sfc";
  const auto project_path = temp_dir / "project.yaze";
  WriteTestRom(rom_path, "DIALOG RACE");
  {
    std::ofstream out(project_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "[project]\nname=DialogRaceTest\n\n[files]\nrom_filename="
        << rom_path.string() << "\n\n[rom]\nwrite_policy=warn\n";
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  DisableRomWritesForTest();
  manager->GetCurrentProject()->workspace_settings.backup_on_save = false;

  // Revision A is open; local edit dirty in memory.
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));

  // External writer lands revision B -> SaveRom() raises dialog capturing B.
  WriteByteAt(rom_path, 0x2000, 0x77);
  const absl::Status dialog_for_b = manager->SaveRom();
  EXPECT_EQ(dialog_for_b.code(), absl::StatusCode::kCancelled) << dialog_for_b;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());

  // External writer replaces B -> C while the warning dialog is open (before
  // the user clicks ConfirmOverwriteExternalRomSave).
  WriteByteAt(rom_path, 0x2000, 0x88);
  WriteByteAt(rom_path, 0x3000, 0x66);
  manager->ConfirmOverwriteExternalRomSave();

  // SaveRom() sees disk C != dialog-captured B, refuses overwrite, preserves C,
  // and opens a fresh confirmation prompt for C.
  const absl::Status refused_c = manager->SaveRom();
  EXPECT_EQ(refused_c.code(), absl::StatusCode::kCancelled) << refused_c;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x88);
  EXPECT_EQ(ReadByteAt(rom_path, 0x3000), 0x66);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);

  // Confirming again now binds to C and allows the save to write cleanly.
  manager->ConfirmOverwriteExternalRomSave();
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0xA5);
  EXPECT_EQ(ReadByteAt(rom_path, 0x2000), 0x00);
  EXPECT_EQ(ReadByteAt(rom_path, 0x3000), 0x00);

  // Save As path bound to dialog capture: external D->E before confirm blocks
  // SaveRomAs(rom_path), while cancel clears state and SaveRomAs(other) keeps
  // E on rom_path untouched.
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1236, 0xC7));
  WriteByteAt(rom_path, 0x2500, 0x44);
  const absl::Status dialog_for_d = manager->SaveRom();
  EXPECT_EQ(dialog_for_d.code(), absl::StatusCode::kCancelled) << dialog_for_d;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());

  WriteByteAt(rom_path, 0x2500, 0x55);
  manager->ConfirmOverwriteExternalRomSave();
  const absl::Status save_as_refused = manager->SaveRomAs(rom_path.string());
  EXPECT_EQ(save_as_refused.code(), absl::StatusCode::kCancelled)
      << save_as_refused;
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(ReadByteAt(rom_path, 0x2500), 0x55);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1236), 0x00);

  // Confirming and then cancelling must clear both pending and approved state.
  manager->ConfirmOverwriteExternalRomSave();
  manager->CancelOverwriteExternalRomSave();
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kCancelled);
  EXPECT_TRUE(manager->pending_external_rom_save_overwrite_confirm());
  manager->CancelOverwriteExternalRomSave();
  EXPECT_FALSE(manager->pending_external_rom_save_overwrite_confirm());

  ASSERT_OK(manager->SaveRomAs(save_as_other_path.string()));
  EXPECT_EQ(ReadByteAt(save_as_other_path, 0x1236), 0xC7);
  EXPECT_EQ(ReadByteAt(rom_path, 0x2500), 0x55);
}

TEST(EditorManagerRomWritePolicyTest,
     Goron0DACopyRoomCartStopSaveReopenBuildAndRun) {
  const char* root_env = std::getenv("YAZE_GORON_SCRATCH_PROJECT");
  if (root_env == nullptr || *root_env == '\0') {
    GTEST_SKIP() << "Set YAZE_GORON_SCRATCH_PROJECT to a scratch "
                    "Oracle-of-Secrets.yazeproj copy";
  }

  namespace fs = std::filesystem;
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  ScopedTextureQueueClear texture_clear;

  const fs::path root(root_env);
  const fs::path descriptor = root / "project.yaze";
  const fs::path rom = root / "rom";
  ASSERT_TRUE(fs::is_regular_file(descriptor)) << descriptor;
  ASSERT_TRUE(fs::is_regular_file(rom)) << rom;

  const auto read_file = [](const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    EXPECT_TRUE(file.is_open()) << path;
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(file), {});
  };
  const auto extract_block_table = [](const std::vector<uint8_t>& bytes) {
    constexpr size_t kBlockTablePc = 0x271DE;
    constexpr size_t kBlockTableLen = 512;
    EXPECT_GT(bytes.size(), kBlockTablePc + kBlockTableLen);
    EXPECT_GT(bytes.size(), static_cast<size_t>(zelda3::kBlocksLength + 2));
    std::vector<uint8_t> table(bytes.begin() + kBlockTablePc,
                               bytes.begin() + kBlockTablePc + kBlockTableLen);
    table.push_back(bytes[zelda3::kBlocksLength]);
    table.push_back(bytes[zelda3::kBlocksLength + 1]);
    return table;
  };
  const auto extract_door_bytes = [](const zelda3::Room& room) {
    std::vector<std::pair<uint8_t, uint8_t>> doors;
    for (const auto& door : room.GetDoors()) {
      doors.emplace_back(door.byte1, door.byte2);
    }
    return doors;
  };

  auto renderer = std::make_unique<gfx::NullRenderer>();
  std::unique_ptr<EditorManager> manager;
  auto open_project = [&]() {
    manager = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
    ASSERT_NE(manager->GetCurrentRom(), nullptr);
    ASSERT_TRUE(fs::equivalent(manager->GetCurrentRom()->filename(), rom));
    ASSERT_NE(manager->GetCurrentProject(), nullptr);
    ASSERT_TRUE(manager->GetCurrentProject()->hack_manifest.loaded());
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    auto* dungeon = manager->GetCurrentEditorSet()->GetDungeonEditor();
    ASSERT_NE(dungeon, nullptr);
    dungeon->add_room(0xDA);
    auto& room = dungeon->rooms()[0xDA];
    room.EnsureObjectsLoaded();
  };

  ASSERT_NO_FATAL_FAILURE(open_project());
  auto* editor = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(editor, nullptr);
  auto& room = editor->rooms()[0xDA];

  const std::vector<uint8_t> bytes_before = read_file(rom);
  const auto source_sha256 = core::ComputeSourceArtifactFileSha256(rom);
  ASSERT_TRUE(source_sha256.ok()) << source_sha256.status();
  const auto block_table_before = extract_block_table(bytes_before);
  const auto doors_before = extract_door_bytes(room);
  ASSERT_EQ(doors_before.size(), 3u);
  const std::vector<std::pair<uint8_t, uint8_t>> expected_doors = {
      {0x82, 0x38}, {0x80, 0x00}, {0x22, 0x2E}};
  EXPECT_EQ(doors_before, expected_doors);

  const auto exported_before = editor->ExportRoomDocument(0xDA);
  ASSERT_TRUE(exported_before.ok()) << exported_before.status();
  DungeonRoomDocument document = CaptureDungeonRoomDocument(room);
  const size_t initial_object_count = document.contents.objects.size();
  ASSERT_GE(initial_object_count, 90u);

  std::string mode;
  int updated_cart_stops = 0;
  for (auto& object : document.contents.objects) {
    if (object.is_expanded_ && object.expanded_id_ == 1) {
      EXPECT_EQ(object.x_, 52);
      EXPECT_EQ(object.y_, 8);
      object.expanded_flags_ = 3;
      ++updated_cart_stops;
    }
  }
  size_t expected_object_count = initial_object_count;
  if (updated_cart_stops > 0) {
    ASSERT_EQ(updated_cart_stops, 1);
    mode = "mutate-existing";
  } else {
    document.contents.objects.push_back(
        zelda3::RoomObject::MakeExpanded(1, 52, 8, 5, 3));
    expected_object_count = initial_object_count + 1;
    mode = "insert-new";
  }

  const auto json = SerializeDungeonRoomDocument(document);
  ASSERT_TRUE(json.ok()) << json.status();

  // Detached preview must leave both disk ROM and live room model untouched.
  const auto preview =
      editor->PreviewRoomTransfer(0xDA, -1, *json, {kTransferObjects});
  EXPECT_EQ(read_file(rom), bytes_before);
  const auto exported_after_preview = editor->ExportRoomDocument(0xDA);
  ASSERT_TRUE(exported_after_preview.ok()) << exported_after_preview.status();
  EXPECT_EQ(*exported_after_preview, *exported_before);
  ASSERT_TRUE(preview.ok()) << preview.status();
  ASSERT_TRUE(preview->changed());

  // Apply only mutates the live room model; ordinary Save commits to disk.
  ASSERT_OK(editor->ApplyRoomTransfer(*preview));
  EXPECT_TRUE(room.object_stream_dirty());
  EXPECT_EQ(read_file(rom), bytes_before);

  ASSERT_OK(manager->SaveCurrentSession(false));
  EXPECT_FALSE(room.object_stream_dirty());
  const std::vector<uint8_t> saved_bytes = read_file(rom);
  EXPECT_NE(saved_bytes, bytes_before);
  const auto saved_sha256 = core::ComputeSourceArtifactFileSha256(rom);
  ASSERT_TRUE(saved_sha256.ok()) << saved_sha256.status();
  EXPECT_EQ(extract_block_table(saved_bytes), block_table_before);

  // Destroy and reopen on a brand-new EditorManager to verify disk persistence.
  manager.reset();
  gfx::Arena::Get().ClearTextureQueue();
  ASSERT_NO_FATAL_FAILURE(open_project());

  auto* reopened = manager->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(reopened, nullptr);
  auto& fresh = reopened->rooms()[0xDA];
  fresh.EnsureObjectsLoaded();
  EXPECT_EQ(fresh.GetTileObjects().size(), expected_object_count);
  EXPECT_EQ(extract_door_bytes(fresh), doors_before);
  bool found_saved_cart_stop = false;
  for (const auto& obj : fresh.GetTileObjects()) {
    if (obj.is_expanded_ && obj.expanded_id_ == 1 && obj.x_ == 52 &&
        obj.y_ == 8 && obj.size_ == 5 && obj.expanded_flags_ == 3) {
      found_saved_cart_stop = true;
      break;
    }
  }
  EXPECT_TRUE(found_saved_cart_stop);
  const auto idempotent_preview =
      reopened->PreviewRoomTransfer(0xDA, -1, *json, {kTransferObjects});
  ASSERT_TRUE(idempotent_preview.ok()) << idempotent_preview.status();
  EXPECT_FALSE(idempotent_preview->changed());
  EXPECT_EQ(read_file(rom), saved_bytes);

  // BuildCurrentProject must keep the authoring ROM intact and produce a 4 MiB
  // compiled output carrying the edited $0DA CartStop and all 3 doors.
  ASSERT_OK(manager->BuildCurrentProject());
  EXPECT_EQ(read_file(rom), saved_bytes);
  const fs::path compiled_path = root / "source-native/Roms/oos168x.sfc";
  ASSERT_TRUE(fs::is_regular_file(compiled_path)) << compiled_path;
  const std::vector<uint8_t> compiled_bytes = read_file(compiled_path);
  ASSERT_EQ(compiled_bytes.size(), 0x400000U);
  EXPECT_NE(compiled_bytes, saved_bytes);
  const auto compiled_sha256 =
      core::ComputeSourceArtifactFileSha256(compiled_path);
  ASSERT_TRUE(compiled_sha256.ok()) << compiled_sha256.status();

  Rom compiled_rom;
  ASSERT_OK(compiled_rom.LoadFromFile(compiled_path.string()));
  zelda3::Room compiled_room = zelda3::LoadRoomFromRom(&compiled_rom, 0xDA);
  EXPECT_EQ(compiled_room.GetTileObjects().size(), expected_object_count);
  EXPECT_EQ(extract_door_bytes(compiled_room), doors_before);
  bool found_compiled_cart_stop = false;
  for (const auto& obj : compiled_room.GetTileObjects()) {
    if (obj.is_expanded_ && obj.expanded_id_ == 1 && obj.x_ == 52 &&
        obj.y_ == 8 && obj.size_ == 5 && obj.expanded_flags_ == 3) {
      found_compiled_cart_stop = true;
      break;
    }
  }
  EXPECT_TRUE(found_compiled_cart_stop);

  // RunCurrentProject must load every compiled LoROM byte into the emulator
  // while leaving the active editor pointed at the authoring ROM.
  ASSERT_OK(manager->RunCurrentProject());
  auto& memory = manager->emulator().snes().memory();
  for (size_t offset = 0; offset < compiled_bytes.size(); ++offset) {
    const auto bank = static_cast<uint8_t>(offset / 0x8000);
    const auto address = static_cast<uint16_t>(0x8000 | (offset & 0x7fff));
    ASSERT_EQ(memory.cart_read(bank, address), compiled_bytes[offset])
        << "At PC 0x" << std::hex << offset;
  }
  EXPECT_TRUE(fs::equivalent(manager->GetCurrentRom()->filename(), rom));
  EXPECT_EQ(read_file(rom), saved_bytes);

  std::cout << "[GORON_0DA_RECEIPT] mode=" << mode
            << " source_sha256=" << *source_sha256
            << " saved_sha256=" << *saved_sha256
            << " compiled_sha256=" << *compiled_sha256
            << " object_count=" << expected_object_count
            << " door_count=" << doors_before.size()
            << " block_table_unchanged=true"
            << " cart_read_bytes=" << compiled_bytes.size() << "\n";
}

}  // namespace
}  // namespace yaze::editor
