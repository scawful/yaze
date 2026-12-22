#include "unit/editor/editor_manager_project_actions_test_support.h"

namespace yaze::editor {
namespace {

using namespace project_actions_test_support;

TEST(EditorManagerProjectActionsTest,
     FirstRomLoadOptionsStayReachableBeforeStartupPicker) {
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };
  for (const bool dashboard_was_open : {false, true}) {
    SCOPED_TRACE(dashboard_was_open);
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().default_editor = 0;
    // This case begins without a user-selected editor. The manager's generic
    // test setup enables the Assembly category, whose existing-editor route
    // correctly wins over the picker unless we model the startup category.
    manager->window_manager().SetActiveCategory(
        WorkspaceWindowManager::kDashboardCategory, /*notify=*/false);
    manager->SetCurrentEditor(nullptr);
    ASSERT_FALSE(manager->HasOpenEditor());
    auto* ui = manager->ui_coordinator();
    ASSERT_NE(ui, nullptr);
    ui->SetStartupSurface(dashboard_was_open ? StartupSurface::kDashboard
                                             : StartupSurface::kWelcome);
    LoadOptionsDialogFrames frames(*manager);
    ScopedTempDir temp(MakeTempDir("yaze_load_options_startup_mouse"));
    const auto rom = temp.path / "game.sfc";
    WriteRomFile(rom);

    ASSERT_OK(manager->OpenRomOrProject(rom.string()));
    ASSERT_TRUE(manager->IsRomLoadOptionsOpen());
    ASSERT_TRUE(frames.Run());
    ASSERT_TRUE(frames.Run());
    EXPECT_FALSE(ui->ShouldShowWelcome());
    EXPECT_FALSE(ui->ShouldShowDashboard());
    EXPECT_FALSE(ui->IsEditorSelectionVisible());

    // "Create associated project file" starts cleared, so ClickContinue
    // takes the ROM-only path; the confirmation itself must accept mouse
    // input.
    ASSERT_TRUE(frames.ClickContinue());
    EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
    EXPECT_TRUE(ui->IsEditorSelectionVisible());
    EXPECT_FALSE(manager->GetCurrentProject()->project_opened());
    EXPECT_FALSE(manager->GetCurrentRom()->dirty());
    EXPECT_TRUE(std::filesystem::exists(rom));
  }
}

// The load options dialog draws in real frames after an interactive open and
// never after a kNoPrompt open. "Remember for this ROM file" starts checked
// and "Create associated project file" starts cleared, even for a path new to
// Recent Files, so Continue closes the dialog, stores a choice for that file
// only, writes nothing beside the ROM, and leaves the ROM unchanged. The next interactive open of the file skips the
// dialog and shows the remembered-options toast.
TEST(EditorManagerProjectActionsTest,
     LoadOptionsDialogContinueRemembersChoiceAcrossFrames) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };
  LoadOptionsDialogFrames frames(*manager);

  ScopedTempDir temp_dir(MakeTempDir("yaze_load_options_continue"));
  const auto quiet_rom_path = temp_dir.path / "quiet.sfc";
  const auto asked_rom_path = temp_dir.path / "asked.sfc";
  WriteRomFile(quiet_rom_path, "QUIET FRAME ROM");
  WriteRomFile(asked_rom_path, "ASKED FRAME ROM");
  Rom probe;
  ASSERT_OK(probe.LoadFromFile(asked_rom_path.string()));
  const int zso_byte = zelda3::OverworldVersionHelper::GetAsmVersion(probe);

  ASSERT_OK(manager->OpenRomOrProject(
      quiet_rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  EXPECT_FALSE(frames.Run());

  ASSERT_OK(manager->OpenRomOrProject(asked_rom_path.string()));
  EXPECT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(absl::StrFormat("%s Continue", ICON_MD_CHECK)));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      rom->filename(), asked_rom_path.string()));
  EXPECT_FALSE(rom->dirty());
  EXPECT_EQ(zelda3::OverworldVersionHelper::GetAsmVersion(*rom), zso_byte);
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());
  // No project file appeared beside the ROMs.
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(temp_dir.path)) {
    names.push_back(entry.path().filename().string());
  }
  std::sort(names.begin(), names.end());
  EXPECT_EQ(names, (std::vector<std::string>{"asked.sfc", "quiet.sfc"}));
  const auto& choices = manager->user_settings().prefs().rom_load_choices;
  EXPECT_EQ(choices.size(), 1u);
  EXPECT_TRUE(
      choices.contains(RomLoadOptionsDialog::RomChoiceKey(rom->filename())));

  // Closing the session makes the next open load the file again instead of
  // switching to its session.
  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(asked_rom_path.string()));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(rom->dirty());
  EXPECT_EQ(zelda3::OverworldVersionHelper::GetAsmVersion(*rom), zso_byte);
  const auto& history = manager->toast_manager()->GetHistory();
  EXPECT_TRUE(
      std::any_of(history.begin(), history.end(), [](const auto& entry) {
        return entry.message ==
               "Opened with this ROM's remembered load options";
      }));
}

// Cancel closes the dialog and remembers nothing, though "Remember for this
// ROM file" starts checked, so the next interactive open of the file asks
// again.
TEST(EditorManagerProjectActionsTest,
     LoadOptionsDialogCancelRemembersNothingAcrossFrames) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };
  LoadOptionsDialogFrames frames(*manager);

  ScopedTempDir temp_dir(MakeTempDir("yaze_load_options_cancel"));
  const auto rom_path = temp_dir.path / "cancel.sfc";
  WriteRomFile(rom_path, "CANCEL FRAME ROM");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  EXPECT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Cancel")));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());

  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(frames.Run());
}

// Continue with "Remember for this ROM file" cleared closes the dialog but
// stores no choice, so the next interactive open of the file asks again.
TEST(EditorManagerProjectActionsTest,
     LoadOptionsDialogContinueWithoutRememberAsksAgainAcrossFrames) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&saved_flags] {
    core::FeatureFlags::get() = saved_flags;
  };
  LoadOptionsDialogFrames frames(*manager);

  ScopedTempDir temp_dir(MakeTempDir("yaze_load_options_forget"));
  const auto rom_path = temp_dir.path / "forget.sfc";
  WriteRomFile(rom_path, "FORGET FRAME ROM");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  EXPECT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Remember for this ROM file")));
  ASSERT_TRUE(frames.Press(absl::StrFormat("%s Continue", ICON_MD_CHECK)));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_FALSE(manager->GetCurrentProject()->project_opened());
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());

  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(frames.Run());
}

bool HasToast(EditorManager& manager, const std::string& message) {
  const auto& history = manager.toast_manager()->GetHistory();
  return std::any_of(
      history.begin(), history.end(),
      [&message](const auto& entry) { return entry.message == message; });
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewCannotApplyAcrossExplicitSessionSwitch) {
  for (bool project_target : {false, true}) {
    SCOPED_TRACE(project_target);
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    LoadOptionsDialogFrames frames(*manager);
    ScopedTempDir temp(MakeTempDir("yaze_load_options_switch_owner"));
    const auto rom_a = temp.path / "a.sfc";
    const auto rom_b = temp.path / "b.sfc";
    const auto project_b = temp.path / "b.yaze";
    WriteRomFile(rom_a);
    WriteRomFile(rom_b);
    WriteProjectFile(project_b, "Owner B", rom_b);
    ASSERT_OK(manager->OpenRomOrProject(
        rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
    ASSERT_OK(
        manager->OpenRomOrProject((project_target ? project_b : rom_b).string(),
                                  EditorManager::LoadOptionsPrompt::kNoPrompt));
    auto* session_b = manager->session_coordinator()->GetActiveRomSession();
    ASSERT_NE(session_b, nullptr);
    const bool maps_b = session_b->feature_flags.overworld.kSaveOverworldMaps;
    manager->SwitchToSession(0);
    const bool maps_a = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
    manager->ShowRomLoadOptions();
    ASSERT_TRUE(frames.Run());
    ASSERT_TRUE(frames.Press(tr("Save overworld maps"), "Overworld"));

    manager->SwitchToSession(1);

    EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
    EXPECT_TRUE(HasToast(*manager,
                         "ROM load options closed without changes because "
                         "another session became active"));
    EXPECT_FALSE(frames.Press(absl::StrFormat("%s Apply", ICON_MD_CHECK)));
    EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_b);
    EXPECT_EQ(session_b->feature_flags.overworld.kSaveOverworldMaps, maps_b);
    ASSERT_TRUE(session_b->project_context.has_value());
    EXPECT_EQ(
        session_b->project_context->feature_flags.overworld.kSaveOverworldMaps,
        maps_b);
    EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
    manager->SwitchToSession(0);
    EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_a);
  }
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewClosesWhenItsSessionCloses) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_close_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  const bool maps_b = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  manager->SwitchToSession(0);
  manager->ShowRomLoadOptions();
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Save overworld maps"), "Overworld"));

  manager->CloseRom();

  ASSERT_FALSE(manager->HasPendingUnsavedSessionAction());
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), rom_b.string()));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Press(absl::StrFormat("%s Apply", ICON_MD_CHECK)));
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_b);
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewRejectsChangedBackingPathBeforeDrawing) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_rebound_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  const bool maps = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  manager->ShowRomLoadOptions();
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Save overworld maps"), "Overworld"));

  manager->GetCurrentRom()->set_filename(rom_b.string());

  EXPECT_FALSE(frames.Press(absl::StrFormat("%s Apply", ICON_MD_CHECK)));
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(HasToast(*manager,
                       "ROM load options closed without changes because its "
                       "session or ROM file is no longer active"));
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps);
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewSurvivesTransientVisitsAndAppliesOnlyToOwner) {
  ScopedImGuiContext imgui;
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&]() {
    core::FeatureFlags::get() = saved_flags;
  };
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_transient_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  auto* session_b = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session_b, nullptr);
  const bool maps_b = session_b->feature_flags.overworld.kSaveOverworldMaps;
  manager->SwitchToSession(0);
  const auto owner_id = manager->GetCurrentSessionId();
  const bool maps_a = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  manager->ShowRomLoadOptions();
  bool visited_b = false;
  LyraActionCallbackEditor callback([&]() {
    visited_b = true;
    EXPECT_NE(manager->GetCurrentSessionId(), owner_id);
    EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
    return absl::OkStatus();
  });
  session_b->editors.active_editors_.push_back(&callback);
  absl::Cleanup remove_callback = [&]() {
    auto& editors = session_b->editors.active_editors_;
    editors.erase(std::remove(editors.begin(), editors.end(), &callback),
                  editors.end());
  };
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(visited_b);
  EXPECT_EQ(manager->GetCurrentSessionId(), owner_id);
  ASSERT_TRUE(frames.Press(tr("Save overworld maps"), "Overworld"));
  // A review starts with Remember ticked only when the file already has a
  // stored choice, and this one has none.
  ASSERT_TRUE(frames.Press(tr("Remember for this ROM file")));
  ASSERT_TRUE(frames.Press(absl::StrFormat("%s Apply", ICON_MD_CHECK)));

  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, !maps_a);
  const auto& choices = manager->user_settings().prefs().rom_load_choices;
  ASSERT_EQ(choices.size(), 1u);
  const auto key_a = RomLoadOptionsDialog::RomChoiceKey(rom_a.string());
  ASSERT_TRUE(choices.contains(key_a));
  const auto remembered =
      RomLoadOptionsDialog::DecodeRememberedChoice(choices.at(key_a));
  ASSERT_TRUE(remembered.has_value());
  EXPECT_EQ(remembered->options.save_overworld_maps, !maps_a);
  EXPECT_FALSE(
      choices.contains(RomLoadOptionsDialog::RomChoiceKey(rom_b.string())));
  EXPECT_EQ(session_b->feature_flags.overworld.kSaveOverworldMaps, maps_b);
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsReviewSurvivesAnotherSessionsIndexCompaction) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_compact_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  const auto owner_id = manager->GetCurrentSessionId();
  manager->ShowRomLoadOptions();
  ASSERT_TRUE(frames.Run());

  manager->session_coordinator()->CloseSession(0);

  EXPECT_EQ(manager->GetCurrentSessionId(), owner_id);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_TRUE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Cancel")));
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsFirstOpenInterruptionKeepsFlagsAndRemembersNothing) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_first_open_interrupt"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  const bool maps_a = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  ASSERT_TRUE(frames.Run());

  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));

  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
  manager->SwitchToSession(0);
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_a);
}

TEST(EditorManagerProjectActionsTest,
     LoadOptionsFirstOpenStaleOwnerShowsPostLoadPicker) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().default_editor = 0;
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_first_open_stale"));
  const auto rom_a = temp.path / "a.sfc";
  WriteRomFile(rom_a);
  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_TRUE(frames.Run());
  manager->SetCurrentEditor(nullptr);
  manager->ui_coordinator()->SetDashboardBehavior(StartupVisibility::kShow);
  manager->ui_coordinator()->SetEditorSelectionVisible(false);

  manager->GetCurrentRom()->set_filename((temp.path / "saved-as.sfc").string());

  EXPECT_FALSE(frames.Run());
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_TRUE(manager->ui_coordinator()->IsEditorSelectionVisible());
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
}

TEST(EditorManagerProjectActionsTest,
     RememberedLoadOptionsToastCannotReviewAnotherRomOrReopenedSession) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_toast_owner"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a);
  WriteRomFile(rom_b);
  Rom probe;
  ASSERT_OK(probe.LoadFromFile(rom_a.string()));
  const auto key_a = RomLoadOptionsDialog::RomChoiceKey(rom_a.string());
  const auto encoded = RomLoadOptionsDialog::EncodeRememberedChoice(
      RomLoadOptionsDialog::LoadOptions{},
      zelda3::OverworldVersionHelper::GetAsmVersion(probe));
  manager->user_settings().prefs().rom_load_choices[key_a] = encoded;
  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  const auto owner_id = manager->GetCurrentSessionId();
  std::function<void()> change;
  for (size_t i = 0; i < manager->toast_manager()->pending_count(); ++i) {
    const auto* toast = manager->toast_manager()->GetPendingToast(i);
    if (toast->message == "Opened with this ROM's remembered load options") {
      change = toast->on_action;
    }
  }
  ASSERT_TRUE(static_cast<bool>(change));
  change();
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Cancel")));

  ASSERT_OK(manager->OpenRomOrProject(
      rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  const bool maps_b = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
  change();
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_EQ(core::FeatureFlags::get().overworld.kSaveOverworldMaps, maps_b);
  EXPECT_EQ(manager->user_settings().prefs().rom_load_choices.size(), 1u);
  EXPECT_EQ(manager->user_settings().prefs().rom_load_choices.at(key_a),
            encoded);

  manager->SwitchToSession(0);
  change();
  ASSERT_TRUE(frames.Run());
  ASSERT_TRUE(frames.Press(tr("Cancel")));
  manager->CloseRom();
  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_NE(manager->GetCurrentSessionId(), owner_id);
  change();
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
}

// The dialog an interactive open shows belongs to the new session. Switching
// to an older session closes it without changing either session. The tail
// expansion checkbox is used because it draws at the dialog's root even when
// the advanced sections are collapsed.
TEST(EditorManagerProjectActionsTest,
     LoadOptionsAfterOpenClosesWhenAnOlderSessionBecomesActive) {
  ScopedImGuiContext imgui;
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&]() {
    core::FeatureFlags::get() = saved_flags;
  };
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  LoadOptionsDialogFrames frames(*manager);
  ScopedTempDir temp(MakeTempDir("yaze_load_options_open_switch"));
  const auto rom_a = temp.path / "a.sfc";
  const auto rom_b = temp.path / "b.sfc";
  WriteRomFile(rom_a, "OPEN SWITCH A");
  WriteRomFile(rom_b, "OPEN SWITCH B");
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  EXPECT_FALSE(frames.Run());
  auto tail = [&manager](size_t index) {
    return static_cast<RomSession*>(
               manager->session_coordinator()->GetSession(index))
        ->feature_flags.overworld.kEnableSpecialWorldExpansion;
  };
  const bool tail_a = tail(0);

  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  ASSERT_TRUE(manager->IsRomLoadOptionsOpen());
  ASSERT_TRUE(frames.Run());
  const bool tail_b = tail(1);
  ASSERT_TRUE(frames.Press(tr("Enable special world tail (0xA0-0xBF)")));

  manager->SwitchToSession(0);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_EQ(tail(0), tail_a);
  EXPECT_EQ(tail(1), tail_b);
  EXPECT_TRUE(manager->user_settings().prefs().rom_load_choices.empty());
  EXPECT_TRUE(HasToast(*manager,
                       "ROM load options closed without changes because "
                       "another session became active"));

  manager->SwitchToSession(1);
  EXPECT_FALSE(manager->IsRomLoadOptionsOpen());
  EXPECT_FALSE(frames.Run());
  EXPECT_EQ(tail(1), tail_b);
}

TEST(RomLoadOptionsDialogTest, ApplyGuardRejectsBeforeAnyFlagMutation) {
  ScopedImGuiContext imgui;
  ImGui::GetIO().IniFilename = nullptr;
  const core::FeatureFlags::Flags saved_flags = core::FeatureFlags::get();
  absl::Cleanup restore_flags = [&]() {
    core::FeatureFlags::get() = saved_flags;
  };
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
  RomLoadOptionsDialog dialog;
  dialog.Open(nullptr, "test.sfc", false);
  // The selected preset enables map writes; a stale owner must not apply it.
  ASSERT_TRUE(dialog.GetOptions().save_overworld_maps);
  bool confirmed = false;
  int guard_calls = 0;
  dialog.SetConfirmCallback([&](const auto&) { confirmed = true; });
  dialog.SetApplyGuard([&]() {
    ++guard_calls;
    return false;
  });
  bool open = true;
  const auto frame = [&]() {
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    dialog.Draw(&open);
    ImGui::Render();
  };
  frame();
  const auto title = absl::StrFormat("%s ROM Load Options", ICON_MD_SETTINGS);
  auto* window = ImGui::FindWindowByName(title.c_str());
  ASSERT_NE(window, nullptr);
  ImGui::ActivateItemByID(
      window->GetID(absl::StrFormat("%s Continue", ICON_MD_CHECK).c_str()));
  frame();

  EXPECT_EQ(guard_calls, 1);
  EXPECT_FALSE(confirmed);
  EXPECT_FALSE(dialog.WasConfirmed());
  EXPECT_FALSE(open);
  EXPECT_FALSE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
}

TEST(EditorManagerProjectActionsTest,
     FailedProjectAssetLoadRestoresInitiatingSession) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_creation_asset_rollback"));
  const auto rom_a = temp_dir.path / "a.sfc";
  const auto rom_b = temp_dir.path / "b.sfc";
  const auto invalid_rom = temp_dir.path / "invalid-assets.sfc";
  const auto project_path = temp_dir.path / "must-not-exist.yaze";
  WriteRomFile(rom_a, "ROLLBACK SESSION A");
  WriteRomFile(rom_b, "ROLLBACK SESSION B");
  WriteRomFile(invalid_rom, "ROLLBACK INVALID");

  ASSERT_OK(manager->OpenRomOrProject(rom_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);
  const size_t initiating_session_id = manager->GetCurrentSessionId();
  const size_t previous_session_count =
      manager->session_coordinator()->GetTotalSessionCount();

  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  const auto status =
      manager->CreateNewProjectFromRom("Vanilla ROM Hack", invalid_rom.string(),
                                       "Must Roll Back", project_path.string());

  EXPECT_FALSE(status.ok());
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(),
            previous_session_count);
  EXPECT_EQ(manager->GetCurrentSessionId(), initiating_session_id);
  EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
  EXPECT_FALSE(std::filesystem::exists(project_path));
}

TEST(EditorManagerProjectActionsTest,
     FailedFirstAssetLoadCanReturnToZeroAndReopen) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());

  ScopedTempDir temp_dir(MakeTempDir("yaze_first_asset_rollback"));
  const auto invalid_rom = temp_dir.path / "invalid-assets.sfc";
  const auto later_rom = temp_dir.path / "later.sfc";
  WriteRomFile(invalid_rom, "FIRST INVALID");
  WriteRomFile(later_rom, "LATER VALID");

  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  EXPECT_FALSE(manager->OpenRomOrProject(invalid_rom.string()).ok());
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 0u);

  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager->OpenRomOrProject(later_rom.string()));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_NE(manager->GetCurrentRom()->title().find("LATER VALID"),
            std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     ProjectRomReloadReplacesActiveSessionInPlace) {
  ScopedImGuiContext imgui;
  gfx::PaletteManager::Get().ResetForTesting();
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_rom_reload"));
  const auto rom_path = temp_dir.path / "game.sfc";
  const auto project_path = temp_dir.path / "game.yaze";
  WriteRomFile(rom_path, "BEFORE RELOAD");
  WriteProjectFile(project_path, "Reload Project", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  Rom* const rom_address = manager->GetCurrentRom();
  auto* const game_data_address = manager->GetCurrentGameData();
  ASSERT_TRUE(gfx::PaletteManager::Get().IsSessionActive(game_data_address));
  const size_t session_count =
      manager->session_coordinator()->GetTotalSessionCount();
  // Project-setting edits block reload (see ReloadRetainsUnsavedProjectSettings),
  // so an in-place reload is exercised on a clean session.
  ASSERT_FALSE(manager->IsCurrentProjectDirty());
  WriteRomFile(rom_path, "AFTER RELOAD");
  ASSERT_OK(manager->ReloadProjectRom());
  EXPECT_EQ(manager->GetCurrentRom(), rom_address);
  EXPECT_EQ(manager->GetCurrentGameData(), game_data_address);
  EXPECT_TRUE(gfx::PaletteManager::Get().IsSessionActive(game_data_address));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(),
            session_count);
  EXPECT_NE(manager->GetCurrentRom()->title().find("AFTER RELOAD"),
            std::string::npos);
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->project_management_panel()->IsProjectDirty());

  manager.reset();
  gfx::PaletteManager::Get().ResetForTesting();
}

TEST(EditorManagerProjectActionsTest,
     ProjectRomSwapRejectsAnotherSessionsBackingFile) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_rom_swap_owner"));
  const auto rom_a = temp_dir.path / "a.sfc";
  const auto rom_b = temp_dir.path / "b.sfc";
  const auto project_path = temp_dir.path / "a.yaze";
  WriteRomFile(rom_a, "SWAP OWNER A");
  WriteRomFile(rom_b, "SWAP OWNER B");
  WriteProjectFile(project_path, "Swap Owner Project", rom_a);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->OpenRomOrProject(rom_b.string()));
  manager->SwitchToSession(0);

  const std::string descriptor_before = ReadFile(project_path);
  EXPECT_EQ(manager->SwapProjectRom(rom_b.string()).code(),
            absl::StatusCode::kAlreadyExists);
  EXPECT_EQ(ReadFile(project_path), descriptor_before);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentProject()->rom_filename, rom_a.string()));
}

TEST(EditorManagerProjectActionsTest,
     ReopeningProjectManagementPreservesPanelDirtyState) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_project_panel_dirty_reopen"));
  const auto rom_path = temp_dir.path / "game.sfc";
  WriteRomFile(rom_path, "PANEL DIRTY ROM");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  auto* panel = manager->project_management_panel();
  ASSERT_NE(panel, nullptr);
  panel->SetProjectDirty(true);

  manager->ShowProjectManagement();
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_TRUE(panel->IsProjectDirty());
}

// Opt-in because this invokes the configured external build, not a fake script.
// The full authoring folder is copied; the supplied project is never written.
TEST(OracleProjectBuildAcceptance, SavedProjectBuildsFromProductCallback) {
  const char* input = std::getenv("YAZE_TEST_PROJECT_BUILD_FILE");
  if (!input || !*input) {
    GTEST_SKIP()
        << "Set YAZE_TEST_PROJECT_BUILD_FILE to a configured disposable "
           "Oracle authoring project";
  }
  ScopedImGuiContext imgui;
  ScopedTempDir temp(MakeTempDir("yaze_project_build_acceptance"));
  const std::filesystem::path source_project(input);
  const auto copy = temp.path / "authoring";
  std::filesystem::copy(source_project.parent_path(), copy,
                        std::filesystem::copy_options::recursive);
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(
      manager->OpenRomOrProject((copy / source_project.filename()).string()));
  const auto* project = manager->GetCurrentProject();
  const auto rom_path = project->GetAbsolutePath(project->rom_filename);
  const auto output_path = project->GetAbsolutePath(project->build_target);
  ASSERT_NE(rom_path, output_path);
  ASSERT_FALSE(std::filesystem::exists(output_path));
  const auto source_bytes = ReadFile(rom_path);
  auto start = ContentRegistry::Context::start_build_workflow_callback();
  ASSERT_TRUE(start);
  start();
  ASSERT_EQ(ContentRegistry::Context::build_workflow_status().state,
            ProjectWorkflowState::kRunning)
      << ContentRegistry::Context::build_workflow_status().detail;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::minutes(3);
  while (std::chrono::steady_clock::now() < deadline &&
         ContentRegistry::Context::build_workflow_status().state ==
             ProjectWorkflowState::kRunning) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
    ImGui::NewFrame();
    const auto update = manager->Update();
    ImGui::Render();
    ASSERT_OK(update);
  }
  const auto status = ContentRegistry::Context::build_workflow_status();
  std::cout << ContentRegistry::Context::build_workflow_log() << std::endl;
  ASSERT_EQ(status.state, ProjectWorkflowState::kSuccess)
      << status.detail << "\n"
      << status.output_tail;
  ASSERT_TRUE(std::filesystem::exists(output_path));
  EXPECT_EQ(ReadFile(rom_path), source_bytes);
  EXPECT_GT(std::filesystem::file_size(output_path), 512u * 1024u);
  Rom compiled;
  ASSERT_OK(compiled.LoadFromFile(output_path));
  EXPECT_NE(compiled.vector(), manager->GetCurrentRom()->vector());
}

TEST(EditorManagerProjectActionsTest,
     EditorControlReportsActualIdentityAndRejectsBadProject) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp_dir(MakeTempDir("yaze_editor_control_identity"));
  const auto rom = temp_dir.path / "game.sfc";
  const auto project = temp_dir.path / "game.yaze";
  WriteRomFile(rom);
  WriteProjectFile(project, "Control Project", rom);
  auto opened = nlohmann::json::parse(manager->ExecuteEditorControl(
      nlohmann::json({{"command", "project.open"}, {"path", project.string()}})
          .dump()));
  ASSERT_EQ(opened["status"], "ok") << opened.dump();
  EXPECT_EQ(opened["project_path"], project.string());
  EXPECT_EQ(opened["state"]["rom_path"], rom.string());
  EXPECT_EQ(opened["state"]["project_path"], project.string());
  auto* original_rom = manager->GetCurrentRom();
  const auto original_session = manager->GetCurrentSessionId();
  const auto bad_project = temp_dir.path / "missing-rom.yaze";
  WriteProjectFile(bad_project, "Bad Project", temp_dir.path / "missing.sfc");
  auto rejected = nlohmann::json::parse(manager->ExecuteEditorControl(
      nlohmann::json(
          {{"command", "project.open"}, {"path", bad_project.string()}})
          .dump()));
  EXPECT_EQ(rejected["status"], "error");
  EXPECT_EQ(rejected["state"]["project_path"], project.string());
  EXPECT_EQ(rejected["state"]["rom_path"], rom.string());
  EXPECT_EQ(manager->GetCurrentRom(), original_rom);
  EXPECT_EQ(manager->GetCurrentSessionId(), original_session);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
}

TEST(EditorManagerProjectActionsTest,
     EditorControlRejectsDirtyRomWithoutDiscardOrDialog) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp_dir(MakeTempDir("yaze_editor_control_dirty"));
  const auto rom = temp_dir.path / "game.sfc";
  WriteRomFile(rom);
  ASSERT_OK(manager->OpenRomOrProject(rom.string()));
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto before = manager->GetCurrentRom()->vector();
  auto rejected = nlohmann::json::parse(manager->ExecuteEditorControl(
      nlohmann::json({{"command", "project.open"},
                      {"path", (temp_dir.path / "next.yaze").string()}})
          .dump()));
  EXPECT_EQ(rejected["http_status"], 409);
  EXPECT_EQ(rejected["state"]["unsaved"], true);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), before);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
}

TEST(EditorManagerProjectActionsTest,
     EditorControlCapturesLiveProjectDraftBeforeGuard) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir temp_dir(MakeTempDir("yaze_editor_control_draft"));
  const auto rom = temp_dir.path / "game.sfc";
  const auto project = temp_dir.path / "game.yaze";
  WriteRomFile(rom);
  WriteProjectFile(project, "Original", rom);
  ASSERT_OK(manager->OpenRomOrProject(project.string()));
  manager->ShowProjectFileEditor();
  const auto draft = MakeModifiedProjectDraft(
      manager->project_file_editor(), manager->GetCurrentProject(),
      ProjectFileContents("Unsaved Draft", rom));
  auto rejected = nlohmann::json::parse(manager->ExecuteEditorControl(
      nlohmann::json({{"command", "project.open"},
                      {"path", (temp_dir.path / "next.yaze").string()}})
          .dump()));
  EXPECT_EQ(rejected["http_status"], 409);
  EXPECT_EQ(rejected["state"]["unsaved"], true);
  EXPECT_EQ(manager->project_file_editor()->CaptureState().text, draft.text);
  EXPECT_TRUE(manager->project_file_editor()->CaptureState().modified);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
}

TEST(EditorManagerProjectActionsTest,
     EditorControlRejectsMalformedAndOutOfRangeCommands) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  for (const auto* request :
       {"{", R"({"command":"shell"})",
        // With no ROM loaded the cap is kMaxExpandedDungeonRooms (336), so
        // 336 is the first out-of-range room ID.
        R"({"command":"dungeon.select","room":336})",
        R"({"command":"dungeon.select","room":-1})",
        R"({"command":"dungeon.select","room":1.5})",
        R"({"command":"project.open","path":"relative.yaze"})",
        R"({"command":"atlas.focus","map_id":999})",
        R"({"command":"atlas.focus","room_id":336})",
        R"({"command":"atlas.focus","map_id":1,"room_id":2})"}) {
    const auto response =
        nlohmann::json::parse(manager->ExecuteEditorControl(request));
    EXPECT_EQ(response["http_status"], 400) << request;
    EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  }
}

TEST_F(EditorControlRomSwapTest, OpensAQueuedPrivateRomById) {
  ASSERT_NE(manager_->GetCurrentProject(), nullptr);
  const auto queue =
      core::ProposalQueueDirectory(*manager_->GetCurrentProject());
  const auto offer = core::OfferPrivateRomToQueue(
      queue, rom_path_, candidate_path_, {.id = "picture-review"});
  ASSERT_TRUE(offer.ok()) << offer.status();
  const nlohmann::json request = {{"command", "proposal.open_queued"},
                                  {"id", "picture-review"},
                                  {"kind", "private_rom"},
                                  {"project", project_path_.string()}};

  auto wrong_id = request;
  wrong_id["id"] = "other";
  EXPECT_NE(Execute(wrong_id).value("status", ""), "ok");
  auto wrong_project = request;
  wrong_project["project"] = (temp_dir_.path / "elsewhere.yaze").string();
  EXPECT_NE(Execute(wrong_project).value("status", ""), "ok");

  const auto response = Execute(request);
  EXPECT_EQ(response.value("status", ""), "ok") << response.dump(2);
  EXPECT_EQ(response.value("id", ""), "picture-review");
  EXPECT_EQ(response.value("kind", ""), "private_rom");

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 900);
  io.DeltaTime = 1.0f / 60.0f;
  ImGui::NewFrame();
  manager_->DrawPrivateRomDiffForReview();
  ImGui::Render();
  EXPECT_NE(
      ImGui::FindWindowByName("Private ROM comparison###PrivateRomComparison"),
      nullptr);
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest,
       PrivateRomComparisonOpensOverUnsavedRoomsButWillNotExport) {
  const auto offer = core::OfferPrivateRomToQueue(temp_dir_.path / "proposals",
                                                  rom_path_, candidate_path_);
  ASSERT_TRUE(offer.ok()) << offer.status();
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  dungeon->rooms()[0].SetPalette(0x2A);
  ASSERT_TRUE(dungeon->HasPendingDungeonChanges());
  ASSERT_EQ(manager_->GetCurrentRom()->vector(), rom_before_);
  // Looking is always allowed. A byte export would leave out the unsaved room,
  // so that alone still asks for a save.
  ASSERT_OK(manager_->OpenPrivateRomDiffForReview(*offer));
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 900);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&]() {
    ImGui::NewFrame();
    manager_->DrawPrivateRomDiffForReview();
    ImGui::Render();
  };
  draw();
  auto* view = ImGui::FindWindowByName("###PrivateRomComparison");
  ASSERT_NE(view, nullptr);
  ImGui::ActivateItemByID(view->GetID("Select applicable"));
  draw();
  const auto copy = temp_dir_.path / "without_room.sfc";
  {
    util::ScopedSaveFileDialogResultForTesting dialog(copy.string());
    ImGui::ActivateItemByID(view->GetID("Save merged copy…"));
    draw();
    EXPECT_FALSE(dialog.consumed());
  }
  EXPECT_FALSE(std::filesystem::exists(copy));
  EXPECT_TRUE(dungeon->HasPendingDungeonChanges());
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before_);
  manager_->Quit();
  EXPECT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->CancelPendingUnsavedSessionAction();
}

TEST_F(EditorControlRomSwapTest,
       PrivateRomExportChecksNewPaletteEditsAndKeepsBufferedRomChanges) {
  const auto offer = core::OfferPrivateRomToQueue(temp_dir_.path / "proposals",
                                                  rom_path_, candidate_path_);
  ASSERT_TRUE(offer.ok()) << offer.status();
  // Edits already represented in the ROM image are part of the copy.
  constexpr size_t changed_pc = 0x30;
  const auto* before = manager_->GetCurrentRom();
  const uint8_t changed = before->vector()[changed_pc] ^ 0x7F;
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(changed_pc, changed));
  const auto buffered = manager_->GetCurrentRom()->vector();
  ASSERT_OK(manager_->OpenPrivateRomDiffForReview(*offer));
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 900);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&]() {
    ImGui::NewFrame();
    manager_->DrawPrivateRomDiffForReview();
    ImGui::Render();
  };
  draw();
  auto* view =
      ImGui::FindWindowByName("Private ROM comparison###PrivateRomComparison");
  ASSERT_NE(view, nullptr);
  ImGui::ActivateItemByID(view->GetID("Select applicable"));
  draw();
  const auto save_copy = [&](const std::filesystem::path& path) {
    util::ScopedSaveFileDialogResultForTesting dialog(path.string());
    ImGui::ActivateItemByID(view->GetID("Save merged copy…"));
    draw();
    return dialog.consumed();
  };
  const auto first = temp_dir_.path / "buffered.sfc";
  EXPECT_TRUE(save_copy(first));
  ASSERT_TRUE(std::filesystem::exists(first));
  ASSERT_EQ(static_cast<uint8_t>(ReadFile(first).at(changed_pc)), changed);

  auto* data = manager_->GetCurrentGameData();
  ASSERT_NE(data, nullptr);
  auto* group = data->palette_groups.get_group("dungeon_main");
  ASSERT_NE(group, nullptr);
  group->clear();
  gfx::SnesPalette palette;
  palette.AddColor(gfx::SnesColor(0x0100));
  group->AddPalette(palette);
  auto& palettes = gfx::PaletteManager::Get();
  palettes.Initialize(data);
  absl::Cleanup reset = [&palettes]() {
    palettes.ResetForTesting();
  };
  ASSERT_OK(palettes.SetColor("dungeon_main", 0, 0, gfx::SnesColor(0x1111)));
  ASSERT_TRUE(palettes.HasUnsavedChanges(data));
  ASSERT_EQ(manager_->GetCurrentRom()->vector(), buffered);

  const auto stale_copy = temp_dir_.path / "stale.sfc";
  EXPECT_FALSE(save_copy(stale_copy));
  EXPECT_FALSE(std::filesystem::exists(stale_copy));
  EXPECT_TRUE(palettes.HasUnsavedChanges(data));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), buffered);
}

// The test inputs have four separate ranges in file order: conflict, two
// applicable bytes, then an already-applied byte. Select just the first usable
// row through the same ImGui checkbox the editor draws.
void VerifySelectiveRomCopy(EditorManager& manager,
                            const core::ProposalQueueEntry& offer,
                            const std::filesystem::path& output,
                            size_t selected_pc, uint8_t selected_value) {
  const auto before = manager.GetCurrentRom()->vector();
  ASSERT_LT(selected_pc, before.size());
  ASSERT_NE(before[selected_pc], selected_value);
  const auto current_path = manager.GetCurrentRom()->filename();
  ASSERT_NE(manager.GetCurrentProject(), nullptr);
  const auto project_path = manager.GetCurrentProject()->filepath;
  const auto source_session = manager.GetCurrentSessionId();
  const auto initial_sessions =
      manager.session_coordinator()->GetTotalSessionCount();
  ASSERT_FALSE(std::filesystem::exists(output));
  ASSERT_OK(manager.OpenPrivateRomDiffForReview(offer));

  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 900);
  io.DeltaTime = 1.0f / 60.0f;
  const auto draw = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(780, 740));
    manager.DrawPrivateRomDiffForReview();
    ImGui::Render();
  };
  draw();
  auto* view =
      ImGui::FindWindowByName("Private ROM comparison###PrivateRomComparison");
  ASSERT_NE(view, nullptr);
  const auto activate = [&](ImGuiID id) {
    ImGui::ActivateItemByID(id);
    draw();
  };
  const ImGuiID range_table = view->GetID("##rom_ranges");
  const ImGuiID second_row = ImGui::GetIDWithSeed(1, range_table);
  activate(ImGui::GetIDWithSeed("##include", nullptr, second_row));
  {
    util::ScopedSaveFileDialogResultForTesting dialog(output.string());
    activate(view->GetID("Save merged copy…"));
    ASSERT_TRUE(dialog.consumed());
  }
  auto expected = before;
  expected[selected_pc] = selected_value;
  const auto exported = util::ReadBinaryFile(output.string());
  ASSERT_TRUE(exported.ok()) << exported.status();
  ASSERT_EQ(*exported, expected);
  ASSERT_EQ(manager.GetCurrentSessionId(), source_session);
  ASSERT_EQ(manager.GetCurrentRom()->vector(), before);

  // The playtest consumes the exported bytes without switching editor sessions.
  ASSERT_FALSE(manager.emulator().IsEmulatorReady());
  auto tampered = expected;
  tampered[selected_pc] ^= 1;
  ASSERT_OK(util::WriteBinaryFile(output.string(), tampered));
  activate(view->GetID("Playtest merged copy"));
  EXPECT_FALSE(manager.emulator().IsEmulatorReady());
  ASSERT_OK(util::WriteBinaryFile(output.string(), expected));
  activate(view->GetID("Playtest merged copy"));
  ASSERT_TRUE(manager.emulator().IsEmulatorReady());
  EXPECT_EQ(manager.emulator().snes().memory().cart_read(
                static_cast<uint8_t>(selected_pc / 0x8000),
                static_cast<uint16_t>(0x8000 | (selected_pc & 0x7fff))),
            selected_value);
  EXPECT_EQ(manager.GetCurrentSessionId(), source_session);
  EXPECT_EQ(manager.GetCurrentRom()->vector(), before);
  activate(view->GetID("Playtest private ROM"));
  draw();
  auto* confirmation = ImGui::FindWindowByName("Replace current playtest?");
  ASSERT_NE(confirmation, nullptr);
  ASSERT_TRUE(confirmation->Active);
  activate(confirmation->GetID("Cancel"));
  EXPECT_EQ(LoadedLoRomSha256(manager, expected.size()),
            core::ComputeSourceArtifactSha256(
                std::string(expected.begin(), expected.end())));
  activate(view->GetID("Playtest private ROM"));
  draw();
  activate(confirmation->GetID("Restart playtest"));
  EXPECT_EQ(LoadedLoRomSha256(manager, expected.size()),
            offer.candidate_sha256);
  EXPECT_EQ(manager.GetCurrentSessionId(), source_session);

  activate(view->GetID("Open merged copy"));
  EXPECT_EQ(manager.session_coordinator()->GetTotalSessionCount(),
            initial_sessions + 1);
  EXPECT_NE(manager.GetCurrentSessionId(), source_session);
  EXPECT_EQ(manager.GetCurrentRom()->filename(), output.string());
  EXPECT_EQ(manager.GetCurrentRom()->vector(), expected);
  const auto state = nlohmann::json::parse(
      manager.ExecuteEditorControl(R"({"command":"status"})"))["state"];
  const auto& sessions = state["sessions"];
  EXPECT_TRUE(
      std::any_of(sessions.begin(), sessions.end(), [&](const auto& item) {
        return item["session_id"] == source_session &&
               item["rom_path"] == current_path &&
               item["project_path"] == project_path && item["active"] == false;
      }));
  ::testing::Test::RecordProperty("source_session",
                                  static_cast<int>(source_session));
  ::testing::Test::RecordProperty(
      "merged_session", static_cast<int>(manager.GetCurrentSessionId()));
}

TEST_F(EditorControlRomSwapTest,
       PrivateRomSelectedRangeReopensInSeparateSession) {
  const auto baseline = temp_dir_.path / "baseline.sfc";
  auto base = rom_before_;
  base[0x10] = 1;  // Current-only edit.
  base[0x20] = 2;  // Conflict.
  base[0x50] = 5;  // Already in current.
  auto candidate = base;
  candidate[0x20] = 9;
  candidate[0x30] = 3;
  candidate[0x40] = 4;
  candidate[0x50] = rom_before_[0x50];
  ASSERT_OK(util::WriteBinaryFile(baseline.string(), base));
  ASSERT_OK(util::WriteBinaryFile(candidate_path_.string(), candidate));
  const auto offer = core::OfferPrivateRomToQueue(temp_dir_.path / "proposals",
                                                  baseline, candidate_path_);
  ASSERT_TRUE(offer.ok()) << offer.status();
  VerifySelectiveRomCopy(*manager_, *offer, temp_dir_.path / "one-byte.sfc",
                         0x30, candidate[0x30]);
  const auto expect_source = [](const std::filesystem::path& path,
                                const std::vector<uint8_t>& expected) {
    const auto bytes = util::ReadBinaryFile(path.string());
    ASSERT_TRUE(bytes.ok()) << bytes.status();
    EXPECT_EQ(*bytes, expected) << path;
  };
  expect_source(rom_path_, rom_before_);
  expect_source(baseline, base);
  expect_source(candidate_path_, candidate);
  EXPECT_EQ(ReadFile(project_path_), descriptor_before_);
}

TEST_F(EditorControlRomSwapTest, RejectsEachStaleIdentityAndMalformedArgument) {
  const auto request = Request();
  const std::vector<std::pair<std::string, nlohmann::json>> stale_fields = {
      {"pid", request["expected"]["pid"].get<int>() + 1},
      {"session_id", request["expected"]["session_id"].get<size_t>() + 1},
      {"project_path", (temp_dir_.path / "other.yaze").string()},
      {"rom_path", candidate_path_.string()},
      {"rom_sha256", std::string(64, '0')}};
  for (const auto& [field, value] : stale_fields) {
    SCOPED_TRACE(field);
    auto changed = request;
    changed["expected"][field] = value;
    const auto rejected = Execute(changed);
    EXPECT_EQ(rejected["http_status"], 409) << rejected.dump();
    EXPECT_EQ(rejected["state"], request["expected"]);
    ExpectUnchanged();
  }
  const std::vector<std::pair<std::string, nlohmann::json>> invalid_fields = {
      {"pid", true},
      {"session_id", 1.5},
      {"pid", -1},
      {"pid", 0},
      {"project_path", "relative.yaze"},
      {"rom_path", nullptr},
      {"rom_sha256", std::string(64, 'A')}};
  for (const auto& [field, value] : invalid_fields) {
    SCOPED_TRACE(field);
    auto changed = request;
    changed["expected"][field] = value;
    EXPECT_EQ(Execute(changed)["http_status"], 400);
    ExpectUnchanged();
  }
  for (const auto* field :
       {"pid", "session_id", "project_path", "rom_path", "rom_sha256"}) {
    auto changed = request;
    changed["expected"].erase(field);
    EXPECT_EQ(Execute(changed)["http_status"], 400) << field;
  }
  for (const auto* field : {"expected", "candidate_sha256", "path"}) {
    auto changed = request;
    changed.erase(field);
    EXPECT_EQ(Execute(changed)["http_status"], 400) << field;
  }
  auto changed = request;
  changed["candidate_sha256"] = "bad digest";
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  changed = request;
  changed["path"] = "relative.sfc";
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  ExpectUnchanged();
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
}

TEST_F(EditorControlRomSwapTest, StencilRefusesBeforeTouchingTheEditor) {
  const auto stencil_path = temp_dir_.path / "stencil.json";
  const auto write_stencil = [&](const std::string& schema) {
    std::ofstream(stencil_path, std::ios::binary | std::ios::trunc)
        << nlohmann::json(
               {{"schema", schema},
                {"map_id", 0x98},
                {"cells",
                 {{{"x", 0}, {"y", 0}, {"expected", 1}, {"proposed", 2}}}}})
               .dump();
    return core::ComputeSourceArtifactSha256(ReadFile(stencil_path));
  };
  const nlohmann::json request = {
      {"command", "overworld.stencil.apply"},
      {"path", stencil_path.string()},
      {"stencil_sha256", write_stencil("yaze.overworld_tile16_stencil.v1")},
      {"expected", State()}};

  auto changed = request;
  changed["stencil_sha256"] = std::string(64, '0');
  EXPECT_EQ(Execute(changed)["http_status"], 409);
  changed = request;
  changed["expected"]["pid"] = request["expected"]["pid"].get<int>() + 1;
  EXPECT_EQ(Execute(changed)["http_status"], 409);
  changed = request;
  changed["path"] = "relative.json";
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  changed = request;
  changed["path"] = (temp_dir_.path / "missing.json").string();
  EXPECT_EQ(Execute(changed)["http_status"], 422);
  {
    const auto bad_cell = temp_dir_.path / "stencil-cell.json";
    std::ofstream(bad_cell, std::ios::binary | std::ios::trunc)
        << nlohmann::json(
               {{"schema", "yaze.overworld_tile16_stencil.v1"},
                {"map_id", 0x98},
                {"cells",
                 {{{"x", 32}, {"y", 0}, {"expected", 1}, {"proposed", 2}}}}})
               .dump();
    changed = request;
    changed["path"] = bad_cell.string();
    changed["stencil_sha256"] =
        core::ComputeSourceArtifactSha256(ReadFile(bad_cell));
    const auto refused = Execute(changed);
    EXPECT_EQ(refused["http_status"], 400) << refused.dump();
  }
  changed = request;
  changed["stencil_sha256"] = write_stencil("other.schema");
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  write_stencil("yaze.overworld_tile16_stencil.v1");

  manager_->ShowProjectFileEditor();
  const auto draft = MakeModifiedProjectDraft(
      manager_->project_file_editor(), manager_->GetCurrentProject(),
      ProjectFileContents("Unsaved Draft", rom_path_));
  EXPECT_EQ(Execute(request)["http_status"], 409);
  EXPECT_EQ(manager_->project_file_editor()->CaptureState().text, draft.text);
  ExpectUnchanged();
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
}

TEST_F(EditorControlRomSwapTest, StencilApplyConfirmsProposedTiles) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  }
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  const uint16_t tile = editor->overworld().GetMapTiles(0)[2][8];
  const uint16_t proposed = tile == 1 ? 2 : 1;
  const auto stencil_path = temp_dir_.path / "landed-stencil.json";
  std::ofstream(stencil_path, std::ios::binary | std::ios::trunc)
      << nlohmann::json({{"schema", "yaze.overworld_tile16_stencil.v1"},
                         {"map_id", 0},
                         {"cells",
                          {{{"x", 2},
                            {"y", 8},
                            {"expected", tile},
                            {"proposed", proposed}}}}})
             .dump();
  const auto applied =
      Execute({{"command", "overworld.stencil.apply"},
               {"path", stencil_path.string()},
               {"stencil_sha256",
                core::ComputeSourceArtifactSha256(ReadFile(stencil_path))},
               {"expected", State()}});
  ASSERT_EQ(applied["http_status"], 200) << applied.dump();
  EXPECT_EQ(applied["map_id"], 0);
  EXPECT_EQ(applied["cells"], 1);
  EXPECT_EQ(applied["cells_changed"], 1);
  EXPECT_EQ(editor->current_map_id(), 0);
  const auto landed = editor->ReadLiveMapCell(0, 2, 8);
  ASSERT_TRUE(landed.ok()) << landed.status();
  EXPECT_EQ(*landed, proposed);
}

TEST_F(EditorControlRomSwapTest, ProposalOfferRefusesBadRequestsWithoutWrites) {
  const auto packet_path = temp_dir_.path / "proposal.json";
  std::ofstream(packet_path, std::ios::binary | std::ios::trunc)
      << nlohmann::json(
             {{"schema", "yaze.overworld_live_proposal.v1"},
              {"id", "trail-a"},
              {"title", "Trail A"},
              {"map_id", 0x28},
              {"cells",
               {{{"x", 0}, {"y", 0}, {"expected", 1}, {"proposed", 2}}}}})
             .dump();
  const nlohmann::json request = {
      {"command", "proposal.offer"},
      {"path", packet_path.string()},
      {"proposal_sha256",
       core::ComputeSourceArtifactSha256(ReadFile(packet_path))},
      {"expected", State()}};

  auto changed = request;
  changed["proposal_sha256"] = std::string(64, '0');
  EXPECT_EQ(Execute(changed)["http_status"], 409);
  changed = request;
  changed["expected"]["pid"] = request["expected"]["pid"].get<int>() + 1;
  EXPECT_EQ(Execute(changed)["http_status"], 409);
  changed = request;
  changed["path"] = "relative.json";
  EXPECT_EQ(Execute(changed)["http_status"], 400);
  changed = request;
  changed["path"] = (temp_dir_.path / "missing.json").string();
  EXPECT_EQ(Execute(changed)["http_status"], 422);
  for (const auto* field : {"expected", "proposal_sha256", "path"}) {
    changed = request;
    changed.erase(field);
    EXPECT_EQ(Execute(changed)["http_status"], 400) << field;
  }
  ExpectUnchanged();
  EXPECT_FALSE(
      std::filesystem::exists(temp_dir_.path / "feedback-trail-a.json"));
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  const auto status = Execute({{"command", "status"}});
  const auto& commands = status["capabilities"]["commands"];
  EXPECT_NE(std::find(commands.begin(), commands.end(), "proposal.offer"),
            commands.end());
}

TEST_F(EditorControlRomSwapTest, ProposalOfferLoadsImageAttachments) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  const uint16_t tile = editor->overworld().GetMapTiles(0)[2][8];
  const auto dir = temp_dir_.path / "images";
  std::filesystem::create_directories(dir / "attachments");
  auto png = util::EncodeIndexedPng(2, 2, {0, 1, 1, 0},
                                    {{0, 0, 0, 255}, {255, 255, 255, 255}});
  ASSERT_TRUE(png.ok()) << png.status();
  ASSERT_OK(util::WriteBinaryFile((dir / "attachments/a.png").string(), *png));
  const std::string png_sha =
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(png->data()), png->size()));
  auto offer = [&](const std::string& id, const std::string& sha) {
    const auto packet_path = dir / (id + ".json");
    std::ofstream(packet_path, std::ios::binary | std::ios::trunc)
        << nlohmann::json({{"schema", "yaze.overworld_live_proposal.v1"},
                           {"id", id},
                           {"title", "Images"},
                           {"map_id", 0},
                           {"cells",
                            {{{"x", 2},
                              {"y", 8},
                              {"expected", tile},
                              {"proposed", tile == 1 ? 2 : 1}}}},
                           {"attachments",
                            {{{"path", "attachments/a.png"},
                              {"sha256", sha},
                              {"caption", "Before/after"}}}}})
               .dump();
    return Execute({{"command", "proposal.offer"},
                    {"path", packet_path.string()},
                    {"proposal_sha256",
                     core::ComputeSourceArtifactSha256(ReadFile(packet_path))},
                    {"expected", State()}});
  };
  const auto changed = offer("image-changed", std::string(64, '0'));
  EXPECT_EQ(changed["http_status"], 422) << changed.dump();
  EXPECT_EQ(editor->live_proposals().Find("image-changed"), nullptr);

  const auto offered = offer("image-ok", png_sha);
  ASSERT_EQ(offered["http_status"], 200) << offered.dump();
  EXPECT_EQ(offered["id"], "image-ok");
  EXPECT_EQ(offered["attachments"], 1);
  ASSERT_NE(editor->live_proposals().Selected(), nullptr);
  EXPECT_EQ(editor->live_proposals().Selected()->id, "image-ok");
  const auto* proposal = editor->live_proposals().Find("image-ok");
  ASSERT_NE(proposal, nullptr);
  ASSERT_EQ(proposal->attachments.size(), 1u);
  EXPECT_EQ(proposal->attachments[0].width, 2);
  EXPECT_EQ(proposal->attachments[0].caption, "Before/after");
  ASSERT_NE(proposal->attachments[0].rgba, nullptr);
  EXPECT_EQ(proposal->attachments[0].rgba->size(), 16u);
  EXPECT_EQ(editor->overworld().GetMapTiles(0)[2][8], tile);

  const auto outside = temp_dir_.path / "images" / "cell-outside.json";
  std::ofstream(outside, std::ios::binary | std::ios::trunc)
      << nlohmann::json({{"schema", "yaze.overworld_live_proposal.v1"},
                         {"id", "cell-outside"},
                         {"title", "Outside"},
                         {"map_id", 0},
                         {"cells",
                          {{{"x", 32},
                            {"y", 0},
                            {"expected", tile},
                            {"proposed", tile == 1 ? 2 : 1}}}}})
             .dump();
  const auto refused =
      Execute({{"command", "proposal.offer"},
               {"path", outside.string()},
               {"proposal_sha256",
                core::ComputeSourceArtifactSha256(ReadFile(outside))},
               {"expected", State()}});
  EXPECT_EQ(refused["http_status"], 400) << refused.dump();
  EXPECT_EQ(editor->live_proposals().Find("cell-outside"), nullptr);
  EXPECT_EQ(editor->live_proposals().Selected()->id, "image-ok");
}

TEST_F(EditorControlRomSwapTest, RejectsCandidateChangedAfterReceipt) {
  const auto request = Request();
  WriteRomFile(candidate_path_, "CHANGED AFTER RECEIPT");
  const auto rejected = Execute(request);
  EXPECT_EQ(rejected["http_status"], 409) << rejected.dump();
  EXPECT_EQ(rejected["state"], request["expected"]);
  ExpectUnchanged();
  // Status describes the loaded bytes even if their backing file has changed.
  WriteRomFile(rom_path_, "CHANGED ON DISK");
  EXPECT_EQ(State()["rom_sha256"], request["expected"]["rom_sha256"]);
}

TEST_F(EditorControlRomSwapTest, SwapsExactBytesAndReopensPreservedProject) {
  auto request = Request();
  const auto original_bytes = ReadFile(rom_path_);
  const auto candidate_bytes = ReadFile(candidate_path_);
  const auto session_id = manager_->GetCurrentSessionId();
  // Equivalent canonical identities are allowed; textual differences alone
  // must not turn a retained identity into a different editor.
  request["expected"]["project_path"] =
      (temp_dir_.path / "." / "private.yaze").string();
  request["expected"]["rom_path"] =
      (temp_dir_.path / "." / "current.sfc").string();
  const auto response = Execute(request);
  ASSERT_EQ(response["status"], "ok") << response.dump();
  EXPECT_EQ(response["rom_path"], candidate_path_.string());
  EXPECT_EQ(response["rom_sha256"], request["candidate_sha256"]);
  EXPECT_EQ(response["state"]["rom_path"], candidate_path_.string());
  EXPECT_EQ(response["state"]["rom_sha256"], request["candidate_sha256"]);
  EXPECT_EQ(response["state"]["session_id"], session_id);
  EXPECT_EQ(response["state"]["project_path"], project_path_.string());
  EXPECT_EQ(response["state"]["unsaved"], false);
  const auto& commands = response["capabilities"]["commands"];
  EXPECT_NE(std::find(commands.begin(), commands.end(), "project.rom.swap"),
            commands.end());
  EXPECT_NE(ReadFile(project_path_).find("unknown_key=value"),
            std::string::npos);
  EXPECT_NE(ReadFile(project_path_).find("# retain this comment"),
            std::string::npos);
  EXPECT_EQ(ReadFile(rom_path_), original_bytes);
  EXPECT_EQ(ReadFile(candidate_path_), candidate_bytes);
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager_, renderer_.get());
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(project_path_.string()));
  EXPECT_EQ(State()["rom_sha256"], request["candidate_sha256"]);
  EXPECT_EQ(State()["rom_path"], candidate_path_.string());
}

TEST_F(EditorControlRomSwapTest, RejectsLiveRawDraftAndPendingAction) {
  const auto request = Request();
  manager_->ShowProjectFileEditor();
  const auto draft = MakeModifiedProjectDraft(
      manager_->project_file_editor(), manager_->GetCurrentProject(),
      ProjectFileContents("Unsaved Draft", rom_path_));
  EXPECT_EQ(Execute(request)["http_status"], 409);
  EXPECT_EQ(manager_->project_file_editor()->CaptureState().text, draft.text);
  ExpectUnchanged();
  ASSERT_OK(manager_->OpenRomOrProject(candidate_path_.string()));
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  auto clean = draft;
  clean.modified = false;
  manager_->project_file_editor()->RestoreState(clean,
                                                manager_->GetCurrentProject());
  const auto rejected = Execute(request);
  EXPECT_EQ(rejected["http_status"], 409);
  EXPECT_EQ(rejected["state"]["pending_action"], true);
  EXPECT_TRUE(manager_->HasPendingUnsavedSessionAction());
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest, RejectsDraftInInactiveSession) {
  const auto other = temp_dir_.path / "other.sfc";
  WriteRomFile(other, "OTHER SESSION");
  ASSERT_OK(manager_->OpenRomOrProject(other.string()));
  const auto inactive_index = manager_->GetCurrentSessionIndex();
  manager_->SwitchToSession(0);
  ASSERT_EQ(manager_->GetCurrentProject()->filepath, project_path_.string());
  auto* inactive = static_cast<RomSession*>(
      manager_->session_coordinator()->GetSession(inactive_index));
  ASSERT_NE(inactive, nullptr);
  inactive->project_file_editor_state.initialized = true;
  inactive->project_file_editor_state.modified = true;
  inactive->project_file_editor_state.text = "retained inactive draft";
  const auto rejected = Execute(Request());
  EXPECT_EQ(rejected["http_status"], 409) << rejected.dump();
  EXPECT_EQ(inactive->project_file_editor_state.text,
            "retained inactive draft");
  EXPECT_TRUE(inactive->project_file_editor_state.modified);
  ExpectUnchanged();
}

TEST_F(EditorControlRomSwapTest, RejectsLyraDraftThroughRemoteAndGuiPaths) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to the main-project canvas ROM";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  const auto before = manager_->GetCurrentRom()->vector();
  const auto request = Request();
  ASSERT_OK(editor->lyra_canvas_.Create(manager_->GetCurrentProject(),
                                        editor->overworld()));
  ASSERT_TRUE(editor->HasPendingProjectDraftChanges());
  ASSERT_FALSE(manager_->GetCurrentRom()->dirty());
  const auto* document = editor->lyra_canvas_.document();
  EXPECT_EQ(Execute(request)["http_status"], 409);
  EXPECT_EQ(manager_->SwapProjectRom(candidate_path_.string()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(manager_->ReloadProjectRom().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(editor->lyra_canvas_.document(), document);
  EXPECT_TRUE(editor->HasPendingProjectDraftChanges());
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), before);
  EXPECT_EQ(ReadFile(project_path_), descriptor_before_);
  EXPECT_FALSE(std::filesystem::exists(
      manager_->GetCurrentProject()->lyra_terrain_file));
}

TEST_F(EditorControlRomSwapTest, ProposalAcceptWritesOneUndoStepAndFeedback) {
  const char* fixture = std::getenv("YAZE_TEST_ROM_OOS");
  if (!fixture || !*fixture)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM copy";
  std::filesystem::copy_file(fixture, rom_path_,
                             std::filesystem::copy_options::overwrite_existing);
  ASSERT_OK(manager_->ReloadProjectRom());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_FALSE(editor->is_lyra_preview());
  auto cell = [&](int x, int y) -> uint16_t& {
    return editor->overworld().GetMapTiles(0)[x][y];
  };
  const auto other = [](uint16_t tile) -> int {
    return tile == 1 ? 2 : 1;
  };
  // (2,8),(3,8): ready. (4,8): already applied. (5,8): conflict.
  const uint16_t ready_a = cell(2, 8), ready_b = cell(3, 8);
  const uint16_t applied = cell(4, 8), conflict = cell(5, 8);
  const int conflict_expected = conflict == 3 ? 4 : 3;
  const auto packet_path = temp_dir_.path / "accept" / "proposal.json";
  std::filesystem::create_directories(packet_path.parent_path());
  std::ofstream(packet_path, std::ios::binary | std::ios::trunc)
      << nlohmann::json({{"schema", "yaze.overworld_live_proposal.v1"},
                         {"id", "accept-proof"},
                         {"title", "Accept proof"},
                         {"map_id", 0},
                         {"cells",
                          {{{"x", 2},
                            {"y", 8},
                            {"expected", ready_a},
                            {"proposed", other(ready_a)}},
                           {{"x", 3},
                            {"y", 8},
                            {"expected", ready_b},
                            {"proposed", other(ready_b)}},
                           {{"x", 4},
                            {"y", 8},
                            {"expected", other(applied)},
                            {"proposed", applied}},
                           {{"x", 5},
                            {"y", 8},
                            {"expected", conflict_expected},
                            {"proposed", other(conflict_expected)}}}}})
             .dump();
  const auto before = manager_->GetCurrentRom()->vector();
  const std::string rom_file_before = ReadFile(rom_path_);
  const auto offered =
      Execute({{"command", "proposal.offer"},
               {"path", packet_path.string()},
               {"proposal_sha256",
                core::ComputeSourceArtifactSha256(ReadFile(packet_path))},
               {"expected", State()}});
  ASSERT_EQ(offered["http_status"], 200) << offered.dump();
  EXPECT_EQ(offered["ready"], 2);
  EXPECT_EQ(offered["already_applied"], 1);
  EXPECT_EQ(offered["conflicts"], 1);
  // An offer changes nothing: no tiles, no ROM bytes, no feedback.
  EXPECT_EQ(cell(2, 8), ready_a);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), before);
  const auto feedback_path =
      packet_path.parent_path() / "feedback-accept-proof.json";
  EXPECT_FALSE(std::filesystem::exists(feedback_path));

  const auto accepted = editor->AcceptLiveProposal("accept-proof");
  ASSERT_TRUE(accepted.ok()) << accepted.status();
  EXPECT_EQ(*accepted, 2);
  EXPECT_EQ(cell(2, 8), other(ready_a));
  EXPECT_EQ(cell(3, 8), other(ready_b));
  EXPECT_EQ(cell(4, 8), applied);
  EXPECT_EQ(cell(5, 8), conflict);
  // Accept edits the session only; the ROM file on disk is untouched.
  EXPECT_EQ(ReadFile(rom_path_), rom_file_before);
  EXPECT_EQ(editor->AcceptLiveProposal("accept-proof").status().code(),
            absl::StatusCode::kFailedPrecondition);

  const auto feedback = nlohmann::json::parse(ReadFile(feedback_path));
  EXPECT_EQ(feedback["schema"], "yaze.overworld_live_proposal_feedback.v1");
  EXPECT_EQ(feedback["status"], "accepted");
  ASSERT_EQ(feedback["history"].size(), 1u);
  const auto& entry = feedback["history"][0];
  EXPECT_EQ(entry["decision"], "accepted");
  EXPECT_EQ(entry["cells_applied"], 2);
  EXPECT_EQ(entry["already_applied"], 1);
  ASSERT_EQ(entry["conflicts"].size(), 1u);
  EXPECT_EQ(entry["conflicts"][0]["x"], 5);
  EXPECT_EQ(entry["conflicts"][0]["found"], conflict);
  EXPECT_EQ(entry["packet_sha256"],
            core::ComputeSourceArtifactSha256(ReadFile(packet_path)));

  // Both written cells revert together: Accept is one undo step. The undo
  // appends an "undone" entry and returns the proposal to pending.
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(cell(2, 8), ready_a);
  EXPECT_EQ(cell(3, 8), ready_b);
  const auto undone = nlohmann::json::parse(ReadFile(feedback_path));
  EXPECT_EQ(undone["status"], "pending");
  ASSERT_EQ(undone["history"].size(), 2u);
  EXPECT_EQ(undone["history"][1]["decision"], "undone");
  EXPECT_EQ(undone["history"][1]["cells_applied"], 0);
  EXPECT_EQ(editor->live_proposals().Find("accept-proof")->decision,
            LiveProposalDecision::kPending);

  // Redo writes the cells again and records "redone".
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(cell(2, 8), other(ready_a));
  EXPECT_EQ(cell(3, 8), other(ready_b));
  const auto redone = nlohmann::json::parse(ReadFile(feedback_path));
  EXPECT_EQ(redone["status"], "accepted");
  ASSERT_EQ(redone["history"].size(), 3u);
  EXPECT_EQ(redone["history"][2]["decision"], "redone");
  EXPECT_EQ(redone["history"][2]["cells_applied"], 2);

  // Undo, then Accept again: a fresh accepted step, and the ROM file on disk
  // still never changed.
  ASSERT_OK(editor->Undo());
  const auto reapplied = editor->AcceptLiveProposal("accept-proof");
  ASSERT_TRUE(reapplied.ok()) << reapplied.status();
  EXPECT_EQ(*reapplied, 2);
  const auto again = nlohmann::json::parse(ReadFile(feedback_path));
  ASSERT_EQ(again["history"].size(), 5u);
  EXPECT_EQ(again["history"][3]["decision"], "undone");
  EXPECT_EQ(again["history"][4]["decision"], "accepted");
  EXPECT_EQ(again["status"], "accepted");
  EXPECT_EQ(ReadFile(rom_path_), rom_file_before);
}

}  // namespace
}  // namespace yaze::editor
