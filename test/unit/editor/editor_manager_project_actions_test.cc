#include "unit/editor/editor_manager_project_actions_test_support.h"

namespace yaze::editor {
namespace {

using namespace project_actions_test_support;

TEST(EditorManagerProjectActionsTest,
     LyraTerrainActionsRequireSavedProjectAndLoadedRom) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_lyra_project_gate"));
  const auto rom_path = directory.path / "game.sfc";
  const auto project_path = directory.path / "game.yaze";
  const auto source_path = directory.path / "terrain.json";
  auto expect_refused = [&](const char* reason) {
    const auto create = manager->CreateLyraTerrain();
    EXPECT_TRUE(absl::IsFailedPrecondition(create)) << create;
    EXPECT_NE(create.message().find(reason), absl::string_view::npos) << create;
    const auto open = manager->OpenLyraTerrainFromPath(source_path.string());
    EXPECT_TRUE(absl::IsFailedPrecondition(open)) << open;
    EXPECT_NE(open.message().find(reason), absl::string_view::npos) << open;
    EXPECT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
    EXPECT_FALSE(manager->IsCurrentProjectDirty());
    EXPECT_FALSE(std::filesystem::exists(source_path));
  };

  ASSERT_OK(manager->OpenLyraTerrainFromPath(""));
  expect_refused("Save a Yaze project");

  WriteRomFile(rom_path);
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  ASSERT_FALSE(manager->GetCurrentProject()->project_opened());
  expect_refused("Save a Yaze project");
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  manager->CloseRom();

  WriteProjectFile(project_path, "Saved Project", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(manager->GetCurrentProject()->project_opened());
  manager->GetCurrentRom()->Close();
  ASSERT_FALSE(manager->GetCurrentRom()->is_loaded());
  expect_refused("Load the project's ROM");
}

TEST(EditorManagerProjectActionsTest,
     CancelLyraTerrainOpenPreservesDirtyProjectReference) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_lyra_open_cancel"));
  const auto rom_path = directory.path / "game.sfc";
  const auto project_path = directory.path / "game.yaze";
  WriteRomFile(rom_path);
  WriteProjectFile(project_path, "Cancel Project", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  const auto descriptor_before = ReadFile(project_path);
  const auto session_id = manager->GetCurrentSessionId();
  const auto reference = (directory.path / "pending.json").string();
  manager->GetCurrentProject()->lyra_terrain_file = reference;
  manager->MarkCurrentProjectDirty();

  ASSERT_OK(manager->OpenLyraTerrainFromPath(""));
  EXPECT_EQ(manager->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file, reference);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(ReadFile(project_path), descriptor_before);
}

TEST(EditorManagerProjectActionsTest,
     FailedLyraTerrainOpenPreservesProjectReferenceAndDirtyState) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_lyra_open_failure"));
  const auto rom_path = directory.path / "game.sfc";
  const auto project_path = directory.path / "game.yaze";
  WriteRomFile(rom_path);
  WriteProjectFile(project_path, "Failed Open Project", rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  const auto descriptor_before = ReadFile(project_path);
  const auto reference = (directory.path / "original.json").string();
  manager->GetCurrentProject()->lyra_terrain_file = reference;
  // Invalid-extension validation needs no native assets. Mark the synthetic
  // session ready so this test reaches the manager's real failure propagation.
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  session->game_data_loaded = true;
  session->editor_initialized[EditorTypeIndex(EditorType::kOverworld)] = true;
  session->editor_assets_loaded[EditorTypeIndex(EditorType::kOverworld)] = true;

  for (bool dirty : {false, true}) {
    SCOPED_TRACE(dirty);
    if (dirty)
      manager->MarkCurrentProjectDirty();
    const auto failed = manager->OpenLyraTerrainFromPath(
        (directory.path / "invalid.txt").string());
    EXPECT_TRUE(absl::IsInvalidArgument(failed)) << failed;
    EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file, reference);
    EXPECT_EQ(manager->IsCurrentProjectDirty(), dirty);
    EXPECT_FALSE(manager->GetCurrentRom()->dirty());
    EXPECT_EQ(ReadFile(project_path), descriptor_before);
  }
}

TEST(EditorManagerProjectActionsTest,
     TransientSessionCannotCreateOrOpenAnotherOwnersLyraTerrain) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_lyra_transient_owner"));
  const auto rom_a = directory.path / "a.sfc";
  const auto rom_b = directory.path / "b.sfc";
  const auto project_a = directory.path / "a.yaze";
  const auto project_b = directory.path / "b.yaze";
  const auto source = directory.path / "terrain.json";
  WriteRomFile(rom_a, "LYRA OWNER A");
  WriteRomFile(rom_b, "LYRA OWNER B");
  WriteProjectFile(project_a, "Owner A", rom_a);
  WriteProjectFile(project_b, "Owner B", rom_b);
  ASSERT_OK(manager->OpenRomOrProject(project_a.string()));
  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  manager->SwitchToSession(0);
  auto* session_a =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(0));
  auto* session_b =
      static_cast<RomSession*>(manager->session_coordinator()->GetSession(1));
  ASSERT_NE(session_a, nullptr);
  ASSERT_NE(session_b, nullptr);
  ASSERT_TRUE(
      manager->IsCurrentProjectContextOwnedBySession(session_a->session_id()));
  const auto descriptor_a = ReadFile(project_a);
  const auto descriptor_b = ReadFile(project_b);
  absl::Status create = absl::UnknownError("callback did not run");
  absl::Status open = absl::UnknownError("callback did not run");
  LyraActionCallbackEditor callback([&]() {
    EXPECT_EQ(manager->GetCurrentSessionId(), session_b->session_id());
    EXPECT_FALSE(manager->IsCurrentProjectContextOwnedBySession(
        session_b->session_id()));
    create = manager->CreateLyraTerrain();
    open = manager->OpenLyraTerrainFromPath(source.string());
    return absl::OkStatus();
  });
  session_b->editors.active_editors_.push_back(&callback);
  absl::Cleanup remove_callback = [&]() {
    auto& editors = session_b->editors.active_editors_;
    editors.erase(std::remove(editors.begin(), editors.end(), &callback),
                  editors.end());
  };
  auto& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;
  ImGui::NewFrame();
  manager->session_coordinator()->UpdateSessions();
  ImGui::EndFrame();

  EXPECT_TRUE(absl::IsFailedPrecondition(create)) << create;
  EXPECT_TRUE(absl::IsFailedPrecondition(open)) << open;
  EXPECT_NE(create.message().find("project session"), absl::string_view::npos)
      << create;
  EXPECT_NE(open.message().find("project session"), absl::string_view::npos)
      << open;
  EXPECT_EQ(manager->GetCurrentSessionId(), session_a->session_id());
  EXPECT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  ASSERT_TRUE(session_b->project_context.has_value());
  EXPECT_TRUE(session_b->project_context->lyra_terrain_file.empty());
  EXPECT_FALSE(session_a->project_dirty);
  EXPECT_FALSE(session_b->project_dirty);
  EXPECT_FALSE(session_a->rom.dirty());
  EXPECT_FALSE(session_b->rom.dirty());
  EXPECT_EQ(ReadFile(project_a), descriptor_a);
  EXPECT_EQ(ReadFile(project_b), descriptor_b);
  EXPECT_FALSE(std::filesystem::exists(source));
}

TEST(EditorManagerProjectActionsTest,
     NormalSavePersistsProjectWorkAndRetainsExplicitRomWritePolicy) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_normal_project_save"));
  const auto rom = directory.path / "private.sfc";
  const auto descriptor = directory.path / "private.yaze";
  WriteRomFile(rom);
  WriteProjectFile(descriptor, "Read-only ROM project", rom);
  project::YazeProject project;
  ASSERT_OK(project.Open(descriptor.string()));
  project.rom_metadata.write_policy = project::RomWritePolicy::kReadOnly;
  ASSERT_OK(project.Save());
  const auto rom_before = ReadFile(rom);
  ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
  const auto descriptor_before = ReadFile(descriptor);
  ASSERT_OK(manager->SaveCurrentSession());
  EXPECT_EQ(ReadFile(descriptor), descriptor_before);
  manager->GetCurrentProject()->metadata.author = "Project edit";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->SaveCurrentSession());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(project.Open(descriptor.string()));
  EXPECT_EQ(project.metadata.author, "Project edit");
  EXPECT_EQ(manager->SaveRom().code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(ReadFile(rom), rom_before);
}

TEST(EditorManagerProjectActionsTest,
     NormalSaveRefusesUnpublishedMessageSourceWithoutWritingRom) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  const auto initial_flags = core::FeatureFlags::get();
  absl::Cleanup cleanup = [&]() {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get() = initial_flags;
  };
  test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_normal_message_source_save"));
  const auto rom = directory.path / "private.sfc";
  const auto descriptor = directory.path / "private.yaze";
  const auto canonical = directory.path / "messages.json";
  WriteRomFile(rom);
  WriteProjectFile(descriptor, "Message source project", rom);
  std::ofstream(canonical)
      << R"json({"format":"yaze-message-bundle","version":1,
    "counts":{"vanilla":0,"expanded":1},
    "messages":[{"id":0,"bank":"expanded","text":"Alpha"}]})json";
  std::ofstream(directory.path / "hack_manifest.json") << R"json({
    "manifest_version":3,"hack_name":"Oracle of Secrets",
    "messages":{"data_start":"0x2F8026","data_end":"0x2F80FF",
      "vanilla_count":1,
      "expanded_range":{"first":"0x18D","last":"0x18D","count":1},
      "source":{"format":"yaze-message-bundle","version":1,
        "canonical_bundle_path":"messages.json",
        "generated_asm_include_path":"expanded_messages.asm"}}})json";
  project::YazeProject project;
  ASSERT_OK(project.Open(descriptor.string()));
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_OK(project.Save());
  ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
  auto* message = manager->GetCurrentEditorSet()->GetEditorAs<MessageEditor>(
      EditorType::kMessage);
  ASSERT_NE(message, nullptr);
  ASSERT_OK(message->LoadCanonicalExpandedSource());
  ASSERT_TRUE(message->OpenMessageById(0x18D));
  EXPECT_FALSE(message->HasUnpublishedMessageSourceChanges());
  ASSERT_OK(manager->SaveCurrentSession());

  const auto descriptor_before = ReadFile(descriptor);
  const auto source_before = ReadFile(canonical);
  const auto rom_before = ReadFile(rom);
  message->UpdateCurrentMessageFromText("Alphb");
  ASSERT_TRUE(message->HasUnpublishedMessageSourceChanges());
  ASSERT_FALSE(manager->GetCurrentRom()->dirty());
  manager->GetCurrentProject()->metadata.author = "Pending project edit";
  manager->MarkCurrentProjectDirty();
  const auto status = manager->SaveCurrentSession();

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Preview and Publish"),
            std::string::npos);
  auto* save_shortcut = manager->shortcut_manager()->FindShortcut("Save");
  ASSERT_NE(save_shortcut, nullptr);
  ASSERT_TRUE(save_shortcut->callback);
  save_shortcut->callback();
  const auto& notifications = manager->toast_manager()->GetHistory();
  ASSERT_FALSE(notifications.empty());
  EXPECT_EQ(notifications.front().type, ToastType::kError);
  EXPECT_NE(notifications.front().message.find("Preview and Publish"),
            std::string::npos);
  EXPECT_TRUE(message->HasUnpublishedMessageSourceChanges());
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_EQ(ReadFile(descriptor), descriptor_before);
  EXPECT_EQ(ReadFile(canonical), source_before);
  EXPECT_EQ(ReadFile(rom), rom_before);
  EXPECT_FALSE(
      std::filesystem::exists(directory.path / "expanded_messages.asm"));
}

TEST(EditorManagerProjectActionsTest,
     NativeOracleProjectSaveAsReopensWithoutLegacySidecar) {
  const auto immutable_rom =
      test::TestRomManager::GetRomPath(test::RomRole::kExpanded);
  if (immutable_rom.empty() || !std::filesystem::exists(immutable_rom)) {
    GTEST_SKIP() << test::TestRomManager::GetRomRoleHint(
        test::RomRole::kExpanded);
  }
  Rom input;
  ASSERT_OK(input.LoadFromFile(immutable_rom));
  const auto layout = input.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(layout)) {
    GTEST_SKIP() << "Bind the expanded ROM role to a complete native ROM";
  }
  ASSERT_EQ(layout.capacity, 192);
  const auto immutable_bytes = ReadFile(immutable_rom);
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  ScopedTempDir directory(MakeTempDir("yaze_native_oracle_save_as"));
  const auto source = directory.path / "source.sfc";
  const auto original = directory.path / "original.yaze";
  const auto destination = directory.path / "relocated" / "saved-as.yaze";
  const auto collision =
      directory.path / "Data" / "dungeons" / "custom_collision.json";
  const auto manifest = directory.path / "hack_manifest.json";
  std::filesystem::create_directories(destination.parent_path());
  std::filesystem::create_directories(collision.parent_path());
  std::ofstream(collision) << R"json({"version":1,"rooms":[]})json";
  std::filesystem::copy_file(immutable_rom, source);
  WriteProjectFile(original, "Native Oracle Save As", source);
  std::ofstream(manifest)
      << R"json({"manifest_version":2,"hack_name":"Oracle of Secrets"})json";
  std::ofstream(directory.path / "labels.txt") << "; fixture labels\n";
  std::ofstream(directory.path / "symbols.txt") << "; fixture symbols\n";
  project::YazeProject project;
  ASSERT_OK(project.Open(original.string()));
  project.hack_manifest_file = manifest.string();
  project.custom_collision_json = "Data/dungeons/custom_collision.json";
  project.feature_flags.overworld.kLoadCustomOverworld = true;
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project.rom_metadata.expected_hash =
      util::ComputeFileSha1Hex(source.string());
  ASSERT_OK(SaveProjectFixture(project));
  const auto original_descriptor = ReadFile(original);
  const auto original_rom = ReadFile(source);
  const auto original_collision = ReadFile(collision);
  const auto flags = core::FeatureFlags::get();
  std::unique_ptr<EditorManager> manager;
  absl::Cleanup cleanup = [&] {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get() = flags;
  };
  auto open = [&](const std::filesystem::path& descriptor) {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(descriptor.string()));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  };
  ASSERT_NO_FATAL_FAILURE(open(original));
  ASSERT_TRUE(manager->GetCurrentProject()->IsOracleCompatible());
  ASSERT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  auto* overworld =
      manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  ASSERT_NE(overworld, nullptr);
  ASSERT_FALSE(overworld->lyra_canvas_.loaded());
  ASSERT_OK(overworld->lyra_canvas_status_);
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(
      manager->GetCurrentRom()->InspectLyraLayout()));
  manager->ShowProjectFileEditor();
  manager->GetCurrentProject()->name = "Native Oracle Saved As";
  manager->MarkCurrentProjectDirty();
  ASSERT_OK(manager->SaveProjectAs(destination.string()));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(manager->GetCurrentProject()->filepath, destination.string());
  EXPECT_EQ(manager->project_file_editor()->filepath(), destination.string());
  EXPECT_EQ(ReadFile(original), original_descriptor);
  EXPECT_EQ(ReadFile(source), original_rom);
  EXPECT_EQ(ReadFile(collision), original_collision);
  EXPECT_FALSE(std::filesystem::exists(destination.parent_path() /
                                       "saved-as.lyra-terrain.json"));
  const auto receipt = nlohmann::json::parse(
      ReadFile(destination.string() + ".native-save.json"));
  EXPECT_EQ(receipt.at("operation"), "save_as");
  EXPECT_TRUE(receipt.at("bindings_complete")) << receipt.dump(2);
  EXPECT_TRUE(receipt.at("binding_errors").empty()) << receipt.dump(2);
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(destination.string()));
  EXPECT_TRUE(reopened.IsOracleCompatible());
  EXPECT_TRUE(reopened.lyra_terrain_file.empty());
  EXPECT_EQ(reopened.rom_metadata.expected_hash,
            project.rom_metadata.expected_hash);
  EXPECT_EQ(reopened.rom_metadata.write_policy,
            project::RomWritePolicy::kBlock);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      reopened.GetAbsolutePath(reopened.rom_filename), source.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      reopened.GetAbsolutePath(reopened.custom_collision_json),
      collision.string()));
  ASSERT_NO_FATAL_FAILURE(open(destination));
  EXPECT_EQ(manager->GetCurrentProject()->name, "Native Oracle Saved As");
  EXPECT_EQ(manager->GetCurrentProject()->filepath, destination.string());
  EXPECT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  EXPECT_EQ(manager->GetCurrentRom()->InspectLyraLayout().capacity, 192);
  EXPECT_EQ(ReadFile(original), original_descriptor);
  EXPECT_EQ(ReadFile(source), original_rom);
  EXPECT_EQ(ReadFile(collision), original_collision);
  EXPECT_EQ(ReadFile(immutable_rom), immutable_bytes);
}

TEST(EditorManagerProjectActionsTest,
     LyraTerrainAutomaticProjectSaveAsReopenAndAdvancedImport) {
  const auto immutable_rom =
      test::TestRomManager::GetRomPath(test::RomRole::kExpanded);
  if (immutable_rom.empty() || !std::filesystem::exists(immutable_rom)) {
    GTEST_SKIP() << test::TestRomManager::GetRomRoleHint(
        test::RomRole::kExpanded);
  }
  ASSERT_TRUE(std::filesystem::is_regular_file(immutable_rom));
  const auto immutable_hash =
      core::ComputeSourceArtifactSha256(ReadFile(immutable_rom));
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  ScopedTempDir directory(MakeTempDir("yaze_lyra_fresh_project"));
  const auto primary = directory.path / "primary";
  const auto relocated = directory.path / "relocated";
  const auto consumer = directory.path / "consumer";
  std::filesystem::create_directories(primary);
  std::filesystem::create_directories(relocated);
  std::filesystem::create_directories(consumer);
  const auto primary_rom = primary / "source.sfc";
  const auto consumer_rom = consumer / "source.sfc";
  const auto primary_project = primary / "fresh.yaze";
  const auto relocated_project = relocated / "saved-as.yaze";
  const auto consumer_project = consumer / "consumer.yaze";
  const auto terrain = primary / "fresh.lyra-terrain.json";
  const auto relocated_terrain = relocated / "saved-as.lyra-terrain.json";
  const auto replacement = consumer / "replacement.lyra-terrain.json";
  std::filesystem::copy_file(immutable_rom, primary_rom);
  std::filesystem::copy_file(immutable_rom, consumer_rom);
  auto write_project = [&](const std::filesystem::path& path,
                           const std::filesystem::path& rom) {
    WriteProjectFile(path, "Fresh Lyra Project", rom);
    project::YazeProject descriptor;
    ASSERT_OK(descriptor.Open(path.string()));
    descriptor.feature_flags.overworld.kLoadCustomOverworld = true;
    descriptor.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
    ASSERT_OK(descriptor.Save());
  };
  ASSERT_NO_FATAL_FAILURE(write_project(primary_project, primary_rom));
  ASSERT_NO_FATAL_FAILURE(write_project(consumer_project, consumer_rom));
  const auto manifest = primary / "hack_manifest.json";
  std::ofstream(manifest)
      << R"json({"manifest_version":2,"hack_name":"Oracle of Secrets"})json";
  project::YazeProject oracle;
  ASSERT_OK(oracle.Open(primary_project.string()));
  ASSERT_TRUE(oracle.IsOracleCompatible());
  ASSERT_OK(oracle.Save());
  const auto initial_descriptor = ReadFile(primary_project);
  const auto initial_flags = core::FeatureFlags::get();
  std::unique_ptr<EditorManager> manager;
  absl::Cleanup cleanup = [&]() {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get() = initial_flags;
  };
  auto open_fresh_manager = [&](const std::filesystem::path& path) {
    gfx::Arena::Get().ClearTextureQueue();
    manager.reset();
    gfx::PaletteManager::Get().ResetForTesting();
    gfx::Arena::Get().ClearTextureQueue();
    manager = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(path.string()));
  };
  std::ofstream(terrain) << "malformed managed terrain";
  ASSERT_NO_FATAL_FAILURE(open_fresh_manager(primary_project));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* rejected = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(rejected, nullptr);
  EXPECT_FALSE(rejected->lyra_canvas_status_.ok());
  EXPECT_FALSE(rejected->lyra_canvas_.loaded());
  EXPECT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(ReadFile(terrain), "malformed managed terrain");
  EXPECT_EQ(ReadFile(primary_project), initial_descriptor);
  std::filesystem::remove(terrain);
  ASSERT_NO_FATAL_FAILURE(open_fresh_manager(primary_project));
  ASSERT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_TRUE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(editor->current_map_id(), 0xA0);
  EXPECT_EQ(editor->current_world_id(), 2);
  EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file, terrain.string());
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_TRUE(editor->HasPendingProjectDraftChanges());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_FALSE(std::filesystem::exists(terrain));
  EXPECT_EQ(ReadFile(primary_project), initial_descriptor);

  const auto initial_authoring = editor->lyra_canvas_.document()->authoring();
  EXPECT_TRUE(initial_authoring.gameplay_areas.empty());
  UndoManager area_history;
  auto& canvas = editor->lyra_canvas_;
  using AreaSize = core::LyraGameplayAreaSize;
  ASSERT_OK(canvas.SetGameplayArea(0xA0, AreaSize::kLarge, editor->overworld(),
                                   area_history));
  ASSERT_NE(canvas.document()->GameplayAreaForMap(0xA9), nullptr);
  EXPECT_EQ(canvas.document()->GameplayAreaForMap(0xA9)->parent_map_id, 0xA0);
  const auto assigned_area = canvas.document()->authoring();
  const auto area_history_size = area_history.UndoStackSize();
  // A child cannot silently steal ownership, and a root cannot wrap a row.
  EXPECT_FALSE(canvas
                   .SetGameplayArea(0xA1, AreaSize::kSmall, editor->overworld(),
                                    area_history)
                   .ok());
  EXPECT_FALSE(canvas
                   .SetGameplayArea(0xA7, AreaSize::kWide, editor->overworld(),
                                    area_history)
                   .ok());
  EXPECT_EQ(canvas.document()->authoring(), assigned_area);
  EXPECT_EQ(area_history.UndoStackSize(), area_history_size);
  ASSERT_OK(canvas.SetGameplayArea(0xA9, std::nullopt, editor->overworld(),
                                   area_history));
  EXPECT_TRUE(canvas.document()->authoring().gameplay_areas.empty());
  ASSERT_OK(area_history.Undo());
  EXPECT_EQ(canvas.document()->authoring(), assigned_area);
  ASSERT_OK(area_history.Redo());
  EXPECT_EQ(canvas.document()->authoring(), initial_authoring);
  auto selected_scene = initial_authoring;
  selected_scene.maps[1].properties.message_id = 0x42;
  selected_scene.gameplay_areas.push_back(
      {0xA0, AreaSize::kWide, {0xA0, 0xA1}});
  selected_scene.edge_connections.push_back(
      {1, 0x99, 0xA1, core::LyraEdgePassage{15, 16}});
  ASSERT_OK(editor->EditProjectMapAuthoring(selected_scene));
  // The editor binds changed map properties to native assets. Account only for
  // these derived fingerprints; every requested and unrelated field stays exact.
  const auto& bindings =
      editor->lyra_canvas_.document()->authoring().maps[1].asset_bindings;
  for (const auto& binding : bindings) {
    ASSERT_EQ(binding.size(), 64u);
    ASSERT_EQ(binding.find_first_not_of("0123456789abcdef"), std::string::npos);
  }
  selected_scene.maps[1].asset_bindings = bindings;
  ASSERT_EQ(editor->lyra_canvas_.document()->authoring(), selected_scene);
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), initial_authoring);
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), selected_scene);

  // The normal Save command persists project-only work despite ROM writes
  // being blocked, and never enlists an unnecessary ROM serializer.
  ASSERT_OK(manager->SaveCurrentSession());
  ASSERT_TRUE(std::filesystem::is_regular_file(terrain));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(editor->HasPendingProjectDraftChanges());
  const auto terrain_bytes = ReadFile(terrain);
  auto saved_descriptor = ReadFile(primary_project);
  project::YazeProject saved;
  ASSERT_OK(saved.Open(primary_project.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      saved.GetAbsolutePath(saved.lyra_terrain_file), terrain.string()));

  // A project made before the terrain reference was recorded discovers its
  // managed file without requiring a separate Open Lyra Terrain operation.
  std::ofstream(primary_project) << initial_descriptor;
  ASSERT_NO_FATAL_FAILURE(open_fresh_manager(primary_project));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_TRUE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(editor->lyra_canvas_.document()->Serialize(), terrain_bytes);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->SaveCurrentSession());
  saved_descriptor = ReadFile(primary_project);

  auto save_as_scene = selected_scene;
  save_as_scene.maps[0].properties.message_id = 0x71;
  save_as_scene.gameplay_areas[0] = {
      0xA0, AreaSize::kLarge, {0xA0, 0xA1, 0xA8, 0xA9}};
  ASSERT_OK(editor->EditProjectMapAuthoring(save_as_scene));
  save_as_scene = editor->lyra_canvas_.document()->authoring();
  const auto save_as_bytes = editor->lyra_canvas_.document()->Serialize();
  const auto* saved_document = editor->lyra_canvas_.document();

  const auto refused_project = relocated / "occupied.yaze";
  const auto refused_terrain = relocated / "occupied.lyra-terrain.json";
  std::ofstream(refused_project) << "unrelated project";
  std::ofstream(refused_terrain) << "unrelated terrain";
  EXPECT_FALSE(manager->SaveProjectAs(refused_project.string()).ok());
  EXPECT_EQ(manager->GetCurrentProject()->filepath, primary_project.string());
  EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file, terrain.string());
  EXPECT_EQ(editor->lyra_canvas_.document(), saved_document);
  EXPECT_EQ(editor->lyra_canvas_.document()->Serialize(), save_as_bytes);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(ReadFile(refused_project), "unrelated project");
  EXPECT_EQ(ReadFile(refused_terrain), "unrelated terrain");
  EXPECT_EQ(ReadFile(primary_project), saved_descriptor);
  EXPECT_EQ(ReadFile(terrain), terrain_bytes);

  ASSERT_OK(manager->SaveProjectAs(relocated_project.string()));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(ReadFile(primary_project), saved_descriptor);
  EXPECT_EQ(ReadFile(terrain), terrain_bytes);
  EXPECT_EQ(ReadFile(relocated_terrain), save_as_bytes);
  EXPECT_EQ(editor->lyra_canvas_.document(), saved_document);
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), selected_scene);
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), save_as_scene);
  ASSERT_OK(saved.Open(relocated_project.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      saved.GetAbsolutePath(saved.lyra_terrain_file),
      relocated_terrain.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      saved.GetAbsolutePath(saved.rom_filename), primary_rom.string()));
  // Save As publishes the new owner's receipt binding its own descriptor,
  // its terrain sidecar and the unchanged ROM.
  const auto relocated_receipt = nlohmann::json::parse(
      ReadFile(relocated_project.string() + ".native-save.json"));
  EXPECT_EQ(relocated_receipt.at("operation"), "save_as");
  // The fixture names label/symbol files it never creates; only those may be
  // reported unbound.
  for (const auto& error : relocated_receipt.at("binding_errors")) {
    EXPECT_EQ(error.get<std::string>().rfind("dependency.", 0), 0u)
        << relocated_receipt.dump(2);
  }
  for (const auto& [role, path] :
       std::vector<std::pair<std::string, std::filesystem::path>>{
           {"project", relocated_project},
           {"sidecar", relocated_terrain},
           {"rom", primary_rom}}) {
    const auto& artifacts = relocated_receipt.at("artifacts");
    const std::string& wanted_role = role;
    const auto found = std::find_if(
        artifacts.begin(), artifacts.end(),
        [&](const auto& item) { return item.at("role") == wanted_role; });
    ASSERT_NE(found, artifacts.end()) << role;
    EXPECT_EQ(found->at("path"), std::filesystem::canonical(path).string());
    EXPECT_EQ(found->at("sha256"),
              core::ComputeSourceArtifactSha256(ReadFile(path)));
  }

  ASSERT_NO_FATAL_FAILURE(open_fresh_manager(relocated_project));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_TRUE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(editor->lyra_canvas_.document()->Serialize(), save_as_bytes);
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), save_as_scene);
  EXPECT_EQ(editor->current_map_id(), 0xA0);
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->OpenLyraTerrainFromPath(relocated_terrain.string()));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(editor->HasPendingProjectDraftChanges());

  ASSERT_OK(manager->OpenRomOrProject(consumer_project.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  ASSERT_TRUE(manager->GetCurrentProject()->lyra_terrain_file.empty());
  editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  EXPECT_FALSE(editor->lyra_canvas_.loaded());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->OpenLyraTerrainFromPath(terrain.string()));
  editor = manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_TRUE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(editor->lyra_canvas_.document()->Serialize(), terrain_bytes);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_TRUE(editor->HasPendingProjectDraftChanges());
  ASSERT_OK(manager->SaveProject());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  ASSERT_OK(manager->OpenLyraTerrainFromPath(terrain.string()));
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(editor->HasPendingProjectDraftChanges());

  auto changed = *editor->lyra_canvas_.document();
  auto authoring = changed.authoring();
  authoring.maps[1].properties.message_id = 0x123;
  ASSERT_OK(changed.SetAuthoring(changed.authoring(), authoring));
  std::ofstream(replacement) << changed.Serialize();
  ASSERT_OK(manager->OpenLyraTerrainFromPath(replacement.string()));
  EXPECT_EQ(manager->GetCurrentProject()->lyra_terrain_file,
            replacement.string());
  EXPECT_EQ(editor->lyra_canvas_.document()->authoring(), authoring);
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_TRUE(editor->HasPendingProjectDraftChanges());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  ASSERT_OK(manager->SaveProject());
  EXPECT_FALSE(manager->IsCurrentProjectDirty());
  EXPECT_FALSE(editor->HasPendingProjectDraftChanges());
  ASSERT_OK(saved.Open(consumer_project.string()));
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      saved.GetAbsolutePath(saved.lyra_terrain_file), replacement.string()));
  EXPECT_EQ(ReadFile(terrain), terrain_bytes);
  EXPECT_EQ(core::ComputeSourceArtifactSha256(ReadFile(primary_rom)),
            immutable_hash);
  EXPECT_EQ(core::ComputeSourceArtifactSha256(ReadFile(consumer_rom)),
            immutable_hash);
  EXPECT_EQ(core::ComputeSourceArtifactSha256(ReadFile(immutable_rom)),
            immutable_hash);

  const char* retain = std::getenv("YAZE_LYRA_AUTHORING_RETAIN");
  if (retain != nullptr && std::string(retain) == "1" &&
      !::testing::Test::HasFailure() && !::testing::Test::IsSkipped()) {
    directory.retain_on_success = true;
  }
}

TEST(EditorManagerProjectActionsTest,
     ReopenActiveProjectAliasPreservesDirtyRomAndProjectDraft) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_reopen_project"));
  const auto rom = directory.path / "game.sfc";
  const auto project = directory.path / "project.yaze";
  const auto alias = directory.path / "alias.yaze";
  WriteRomFile(rom);
  WriteProjectFile(project, "Original", rom);
  std::filesystem::create_symlink(project, alias);
  ASSERT_OK(manager->OpenRomOrProject(project.string()));
  auto* original_rom = manager->GetCurrentRom();
  const auto original_id = manager->GetCurrentSessionId();
  ASSERT_OK(original_rom->WriteByte(0x100, 0xA5));
  manager->GetCurrentProject()->name = "Unsaved Settings";
  manager->MarkCurrentProjectDirty();
  manager->ShowProjectFileEditor();
  const auto draft = MakeModifiedProjectDraft(
      manager->project_file_editor(), manager->GetCurrentProject(),
      ProjectFileContents("Unsaved Text", rom));

  ASSERT_OK(manager->OpenRomOrProject(alias.string()));
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentSessionId(), original_id);
  EXPECT_EQ(manager->GetCurrentRom(), original_rom);
  EXPECT_EQ(original_rom->vector()[0x100], 0xA5);
  EXPECT_TRUE(original_rom->dirty());
  EXPECT_EQ(manager->GetCurrentProject()->name, "Unsaved Settings");
  EXPECT_TRUE(manager->IsCurrentProjectDirty());
  EXPECT_EQ(manager->project_file_editor()->CaptureState().text, draft.text);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  const auto status = nlohmann::json::parse(
      manager->ExecuteEditorControl(R"({"command":"status"})"));
  const auto& state = status["state"];
  EXPECT_EQ(state["session_count"], 1);
  ASSERT_EQ(state["sessions"].size(), 1u);
  EXPECT_EQ(state["sessions"][0]["session_id"], original_id);
  EXPECT_EQ(state["sessions"][0]["project_path"], project.string());
  EXPECT_EQ(state["sessions"][0]["rom_path"], rom.string());
  EXPECT_EQ(state["sessions"][0]["rom_dirty"], true);
  EXPECT_EQ(state["sessions"][0]["unsaved"], true);
  EXPECT_EQ(state["sessions"][0]["active"], true);
}

TEST(EditorManagerProjectActionsTest,
     DistinguishesProjectBundlesWithIdenticallyNamedCartridges) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_session_labels"));
  auto* sessions = manager->session_coordinator();
  for (const auto& folder : {"original", "revision"}) {
    const auto bundle = directory.path / folder / "Rubble.yazeproj";
    std::filesystem::create_directories(bundle);
    WriteRomFile(bundle / "rom");
    WriteProjectFile(bundle / "project.yaze", "Mine", bundle / "rom");
    ASSERT_OK(manager->OpenRomOrProject((bundle / "project.yaze").string()));
    if (sessions->GetActiveSessionCount() == 1) {
      EXPECT_EQ(sessions->GetSessionDisplayName(0), "Session 0 (rom)");
    }
  }
  ASSERT_EQ(sessions->GetActiveSessionCount(), 2u);
  EXPECT_EQ(sessions->GetSessionDisplayName(0),
            "Session 0 (Rubble / original)");
  EXPECT_EQ(sessions->GetSessionDisplayName(1),
            "Session 1 (Rubble / revision)");
  sessions->RenameSession(0, "My saved draft");
  EXPECT_EQ(sessions->GetSessionDisplayName(0), "My saved draft");
  EXPECT_EQ(sessions->GetSessionDisplayName(1), "Session 1 (Rubble)");
}

TEST(EditorManagerProjectActionsTest,
     MultiProjectSessionTitlesAndBundleMatching) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_multi_project_switching"));
  auto* sessions = manager->session_coordinator();

  EXPECT_EQ(SessionCoordinator::FormatProjectPathLabel(
                "/tmp/Oracle-of-Secrets.yazeproj/project.yaze"),
            "Oracle-of-Secrets");
  EXPECT_EQ(SessionCoordinator::FormatProjectPathLabel(
                "/tmp/Oracle-of-Secrets.yazeproj/"),
            "Oracle-of-Secrets");
  EXPECT_EQ(
      SessionCoordinator::FormatProjectPathLabel("/tmp/RegionalHandoff.yaze"),
      "RegionalHandoff");

  const auto bundle1 = directory.path / "live" / "Oracle.yazeproj";
  const auto bundle2 = directory.path / "review" / "Oracle.yazeproj";
  std::filesystem::create_directories(bundle1);
  std::filesystem::create_directories(bundle2);
  WriteRomFile(bundle1 / "rom", "LIVE ROM");
  WriteRomFile(bundle1 / "regional.sfc", "HANDOFF ROM");
  WriteRomFile(bundle2 / "rom", "REVIEW ROM");

  auto write_project_with_description =
      [](const std::filesystem::path& descriptor, const std::string& name,
         const std::string& description, const std::filesystem::path& rom) {
        std::ofstream out(descriptor, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.is_open());
        out << "[project]\nname=" << name << "\ndescription=" << description
            << "\n\n[files]\nrom_filename=" << rom.string()
            << "\nrom_backup_folder=backups\ncode_folder=\nassets_folder=\n"
               "patches_folder=\nlabels_filename=labels.txt\n"
               "symbols_filename=symbols.txt\noutput_folder=build\n\n"
               "[workspace]\nautosave_enabled=false\n"
               "autosave_interval_secs=300\nbackup_on_save=false\n";
        ASSERT_TRUE(out.good());
      };

  const auto project1 = bundle1 / "project.yaze";
  const auto project2 = bundle2 / "project.yaze";
  const auto sidecar = bundle1 / "RegionalHandoff.yaze";
  write_project_with_description(
      project1, "Oracle-of-Secrets",
      "Very long prose description that must not replace project name",
      bundle1 / "rom");
  write_project_with_description(project2, "Oracle-of-Secrets",
                                 "Review copy prose description",
                                 bundle2 / "rom");
  write_project_with_description(sidecar, "Oracle Regional Corrections",
                                 "Editable regional handoff",
                                 bundle1 / "regional.sfc");

  EXPECT_TRUE(SessionCoordinator::ProjectPathsReferToSameProject(
      project1.string(), bundle1.string()));
  EXPECT_TRUE(SessionCoordinator::ProjectPathsReferToSameProject(
      bundle1.string() + "/", project1.string()));
  EXPECT_FALSE(SessionCoordinator::ProjectPathsReferToSameProject(
      bundle1.string(), sidecar.string()));

  ASSERT_OK(manager->OpenRomOrProject(project1.string()));
  ASSERT_EQ(sessions->GetActiveSessionCount(), 1u);
  EXPECT_TRUE(sessions->IsProjectSession(0));
  EXPECT_EQ(sessions->GetSessionTitle(0), "Oracle-of-Secrets");
  EXPECT_EQ(sessions->FindSessionByProjectPath(bundle1.string()), 0u);
  EXPECT_EQ(sessions->FindSessionByProjectPath(bundle1.string() + "/"), 0u);
  EXPECT_EQ(sessions->FindSessionByProjectPath(sidecar.string()), std::nullopt);

  ASSERT_OK(manager->OpenRomOrProject(bundle2.string()));
  ASSERT_EQ(sessions->GetActiveSessionCount(), 2u);
  EXPECT_EQ(sessions->GetActiveSessionIndex(), 1u);
  EXPECT_EQ(sessions->GetSessionTitle(0), "Oracle-of-Secrets / live");
  EXPECT_EQ(sessions->GetSessionTitle(1), "Oracle-of-Secrets / review");

  ASSERT_OK(manager->OpenRomOrProject(sidecar.string()));
  ASSERT_EQ(sessions->GetActiveSessionCount(), 3u);
  EXPECT_EQ(sessions->GetActiveSessionIndex(), 2u);
  EXPECT_EQ(sessions->GetSessionTitle(2), "Oracle Regional Corrections");
  EXPECT_EQ(sessions->FindSessionByProjectPath(sidecar.string()), 2u);
  EXPECT_EQ(sessions->FindSessionByProjectPath(bundle1.string()), 0u);

  // Opening a bundle directory (even with a trailing slash) activates the
  // session opened from `<bundle>/project.yaze` without creating a duplicate.
  ASSERT_OK(manager->OpenRomOrProject(bundle1.string() + "/"));
  EXPECT_EQ(sessions->GetActiveSessionCount(), 3u);
  EXPECT_EQ(sessions->GetActiveSessionIndex(), 0u);
  EXPECT_TRUE(SessionCoordinator::ProjectPathsReferToSameProject(
      manager->GetCurrentProject()->filepath, bundle1.string()));

  sessions->RenameSession(0, "Live Master");
  EXPECT_EQ(sessions->GetSessionTitle(0), "Live Master");
  EXPECT_EQ(sessions->GetSessionTitle(1), "Oracle-of-Secrets");
}

TEST(EditorManagerProjectActionsTest,
     ReopenInactiveProjectActivatesOwnerAndKeepsDistinctProjects) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir directory(MakeTempDir("yaze_reopen_inactive_project"));
  const auto rom_a = directory.path / "a.sfc";
  const auto rom_b = directory.path / "b.sfc";
  const auto project_a = directory.path / "a.yaze";
  const auto project_b = directory.path / "b.yaze";
  const auto project_c = directory.path / "different_project_same_rom.yaze";
  WriteRomFile(rom_a, "ROM A");
  WriteRomFile(rom_b, "ROM B");
  WriteProjectFile(project_a, "Project A", rom_a);
  WriteProjectFile(project_b, "Project B", rom_b);
  WriteProjectFile(project_c, "Project C", rom_a);
  ASSERT_OK(manager->OpenRomOrProject(project_a.string()));
  auto* original_a = manager->GetCurrentRom();
  const auto id_a = manager->GetCurrentSessionId();
  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  const auto id_b = manager->GetCurrentSessionId();
  ASSERT_NE(id_a, id_b);
  ASSERT_OK(original_a->WriteByte(0x100, 0xA5));

  ASSERT_OK(manager->OpenRomOrProject(project_a.string()));
  EXPECT_EQ(manager->GetCurrentSessionId(), id_a);
  EXPECT_EQ(manager->GetCurrentRom(), original_a);
  EXPECT_EQ(original_a->vector()[0x100], 0xA5);
  EXPECT_TRUE(original_a->dirty());
  EXPECT_EQ(manager->GetCurrentProject()->name, "Project A");
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());

  ASSERT_OK(manager->OpenRomOrProject(project_b.string()));
  EXPECT_EQ(manager->GetCurrentSessionId(), id_a);
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(manager->GetCurrentSessionId(), id_b);
  EXPECT_TRUE(original_a->dirty());
  EXPECT_EQ(manager->GetCurrentProject()->name, "Project B");
  const auto conflict = manager->OpenRomOrProject(project_c.string());
  EXPECT_EQ(conflict.code(), absl::StatusCode::kAlreadyExists);
  EXPECT_EQ(manager->GetCurrentSessionId(), id_b);
  EXPECT_EQ(manager->GetCurrentProject()->name, "Project B");
  EXPECT_EQ(manager->GetActiveSessionCount(), 2u);
}

TEST(EditorManagerProjectActionsTest,
     ExplicitStartupProjectOpensOnlyOneSessionWithRestorePreference) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ScopedTempDir directory(MakeTempDir("yaze_explicit_startup_project"));
  const auto rom = directory.path / "explicit.sfc";
  const auto project = directory.path / "explicit.yaze";
  const auto previous_rom = directory.path / "previous.sfc";
  const auto previous_project = directory.path / "previous.yaze";
  WriteRomFile(rom);
  WriteRomFile(previous_rom);
  WriteProjectFile(project, "Explicit", rom);
  WriteProjectFile(previous_project, "Previous", previous_rom);
  manager->user_settings().SetSettingsFilePathForTesting(
      (directory.path / "settings.json").string());
  auto& preferences = manager->user_settings().prefs();
  preferences.restore_last_session = true;
  preferences.last_rom_path = previous_rom.string();
  preferences.last_project_path = previous_project.string();
  ASSERT_OK(manager->user_settings().Save());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->Initialize(renderer.get(), project.string());
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetCurrentProject()->filepath, project.string());
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_EQ(manager->GetCurrentRom()->filename(), rom.string());
  EXPECT_TRUE(manager->user_settings().prefs().restore_last_session);
}

TEST(EditorManagerProjectActionsTest,
     SaveProjectAsWarnsWhenPaletteCatalogLeavesNewProjectFolder) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_catalog_save_as"));
  const auto original_folder = temp_dir.path / "original";
  const auto sibling_folder = temp_dir.path / "sibling";
  const auto child_folder = original_folder / "child";
  std::filesystem::create_directories(sibling_folder);
  std::filesystem::create_directories(child_folder);
  const auto rom_path = original_folder / "source.sfc";
  const auto project_path = original_folder / "source.yaze";
  const auto catalog_path = original_folder / "catalog.json";
  WriteRomFile(rom_path);
  WriteProjectFile(project_path, "Catalog Save As", rom_path);
  const std::string catalog = R"({"schema_version":1,"game_id":"oracle",
"entries":[{"key":"sprites","name":"Sprites","group":"global_sprites",
"index":0,"world":"light_world","use":"mixed","description":"Sprites",
"provenance":"test","ownership":"rom","usages":[]}]})";
  std::ofstream(catalog_path) << catalog;
  {
    project::YazeProject project;
    ASSERT_OK(project.Open(project_path.string()));
    project.palette_catalog_file = catalog_path.string();
    ASSERT_OK(project.Save());
  }
  const auto original_descriptor = ReadFile(project_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(core::PaletteCatalog::LoadForProject(
                  project_path.string(),
                  manager->GetCurrentProject()->palette_catalog_file)
                  .ok());

  const std::vector<std::pair<std::filesystem::path, bool>> destinations = {
      {original_folder / "same-folder.yaze", false},
      {sibling_folder / "sibling.yaze", true},
      {child_folder / "child.yaze", true},
      {temp_dir.path / "ancestor.yaze", false}};
  for (const auto& [destination, expect_warning] : destinations) {
    SCOPED_TRACE(destination.string());
    const auto toast_begin = manager->toast_manager()->pending_count();
    ASSERT_OK(manager->SaveProjectAs(destination.string()));
    bool warned = false;
    for (size_t i = toast_begin; i < manager->toast_manager()->pending_count();
         ++i) {
      const auto* toast = manager->toast_manager()->GetPendingToast(i);
      ASSERT_NE(toast, nullptr);
      if (toast->type == ToastType::kWarning &&
          toast->message.find("palette catalog") != std::string::npos) {
        warned = true;
        EXPECT_NE(toast->message.find("Copy the catalog"), std::string::npos);
        EXPECT_NE(toast->message.find("palette_catalog_file"),
                  std::string::npos);
      }
    }
    EXPECT_EQ(warned, expect_warning);
    project::YazeProject reopened;
    ASSERT_OK(reopened.Open(destination.string()));
    EXPECT_EQ(core::PaletteCatalog::LoadForProject(
                  reopened.filepath, reopened.palette_catalog_file)
                  .ok(),
              !expect_warning);
    EXPECT_EQ(ReadFile(catalog_path), catalog);
    EXPECT_EQ(ReadFile(project_path), original_descriptor);
  }
}

TEST(EditorManagerProjectActionsTest,
     ReadOnlyProjectDisablesSyncAndQueuedBuilds) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ScopedTempDir dir(MakeTempDir("yaze_readonly_build"));
  const auto project_path = dir.path / "project.yaze";
  WriteRomFile(dir.path / "source.sfc");
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "ReadOnlyReference";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kReadOnly;
  project->build_script = "must-not-execute";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  EXPECT_EQ(manager->BuildCurrentProject().code(),
            absl::StatusCode::kPermissionDenied);
  manager->QueueBuildCurrentProject();
  const auto status = ContentRegistry::Context::build_workflow_status();
  EXPECT_EQ(status.summary, "Build unavailable");
  EXPECT_NE(status.detail.find("read-only"), std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     BuildCurrentProjectUsesProjectBuildScript) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_project_script"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(temp_dir.path / "source.sfc");

  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\n";
    script << "printf 'project-build' > build.marker\n";
  }
  std::filesystem::permissions(script_path,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildProjectScript";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script = "./build_ok.sh";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_TRUE(std::filesystem::exists(marker_path));
  EXPECT_EQ(ReadFile(marker_path), "project-build");
#endif  // _WIN32
}

#ifndef _WIN32
TEST(EditorManagerProjectActionsTest, FindsZ3edBesideExecutableOrAppBundle) {
  ScopedTempDir temp(MakeTempDir("yaze_companion_z3ed"));
  const auto macos = temp.path / "yaze.app" / "Contents" / "MacOS";
  std::filesystem::create_directories(macos);
  const auto executable = macos / "yaze";
  std::ofstream(executable) << "app";
  EXPECT_EQ(FindCompanionZ3edPath(executable), "");

  const auto beside_bundle = temp.path / "z3ed";
  std::ofstream(beside_bundle) << "z3ed";
  EXPECT_EQ(FindCompanionZ3edPath(executable), "")
      << "a z3ed without execute permission is not a tool";
  std::filesystem::permissions(beside_bundle,
                               std::filesystem::perms::owner_exec,
                               std::filesystem::perm_options::add);
  EXPECT_EQ(FindCompanionZ3edPath(executable),
            beside_bundle.lexically_normal().string());

  const auto beside_executable = macos / "z3ed";
  std::ofstream(beside_executable) << "z3ed";
  std::filesystem::permissions(beside_executable,
                               std::filesystem::perms::owner_exec,
                               std::filesystem::perm_options::add);
  EXPECT_EQ(FindCompanionZ3edPath(executable),
            beside_executable.lexically_normal().string());
}

TEST(EditorManagerProjectActionsTest,
     BuildEnvironmentPassesCompanionZ3edUnlessCallerSetOne) {
  ScopedTempDir temp(MakeTempDir("yaze_build_env_z3ed"));
  project::YazeProject model;
  model.filepath = (temp.path / "env.yaze").string();
  const char* previous = std::getenv("OOS_Z3ED_BIN");
  const std::optional<std::string> saved =
      previous == nullptr ? std::nullopt : std::optional<std::string>(previous);

  ASSERT_EQ(setenv("OOS_Z3ED_BIN", "/caller/z3ed", 1), 0);
  const auto caller_set = BuildProjectCommandEnvironment(model, "");
  ASSERT_EQ(unsetenv("OOS_Z3ED_BIN"), 0);
  const auto caller_unset = BuildProjectCommandEnvironment(model, "");
  if (saved.has_value()) {
    setenv("OOS_Z3ED_BIN", saved->c_str(), 1);
  }

  ASSERT_TRUE(caller_set.ok()) << caller_set.status();
  EXPECT_EQ(caller_set->count("OOS_Z3ED_BIN"), 0u)
      << "the child inherits the caller's z3ed unchanged";
  ASSERT_TRUE(caller_unset.ok()) << caller_unset.status();
  const auto executable = util::PlatformPaths::GetExecutablePath();
  ASSERT_TRUE(executable.ok()) << executable.status();
  const auto companion = FindCompanionZ3edPath(*executable);
  if (companion.empty()) {
    EXPECT_EQ(caller_unset->count("OOS_Z3ED_BIN"), 0u);
  } else {
    EXPECT_EQ(caller_unset->at("OOS_Z3ED_BIN"), companion);
  }
}

TEST(EditorManagerProjectActionsTest,
     StartupSeedsCheckoutRecentsOnlyWithoutAppDataOverride) {
  ScopedTempDir home(MakeTempDir("yaze_recents_seed_home"));
  const auto checkout = home.path / "src" / "hobby" / "oracle-of-secrets";
  std::filesystem::create_directories(checkout);
  const auto checkout_project = (checkout / "Oracle-of-Secrets.yaze").string();
  std::ofstream(checkout_project) << "[project]\n";

  const auto saved = [](const char* name) -> std::optional<std::string> {
    const char* value = std::getenv(name);
    return value == nullptr ? std::nullopt : std::optional<std::string>(value);
  };
  const auto saved_home = saved("HOME");
  const auto saved_app_data = saved("YAZE_APP_DATA_DIR");
  ASSERT_TRUE(saved_app_data.has_value())
      << "the test runner sets an isolated YAZE_APP_DATA_DIR";
  auto& recent = project::RecentFilesManager::GetInstance();
  const auto saved_recent = recent.GetRecentFiles();
  absl::Cleanup restore = [&] {
    if (saved_home.has_value()) {
      setenv("HOME", saved_home->c_str(), 1);
    } else {
      unsetenv("HOME");
    }
    setenv("YAZE_APP_DATA_DIR", saved_app_data->c_str(), 1);
    recent.Clear();
    for (auto it = saved_recent.rbegin(); it != saved_recent.rend(); ++it) {
      recent.AddFile(*it);
    }
  };
  ASSERT_EQ(setenv("HOME", home.path.c_str(), 1), 0);

  const auto startup_recents = [&] {
    ScopedImGuiContext imgui;
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    recent.Clear();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    return recent.GetRecentFiles();
  };
  const auto contains_checkout = [&](const std::vector<std::string>& files) {
    return std::find(files.begin(), files.end(), checkout_project) !=
           files.end();
  };

  EXPECT_FALSE(contains_checkout(startup_recents()))
      << "an isolated app-data root keeps the checkout out of recents";

  ASSERT_EQ(unsetenv("YAZE_APP_DATA_DIR"), 0);
  EXPECT_TRUE(contains_checkout(startup_recents()))
      << "normal startup still offers the local Oracle checkout";
}
#endif  // _WIN32

TEST(EditorManagerProjectActionsTest,
     BuildEnvironmentUsesRelocatedProjectContextWithoutChangingRequest) {
  ScopedTempDir temp(MakeTempDir("yaze_project_build_context"));
  const auto original = temp.path / "original";
  const auto relocated = temp.path / "copy with 'quotes'";
  std::filesystem::create_directories(original / "code folder");
  std::filesystem::create_directories(relocated);
  const auto original_project = original / "original.yaze";
  const auto copied_project = relocated / "copy.yaze";
  const auto rom = original / "source.sfc";
  const auto terrain = original / "terrain.json";
  const auto request = original / "request.json";
  WriteRomFile(rom);
  std::ofstream(terrain) << "terrain context canary";
  std::ofstream(request) << "request context canary";
  project::YazeProject model;
  model.name = "Build context";
  model.filepath = original_project.string();
  model.rom_filename = rom.string();
  model.code_folder = (original / "code folder").string();
  model.lyra_terrain_file = terrain.string();
  model.lyra_build_request_file = request.string();
  model.build_script = "./build_context.sh";
  ASSERT_OK(model.Save());
  ASSERT_OK(model.Open(original_project.string()));
  const auto original_bytes = ReadFile(original_project);
  ASSERT_OK(model.SaveAs(copied_project.string()));
  ASSERT_EQ(model.lyra_build_request_file, request.string());

  // A context canary is deliberately not an admitted expanded build. Exercise
  // environment construction directly; process/receipt admission has separate
  // real saved-project controls and must not accept this fake request.
  const auto environment = BuildProjectCommandEnvironment(model, rom.string());
  ASSERT_TRUE(environment.ok()) << environment.status();
  EXPECT_EQ(environment->at("YAZE_PROJECT_FILE"), copied_project.string());
  EXPECT_EQ(environment->at("YAZE_PROJECT_CODE_FOLDER"),
            (original / "code folder").string());
  EXPECT_EQ(environment->at("YAZE_PROJECT_ROM"), rom.string());
  EXPECT_EQ(environment->at("YAZE_LYRA_TERRAIN_FILE"), terrain.string());
  EXPECT_EQ(environment->at("OOS_LYRA_PROJECT"), copied_project.string());
  EXPECT_EQ(environment->at("OOS_LYRA_REQUEST"), request.string());

  model.code_folder.clear();
  model.rom_filename.clear();
  model.lyra_terrain_file.clear();
  model.lyra_build_request_file.clear();
  const auto empty_bindings =
      BuildProjectCommandEnvironment(model, rom.string());
  ASSERT_TRUE(empty_bindings.ok()) << empty_bindings.status();
  for (const char* key :
       {"YAZE_PROJECT_CODE_FOLDER", "YAZE_PROJECT_ROM",
        "YAZE_LYRA_TERRAIN_FILE", "OOS_LYRA_PROJECT", "OOS_LYRA_REQUEST"}) {
    EXPECT_EQ(empty_bindings->at(key), "") << key;
  }
  EXPECT_EQ(ReadFile(original_project), original_bytes);
  EXPECT_EQ(ReadFile(request), "request context canary");
  EXPECT_EQ(ReadFile(terrain), "terrain context canary");
}

TEST(EditorManagerProjectActionsTest,
     BuildCurrentProjectFallsBackToManifestBuildScript) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_manifest_script"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto marker_path = temp_dir.path / "manifest.marker";
  const auto script_path = temp_dir.path / "manifest_build.sh";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  WriteRomFile(temp_dir.path / "source.sfc");

  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\n";
    script << "printf 'manifest-build' > manifest.marker\n";
  }
  std::filesystem::permissions(script_path,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Generic Hack",
  "build_pipeline": {
    "build_script": "./manifest_build.sh"
  }
}
)json";
  }

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildManifestScript";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script.clear();
  project->hack_manifest_file = "hack_manifest.json";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_TRUE(std::filesystem::exists(marker_path));
  EXPECT_EQ(ReadFile(marker_path), "manifest-build");
#endif  // _WIN32
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesUnsavedRomBeforeStartingConfiguredScript) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_unsaved_rom"));
  const auto rom_path = temp_dir.path / "source.sfc";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(rom_path);
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  const auto project_path = temp_dir.path / "project.yaze";
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildUnsavedRom";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script = "./build_ok.sh";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0xA5));

  const auto status = manager->BuildCurrentProject();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Save project and ROM changes"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));
#endif
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesSavedCopyWhenProjectStillNamesOriginalRom) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  const auto original_flags = core::FeatureFlags::get();
  const auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = original_flags; });
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_saved_copy"));
  const auto rom_path = temp_dir.path / "source.sfc";
  const auto copy_path = temp_dir.path / "saved-copy.sfc";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(rom_path);
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  const auto project_path = temp_dir.path / "project.yaze";
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "BuildSavedCopy";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script = "./build_ok.sh";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_TRUE(std::filesystem::exists(marker_path));
  ASSERT_TRUE(std::filesystem::remove(marker_path));

  // This synthetic ROM tests Save As binding, not asset serialization. The
  // Oracle acceptance tests below exercise the actual build inputs separately.
  auto& flags = core::FeatureFlags::get();
  flags.kSaveDungeonMaps = flags.kSaveGraphicsSheet = flags.kSaveMessages =
      false;
  flags.kSaveAllPalettes = flags.kSaveGfxGroups = false;
  flags.dungeon = {.kSaveObjects = false,
                   .kSaveSprites = false,
                   .kSaveRoomHeaders = false,
                   .kSaveTorches = false,
                   .kSavePits = false,
                   .kSaveBlocks = false,
                   .kSaveCollision = false,
                   .kSaveWaterFillZones = false,
                   .kSaveChests = false,
                   .kSavePotItems = false,
                   .kSaveEntrances = false,
                   .kSavePalettes = false};
  flags.overworld.kSaveOverworldMaps = false;
  flags.overworld.kSaveOverworldEntrances = false;
  flags.overworld.kSaveOverworldExits = false;
  flags.overworld.kSaveOverworldItems = false;
  flags.overworld.kSaveOverworldProperties = false;
  flags.overworld.kSaveOverworldSprites = false;
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_OK(manager->SaveRomAs(copy_path.string()));
  ASSERT_TRUE(std::filesystem::exists(copy_path));
  const auto status = manager->BuildCurrentProject();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Build source mismatch"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));
#endif
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesMissingManifestFallbackBeforeStartingProcess) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_missing_manifest_script"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  WriteRomFile(temp_dir.path / "source.sfc");
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Editor-only fixture",
  "build_pipeline": {
    "build_script": "Scripts/Build/build_rom.sh"
  }
}
)json";
  }
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "EditorOnlyProject";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script.clear();
  project->hack_manifest_file = "hack_manifest.json";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  manager->QueueBuildCurrentProject();
  const auto status = ContentRegistry::Context::build_workflow_status();
  EXPECT_EQ(status.summary, "Build unavailable");
  EXPECT_NE(status.detail.find("Manifest build script is unavailable"),
            std::string::npos);
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesManifestDevelopmentRomMismatchBeforeProcess) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_manifest_source"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(temp_dir.path / "source.sfc");
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Manifest source fixture",
  "build_pipeline": {
    "dev_rom": "other.sfc",
    "build_script": "./build_ok.sh"
  }
}
)json";
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "ManifestSourceMismatch";
  project->filepath = project_path.string();
  project->rom_filename = (project_path.parent_path() / "source.sfc").string();
  project->build_script.clear();
  project->hack_manifest_file = "hack_manifest.json";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  const auto status = manager->BuildCurrentProject();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("manifest development ROM"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));
#endif
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesLiveProjectPanelAndRawProjectFileDraft) {
#ifdef _WIN32
  GTEST_SKIP() << "Test uses #!/bin/sh shebang + chmod exec, POSIX-only";
#else
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_build_live_project_drafts"));
  const auto rom_path = temp_dir.path / "source.sfc";
  const auto project_path = temp_dir.path / "project.yaze";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(rom_path);
  {
    std::ofstream project(project_path);
    ASSERT_TRUE(project.is_open());
    project << ProjectFileContents("Build Draft", rom_path)
            << "[build]\nbuild_script=./build_ok.sh\n";
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  auto* panel = manager->project_management_panel();
  ASSERT_NE(panel, nullptr);
  EXPECT_FALSE(session->project_dirty);
  panel->SetProjectDirty(true);
  EXPECT_FALSE(session->project_dirty);

  const auto panel_status = manager->BuildCurrentProject();
  EXPECT_EQ(panel_status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(
      std::string(panel_status.message()).find("unsaved project settings"),
      std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));

  panel->SetProjectDirty(false);
  manager->ShowProjectFileEditor();
  auto* raw_editor = manager->project_file_editor();
  ASSERT_NE(raw_editor, nullptr);
  MakeModifiedProjectDraft(raw_editor, manager->GetCurrentProject(),
                           ProjectFileContents("Unsaved Raw Draft", rom_path));
  EXPECT_FALSE(session->project_file_editor_state.modified);

  manager->QueueBuildCurrentProject();
  const auto build_status = ContentRegistry::Context::build_workflow_status();
  EXPECT_EQ(build_status.summary, "Build unavailable");
  EXPECT_NE(build_status.detail.find("unsaved project-file draft"),
            std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(marker_path));
#endif
}

TEST(EditorManagerProjectActionsTest,
     RunCurrentProjectPrefersManifestPatchedRomAndReloadsEmulator) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_run_project_output"));
  const auto project_path = temp_dir.path / "project.yaze";
  const auto source_rom = temp_dir.path / "editing_source.sfc";
  const auto valid_rom = temp_dir.path / "patched_valid.sfc";
  const auto manifest_path = temp_dir.path / "hack_manifest.json";
  const auto build_artifact = temp_dir.path / "run_target_artifact.sfc";
  const auto script_path = temp_dir.path / "build_run.sh";
  WriteRomFile(source_rom, "EDITING SOURCE ROM");
  WriteRomFile(build_artifact, "RUN TARGET ROM");
  WriteRomFile(valid_rom, "STALE RUN OUTPUT");
  {
    std::ofstream manifest(manifest_path);
    ASSERT_TRUE(manifest.is_open());
    manifest << R"json(
{
  "manifest_version": 2,
  "hack_name": "Generic Hack",
  "build_pipeline": {
    "patched_rom": "patched_valid.sfc"
  }
}
)json";
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\n";
    script << CopyCommand(build_artifact, valid_rom) << "\n";
  }
  std::filesystem::permissions(script_path,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  const auto source_sha256 = core::ComputeSourceArtifactFileSha256(source_rom);
  ASSERT_TRUE(source_sha256.ok()) << source_sha256.status();
  const auto target_sha256 =
      core::ComputeSourceArtifactFileSha256(build_artifact);
  ASSERT_TRUE(target_sha256.ok()) << target_sha256.status();
  ASSERT_NE(*source_sha256, *target_sha256);

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "RunProjectOutput";
  project->filepath = project_path.string();
  project->rom_filename = source_rom.string();
  project->build_target = "missing_output.sfc";
  project->hack_manifest_file = "hack_manifest.json";
#ifdef _WIN32
  project->build_script = CopyCommand(build_artifact, valid_rom);
#else
  project->build_script = "./build_run.sh";
#endif
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_OK(manager->RunCurrentProject());
  EXPECT_TRUE(manager->emulator().is_snes_initialized());
  EXPECT_TRUE(manager->emulator().running());
  ASSERT_NE(manager->ui_coordinator(), nullptr);
  EXPECT_TRUE(manager->ui_coordinator()->IsEmulatorVisible());
  const auto status = ContentRegistry::Context::run_workflow_status();
  EXPECT_EQ(status.state, ProjectWorkflowState::kSuccess);
  EXPECT_EQ(std::filesystem::path(status.detail), valid_rom);
  const auto loaded_sha256 =
      LoadedLoRomSha256(*manager, std::filesystem::file_size(valid_rom));
  EXPECT_EQ(loaded_sha256, *target_sha256);
  EXPECT_NE(loaded_sha256, *source_sha256);
  EXPECT_EQ(std::filesystem::path(manager->GetCurrentRom()->filename()),
            source_rom);
  const auto source_after = core::ComputeSourceArtifactFileSha256(source_rom);
  ASSERT_TRUE(source_after.ok()) << source_after.status();
  EXPECT_EQ(*source_after, *source_sha256);

  const auto& history = manager->toast_manager()->GetHistory();
  ASSERT_FALSE(history.empty());
  EXPECT_NE(history.front().message.find("patched_valid.sfc"),
            std::string::npos);
}

// A copied project keeps the original folder's manifest, whose absolute
// development and patched ROM paths name the original checkout. Build and Run
// must resolve the copy's own build target, never the original output.
TEST(EditorManagerProjectActionsTest,
     RunCurrentProjectUsesBuildTargetWhenManifestDescribesOtherSource) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_run_copied_project_output"));
  const auto original = temp_dir.path / "original";
  const auto copy = temp_dir.path / "copy";
  std::filesystem::create_directories(original);
  std::filesystem::create_directories(copy);
  const auto original_rom = original / "rom.sfc";
  const auto original_output = original / "patched.sfc";
  const auto copy_rom = copy / "rom.sfc";
  const auto copy_output = copy / "patched.sfc";
  const auto build_artifact = copy / "artifact.sfc";
  const auto script_path = copy / "build_run.sh";
  WriteRomFile(original_rom, "ORIGINAL SOURCE ROM");
  WriteRomFile(original_output, "ORIGINAL OUTPUT ROM");
  WriteRomFile(copy_rom, "COPY SOURCE ROM");
  WriteRomFile(build_artifact, "COPY BUILT ROM");
  {
    nlohmann::json manifest = {{"manifest_version", 2},
                               {"hack_name", "Copied Hack"},
                               {"build_pipeline",
                                {{"dev_rom", original_rom.string()},
                                 {"patched_rom", original_output.string()}}}};
    std::ofstream out(copy / "hack_manifest.json");
    ASSERT_TRUE(out.is_open());
    out << manifest.dump(2);
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\n";
    script << CopyCommand(build_artifact, copy_output) << "\n";
  }
  std::filesystem::permissions(script_path,
                               std::filesystem::perms::owner_exec |
                                   std::filesystem::perms::owner_read |
                                   std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  const auto original_output_sha =
      core::ComputeSourceArtifactFileSha256(original_output);
  ASSERT_TRUE(original_output_sha.ok()) << original_output_sha.status();
  const auto artifact_sha =
      core::ComputeSourceArtifactFileSha256(build_artifact);
  ASSERT_TRUE(artifact_sha.ok()) << artifact_sha.status();

  const auto project_path = copy / "project.yaze";
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "CopiedProject";
  project->filepath = project_path.string();
  project->rom_filename = copy_rom.string();
  project->build_target = "patched.sfc";
  project->hack_manifest_file = "hack_manifest.json";
#ifdef _WIN32
  project->build_script = CopyCommand(build_artifact, copy_output);
#else
  project->build_script = "./build_run.sh";
#endif
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(manager->GetCurrentProject()->hack_manifest.loaded());
  ASSERT_OK(manager->BuildCurrentProject());
  ASSERT_OK(manager->RunCurrentProject());
  const auto status = ContentRegistry::Context::run_workflow_status();
  EXPECT_EQ(status.state, ProjectWorkflowState::kSuccess);
  EXPECT_EQ(std::filesystem::path(status.detail), copy_output);
  EXPECT_EQ(
      LoadedLoRomSha256(*manager, std::filesystem::file_size(copy_output)),
      *artifact_sha);
  const auto original_after =
      core::ComputeSourceArtifactFileSha256(original_output);
  ASSERT_TRUE(original_after.ok()) << original_after.status();
  EXPECT_EQ(*original_after, *original_output_sha);
}

TEST(EditorManagerProjectActionsTest,
     BuildRefusesForeignManifestOutputWithoutBuildTarget) {
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  ScopedTempDir temp_dir(MakeTempDir("yaze_run_foreign_manifest_output"));
  const auto copy_rom = temp_dir.path / "rom.sfc";
  const auto marker_path = temp_dir.path / "build.marker";
  const auto script_path = temp_dir.path / "build_ok.sh";
  WriteRomFile(copy_rom, "COPY SOURCE ROM");
  // The original checkout still exists, as it does for a real copied project.
  std::filesystem::create_directories(temp_dir.path / "elsewhere");
  WriteRomFile(temp_dir.path / "elsewhere" / "rom.sfc", "ORIGINAL SOURCE ROM");
  {
    nlohmann::json manifest = {
        {"manifest_version", 2},
        {"hack_name", "Copied Hack"},
        {"build_pipeline",
         {{"dev_rom", (temp_dir.path / "elsewhere" / "rom.sfc").string()},
          {"patched_rom",
           (temp_dir.path / "elsewhere" / "patched.sfc").string()}}}};
    std::ofstream out(temp_dir.path / "hack_manifest.json");
    ASSERT_TRUE(out.is_open());
    out << manifest.dump(2);
  }
  {
    std::ofstream script(script_path);
    ASSERT_TRUE(script.is_open());
    script << "#!/bin/sh\nprintf 'built' > build.marker\n";
  }
  std::filesystem::permissions(
      script_path,
      std::filesystem::perms::owner_exec | std::filesystem::perms::owner_read,
      std::filesystem::perm_options::add);

  const auto project_path = temp_dir.path / "project.yaze";
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->name = "CopiedProjectNoTarget";
  project->filepath = project_path.string();
  project->rom_filename = copy_rom.string();
  project->hack_manifest_file = "hack_manifest.json";
  project->build_script = "./build_ok.sh";
  ASSERT_OK(SaveProjectFixture(*project));
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_TRUE(manager->GetCurrentProject()->hack_manifest.loaded());
  const auto status = manager->BuildCurrentProject();
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Run target mismatch"),
            std::string::npos)
      << status.message();
  EXPECT_FALSE(std::filesystem::exists(marker_path));
}

}  // namespace
}  // namespace yaze::editor
