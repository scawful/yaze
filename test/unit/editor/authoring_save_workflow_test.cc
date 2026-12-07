#include "unit/editor/authoring_save_workflow_test_support.h"

namespace yaze::editor {

using namespace authoring_save_workflow_test_support;

TEST(AuthoringFixtureSelectionTest, ExplicitEmptyRootIsRefused) {
  const auto result = ResolveAuthoringFixturePaths("");
  ASSERT_TRUE(absl::IsInvalidArgument(result.status()));
  EXPECT_NE(result.status().message().find(kAuthoringFixtureRootEnv),
            absl::string_view::npos);
}

TEST(AuthoringFixtureSelectionTest, ExplicitMissingRootDoesNotFallBack) {
  const auto root = test::UniqueTempPath("yaze-missing-authoring-fixture");
  const auto result = ResolveAuthoringFixturePaths(root.string().c_str());
  ASSERT_TRUE(absl::IsNotFound(result.status()));
  EXPECT_NE(result.status().message().find(root.string()),
            absl::string_view::npos);
  EXPECT_FALSE(std::filesystem::exists(root));
}

TEST(AuthoringFixtureSelectionTest, ExplicitBundleRequiresEveryFile) {
  const auto root = test::UniqueTempPath("yaze-selected-authoring-fixture");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code error;
    std::filesystem::remove_all(root, error);
  });
  const std::vector<std::filesystem::path> files = {
      root / "Roms/oos168.sfc", root / "Oracle-of-Secrets.yaze",
      root / "Roms/hack_manifest.json",
      root / "Data/dungeons/custom_collision.json",
      root / "Roms/alttp_vanilla.sfc"};
  for (const auto& path : files) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path);
    ASSERT_TRUE(output.good());
  }
  auto selected = ResolveAuthoringFixturePaths(root.string().c_str());
  ASSERT_OK(selected.status());
  EXPECT_EQ(selected->rom, files[0].string());
  EXPECT_EQ(selected->project, files[1].string());
  EXPECT_EQ(selected->manifest, files[2].string());
  EXPECT_EQ(selected->collision, files[3].string());
  EXPECT_EQ(selected->vanilla, files[4].string());
  EXPECT_EQ(selected->tracks,
            (root / "Sprites/Objects/data/minecart_tracks.asm").string());
  for (const auto& path : files) {
    std::filesystem::remove(path);
    const auto incomplete = ResolveAuthoringFixturePaths(root.string().c_str());
    ASSERT_TRUE(absl::IsNotFound(incomplete.status()));
    EXPECT_NE(incomplete.status().message().find(path.string()),
              absl::string_view::npos);
    std::ofstream output(path);
    ASSERT_TRUE(output.good());
  }
}

TEST_F(AuthoringSaveWorkflowTest, OracleProjectLoadsCanonicalMessagesOnOpen) {
  const auto fixture = CopyProject("yaze-project-message-autoload");
  const auto source_root = std::filesystem::path(kSharedProject).parent_path();
  const auto bundle_relative =
      std::filesystem::path("Data/dialogue/expanded_messages.json");
  const auto include_relative =
      std::filesystem::path("Core/Generated/expanded_messages.asm");
  for (const auto& relative : {bundle_relative, include_relative}) {
    std::filesystem::create_directories(
        (fixture.root / relative).parent_path());
    std::filesystem::copy_file(source_root / relative, fixture.root / relative);
  }
  // The source contract is project-relative, not relative to the ASM folder.
  auto project_bytes = ReadFile(fixture.project);
  std::string project_text(project_bytes.begin(), project_bytes.end());
  ReplaceAssignment(&project_text, "code_folder", "Core");
  {
    std::ofstream project_file(fixture.project);
    project_file << project_text;
  }
  const auto bundle_before = ReadFile(fixture.root / bundle_relative);
  const auto include_before = ReadFile(fixture.root / include_relative);
  const auto rom_before = ReadFile(fixture.rom);
  const auto source = nlohmann::json::parse(bundle_before);
  const auto& source_messages = source.at("messages");
  ASSERT_TRUE(source_messages.is_array());
  ASSERT_FALSE(source_messages.empty());

  for (const auto mode : {AssetLoadMode::kLazy, AssetLoadMode::kFull}) {
    SCOPED_TRACE(mode == AssetLoadMode::kLazy ? "lazy open" : "preloaded open");
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(mode);
    ASSERT_OK(manager_->OpenRomOrProject(fixture.project.string()));
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kMessage));
    auto* messages = manager_->GetCurrentEditorSet()->GetMessageEditor();
    ASSERT_NE(messages, nullptr);
    const auto& expanded =
        AuthoringSaveWorkflowTestPeer::ExpandedMessages(*messages);
    ASSERT_EQ(expanded.size(), source_messages.size());
    for (size_t i = 0; i < expanded.size(); ++i) {
      EXPECT_EQ(expanded[i].ID, source_messages[i].at("id"));
      EXPECT_EQ(expanded[i].RawString,
                source_messages[i].at("text").get<std::string>());
      EXPECT_TRUE(messages->OpenMessageById(0x18D + static_cast<int>(i)));
    }
    EXPECT_FALSE(messages->OpenMessageById(
        0x18D + static_cast<int>(source_messages.size())));
    EXPECT_FALSE(messages->CanUndo());
    EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
    EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
    EXPECT_OK(messages->Save());
    EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
    EXPECT_EQ(ReadFile(fixture.rom), rom_before);
    EXPECT_EQ(ReadFile(fixture.root / bundle_relative), bundle_before);
    EXPECT_EQ(ReadFile(fixture.root / include_relative), include_before);
    manager_.reset();
    gfx::Arena::Get().ClearTextureQueue();
  }
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       DungeonMapFloorControlsUndoRetrySaveAsReopen) {
  const auto fixture = CopyProject("yaze-map-floor-save");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* screen = manager_->GetCurrentEditorSet()->GetEditorAs<ScreenEditor>(
      EditorType::kScreen);
  ASSERT_NE(screen, nullptr);
  // This fixture explicitly opts into the bounded map-record save domain.
  // All other project save settings remain as the real authoring project sets them.
  core::FeatureFlags::get().kSaveDungeonMaps = true;
  const auto control_path = fixture.root / "control.sfc";
  ASSERT_OK(manager_->SaveRomAs(control_path.string()));
  const auto control = ReadFile(control_path);
  const auto all_before = screen->dungeon_maps_;
  ASSERT_EQ(all_before.size(), 14u);
  AuthoringSaveWorkflowTestPeer::SelectMapFloor(*screen, 0, 0);

  auto& io = ImGui::GetIO();
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  const auto frame = [&] {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(700, 700), ImGuiCond_Always);
    ImGui::Begin("DungeonMapFloorControls", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    AuthoringSaveWorkflowTestPeer::DrawMapTabs(*screen);
    ImGui::End();
    ImGui::Render();
  };
  frame();
  frame();
  const auto before = AuthoringSaveWorkflowTestPeer::MapSnapshot(*screen);
  std::optional<gui::WidgetIdRegistry::WidgetInfo> button;
  for (const auto& [path, item] :
       gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
    if (item.label == gui::WidgetIdRegistry::NormalizeLabel("Add Basement"))
      button = item;
  }
  ASSERT_TRUE(button);
  io.AddMousePosEvent((button->bounds.min_x + button->bounds.max_x) / 2,
                      (button->bounds.min_y + button->bounds.max_y) / 2);
  frame();
  io.AddMouseButtonEvent(0, true);
  frame();
  io.AddMouseButtonEvent(0, false);
  frame();
  frame();
  const auto after = AuthoringSaveWorkflowTestPeer::MapSnapshot(*screen);
  ASSERT_EQ(after.dungeon_map.map_data.nbr_of_basement,
            before.dungeon_map.map_data.nbr_of_basement + 1);
  EXPECT_EQ(after.dungeon_map.floor_index, before.dungeon_map.floor_index + 1);
  EXPECT_EQ(after.dungeon_map.map_data.floor_rooms[1],
            before.dungeon_map.map_data.floor_rooms[0]);
  EXPECT_TRUE(screen->HasPendingDungeonMapChanges());
  ASSERT_OK(screen->Undo());
  frame();
  frame();
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::MapSnapshot(*screen)
                .dungeon_map.floor_index,
            before.dungeon_map.floor_index);
  EXPECT_EQ(screen->dungeon_maps_[0].floor_rooms,
            before.dungeon_map.map_data.floor_rooms);
  ASSERT_OK(screen->Redo());
  frame();
  frame();
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::MapSnapshot(*screen)
                .dungeon_map.floor_index,
            after.dungeon_map.floor_index);
  const auto expected_maps = screen->dungeon_maps_;
  const auto plan = screen->PrepareDungeonMapSave();
  ASSERT_OK(plan.status());
  ASSERT_FALSE(plan->writes.empty());
  const auto undo_count = screen->undo_manager().UndoStackSize();
  const auto destination = fixture.root / "dungeon-map.sfc";
  const auto rom_before = manager_->GetCurrentRom()->vector();
  {
    test::ScopedRomStagingFailure fail;
    EXPECT_FALSE(manager_->SaveRomAs(destination.string()).ok());
  }
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), control_path.string());
  EXPECT_EQ(screen->undo_manager().UndoStackSize(), undo_count);
  EXPECT_TRUE(screen->HasPendingDungeonMapChanges());
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_FALSE(screen->HasPendingScreenChanges());
  EXPECT_EQ(screen->undo_manager().UndoStackSize(), undo_count);
  const auto saved = ReadFile(destination);
  ASSERT_EQ(saved.size(), control.size());
  // Account for every byte changed by map serialization and ROM checksum.
  for (size_t pc = 0; pc < saved.size(); ++pc) {
    if (saved[pc] == control[pc] || (pc >= 0x7FDC && pc < 0x7FE0))
      continue;
    EXPECT_TRUE(std::any_of(
        plan->writes.begin(), plan->writes.end(),
        [pc](const auto& write) {
          return pc >= static_cast<size_t>(write.pc_address) &&
                 pc < static_cast<size_t>(write.pc_address) + write.data.size();
        }))
        << "Unexpected changed PC byte " << pc;
  }
  ExpectProtectedRegionsMatch(
      control, saved,
      manager_->GetCurrentProject()->hack_manifest.protected_regions());

  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  ASSERT_OK(reopened->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* fresh = reopened->GetCurrentEditorSet()->GetEditorAs<ScreenEditor>(
      EditorType::kScreen);
  ASSERT_EQ(fresh->dungeon_maps_.size(), expected_maps.size());
  for (size_t d = 0; d < expected_maps.size(); ++d) {
    const auto& actual = fresh->dungeon_maps_[d];
    const auto& expected = expected_maps[d];
    EXPECT_EQ(actual.boss_room, expected.boss_room);
    EXPECT_EQ(actual.nbr_of_basement, expected.nbr_of_basement);
    EXPECT_EQ(actual.nbr_of_floor, expected.nbr_of_floor);
    EXPECT_EQ(actual.floor_rooms, expected.floor_rooms);
    EXPECT_EQ(actual.floor_gfx, expected.floor_gfx);
    if (d != 0) {
      EXPECT_EQ(actual.floor_rooms, all_before[d].floor_rooms);
      EXPECT_EQ(actual.floor_gfx, all_before[d].floor_gfx);
    }
  }
  EXPECT_FALSE(fresh->HasPendingScreenChanges());
  reopened.reset();
  ASSERT_OK(screen->Undo());
  EXPECT_TRUE(screen->HasPendingDungeonMapChanges());
  ASSERT_OK(screen->Redo());
  EXPECT_EQ(screen->dungeon_maps_[0].floor_rooms, expected_maps[0].floor_rooms);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest, ScreenSourcePixelsUndoReturnSaveAsReopen) {
  const auto fixture = CopyProject("yaze-screen-source-pixels");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* screen = manager_->GetCurrentEditorSet()->GetEditorAs<ScreenEditor>(
      EditorType::kScreen);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::OpenScreenGraphics(*screen));
  EXPECT_FALSE(screen->HasPendingScreenChanges());
  QualifySourcePixelRoundTrip(fixture);
  EXPECT_FALSE(screen->HasPendingScreenChanges());
}

TEST_F(AuthoringSaveWorkflowTest, GoronPaletteWordUndoRetrySaveAsReopen) {
  QualifyPaletteWordRoundTrip(/*dungeon_source=*/true);
}

TEST_F(AuthoringSaveWorkflowTest,
       InitializedOverworldPreservesUneditedBytesDuringDungeonSave) {
  const auto fixture = CopyProject("yaze_cross_editor_corner_save");
  const auto original = ReadFile(fixture.rom);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* overworld =
      manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  ASSERT_NE(overworld, nullptr);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*overworld));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  constexpr int kRoom = 0x89;
  auto& room = dungeon->rooms()[kRoom];
  room = zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kRoom);
  room.EnsureObjectsLoaded();
  ASSERT_EQ(room.GetTileObjects().size(), 126u);
  ASSERT_EQ(room.GetTileObjects()[51].id_, 0x31);
  ASSERT_EQ(room.GetTileObjects()[51].size_, 1);
  ASSERT_EQ(room.GetTileObjects()[54].id_, 0x31);
  ASSERT_EQ(room.GetTileObjects()[54].size_, 2);
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, kRoom);
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kRoom);
  auto& handler =
      viewer->object_interaction().entity_coordinator().tile_handler();
  handler.UpdateObjectsSize(kRoom, {51}, 3);
  handler.UpdateObjectsSize(kRoom, {54}, 4);
  ASSERT_EQ(room.GetTileObjects()[51].size_, 3);
  ASSERT_EQ(room.GetTileObjects()[54].size_, 4);
  const auto edited_objects = room.EncodeObjects();
  ASSERT_OK(dungeon->Undo());
  ASSERT_OK(dungeon->Redo());
  ASSERT_EQ(room.EncodeObjects(), edited_objects);

  // Exact independent bytes observed in the user's two corner edits. Do not
  // normalize a control save first: that would hide unrelated saver writes.
  auto expected = original;
  ASSERT_EQ(expected.at(0x14809C), 0x69);
  ASSERT_EQ(expected.at(0x1480A4), 0x88);
  ASSERT_EQ(expected.at(0x1480A5), 0x8E);
  expected[0x14809C] = 0x6B;
  expected[0x1480A4] = 0x89;
  expected[0x1480A5] = 0x8C;
  ASSERT_OK(manager_->SaveRom());
  const auto saved = ReadFile(fixture.rom);
  ASSERT_EQ(saved.size(), expected.size());
  size_t unexpected = 0;
  for (size_t i = 0; i < saved.size(); ++i) {
    if (saved[i] != expected[i]) {
      if (unexpected < 12)
        ADD_FAILURE() << "Unexpected save byte PC "
                      << absl::StrFormat("%06X", i) << ": "
                      << static_cast<int>(expected[i]) << " -> "
                      << static_cast<int>(saved[i]);
      ++unexpected;
    }
  }
  EXPECT_EQ(unexpected, 0u);

  // A second save and undo-save must preserve untouched bytes too, rather
  // than merely suppressing the first or treating all editor saves as no-ops.
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadFile(fixture.rom), expected);
  ASSERT_OK(dungeon->Undo());
  ASSERT_OK(dungeon->Undo());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadFile(fixture.rom), original);
  ASSERT_OK(dungeon->Redo());
  ASSERT_OK(dungeon->Redo());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadFile(fixture.rom), expected);
  manager_.reset();
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto fresh = zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kRoom);
  EXPECT_EQ(fresh.EncodeObjects(), edited_objects);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       OverworldMetadataSaveFailureRetryUndoPreservesUneditedScreenSlots) {
  const auto fixture = CopyProject("yaze-overworld-metadata-preservation");
  const auto original = ReadFile(fixture.rom);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* editor = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(editor, nullptr);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*editor));
  constexpr int kParent = 0x30;
  constexpr int kChild = 0x31;
  const auto* parent = editor->overworld().overworld_map(kParent);
  ASSERT_EQ(editor->overworld().overworld_map(kChild)->parent(), kParent);
  const int old_background = parent->area_specific_bg_color();
  const int new_background = old_background ^ 0x0421;
  const int old_message = parent->message_id();
  const int new_message = old_message ^ 1;
  const int old_palette = parent->area_palette();
  const int new_palette = old_palette == 0 ? 1 : 0;
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::EditProperty(
      *editor, {kChild, OverworldPropertyField::kAreaSpecificBgColor, 0,
                new_background}));
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::EditProperty(
      *editor, {kChild, OverworldPropertyField::kMessageId, 0, new_message}));
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::EditAreaPalette(*editor, kChild,
                                                           new_palette));
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*editor));
  EXPECT_EQ(parent->area_specific_bg_color(), new_background);
  EXPECT_EQ(parent->message_id(), new_message);
  EXPECT_EQ(parent->area_palette(), new_palette);
  const auto* child = editor->overworld().overworld_map(kChild);
  EXPECT_NE(child->area_specific_bg_color(), new_background);
  // Rendering and its editor must use the parent while storage keeps the
  // dormant child value. Exercise the actual picker, not a duplicate resolver.
  for (int frame = 0; frame < 2; ++frame) {
    const auto picker =
        AuthoringSaveWorkflowTestPeer::DrawBackgroundColorPicker(*editor,
                                                                 kChild);
    EXPECT_NE(
        picker.find(absl::StrFormat("SNES Color: 0x%04X", new_background)),
        std::string::npos);
  }
  ASSERT_OK(editor->overworld().EnsureMapBuilt(kChild));
  EXPECT_EQ(child->area_render_properties().area_specific_bg_color,
            new_background);
  const auto graphics_context =
      zelda3::DescribeOverworldGraphicsContext(*child);
  const auto backdrop = std::find_if(
      graphics_context.palettes.begin(), graphics_context.palettes.end(),
      [](const auto& palette) { return palette.name == "backdrop"; });
  ASSERT_NE(backdrop, graphics_context.palettes.end());
  EXPECT_EQ(backdrop->selector, new_background);
  EXPECT_TRUE(backdrop->inherited);

  // Parent properties are intentionally edited. Unused child sign/background
  // slots and every unrelated byte must keep their original stored values.
  auto expected = original;
  const auto write_word = [&](int address, int value) {
    expected.at(address) = value & 0xFF;
    expected.at(address + 1) = value >> 8;
  };
  write_word(zelda3::OverworldCustomAreaSpecificBGPalette + 2 * kParent,
             new_background);
  write_word(zelda3::GetOverworldMessagesExpanded() + 2 * kParent, new_message);
  // Oracle's docks are the wide area $30/$31; $38/$39 is a separate wide area.
  for (const int map : {0x30, 0x31}) {
    expected.at(zelda3::kOverworldPalettesScreenToSetNew + map) = new_palette;
  }
  const auto pending = manager_->GetCurrentRom()->vector();
  ASSERT_TRUE(manager_->GetCurrentRom()->dirty());
  {
    test::ScopedRomStagingFailure fault;
    const auto failed = manager_->SaveRom();
    EXPECT_FALSE(failed.ok());
    EXPECT_NE(failed.message().find("staging failure injected for testing"),
              absl::string_view::npos)
        << failed;
  }
  EXPECT_EQ(ReadFile(fixture.rom), original);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), pending);
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  EXPECT_EQ(parent->message_id(), new_message);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadFile(fixture.rom), expected);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadFile(fixture.rom), expected);
  for (int i = 0; i < 3; ++i)
    ASSERT_OK(editor->Undo());
  EXPECT_EQ(parent->area_specific_bg_color(), old_background);
  EXPECT_EQ(parent->message_id(), old_message);
  EXPECT_EQ(parent->area_palette(), old_palette);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadFile(fixture.rom), original);
  for (int i = 0; i < 3; ++i)
    ASSERT_OK(editor->Redo());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadFile(fixture.rom), expected);
  manager_.reset();
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* reopened =
      manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  const auto* fresh_parent = reopened->overworld().overworld_map(kParent);
  EXPECT_EQ(fresh_parent->area_specific_bg_color(), new_background);
  EXPECT_EQ(fresh_parent->message_id(), new_message);
  EXPECT_EQ(fresh_parent->area_palette(), new_palette);
  EXPECT_EQ(ReadFile(fixture.rom), expected);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest, OverworldPaletteWordUndoRetrySaveAsReopen) {
  QualifyPaletteWordRoundTrip(/*dungeon_source=*/false);
}

void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    QualifyPaletteWordRoundTrip(bool dungeon_source) {
  const auto fixture = CopyProject("yaze-palette-word-roundtrip");
  Open(fixture);
  const auto editor_type =
      dungeon_source ? EditorType::kDungeon : EditorType::kOverworld;
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(editor_type));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* editors = manager_->GetCurrentEditorSet();
  auto* graphics = editors->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  constexpr int kRoom = 0x89;
  constexpr int kMap = 0;
  int palette_id = -1;
  if (dungeon_source) {
    auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(editor_type);
    AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kRoom);
    ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
    auto& room = dungeon->rooms()[kRoom];
    room.PrepareForRender();
    palette_id = room.ResolveDungeonPaletteId();
    for (const auto& object : room.GetTileObjects()) {
      AuthoringSaveWorkflowTestPeer::OpenObjectGraphics(*dungeon, kRoom,
                                                        object);
      if (state.source_context)
        break;
    }
  } else {
    auto* ow = editors->GetEditorAs<OverworldEditor>(editor_type);
    ow->SelectMapForEditing(kMap, false);
    ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
    palette_id = ow->overworld().overworld_map(kMap)->render_main_palette();
    for (int x = 0; x < 32 && !state.source_context; ++x) {
      for (int y = 0; y < 32 && !state.source_context; ++y) {
        const auto tile = ow->overworld().GetMapTiles(0)[x][y];
        for (int quadrant = 0; quadrant < 4 && !state.source_context;
             ++quadrant)
          (void)ow->OpenGraphicsForTile16Quadrant(tile, quadrant);
      }
    }
  }
  ASSERT_TRUE(state.source_context);
  ASSERT_TRUE(state.SourceTarget());
  ASSERT_TRUE(state.source_context->render_preview);
  auto& palettes = gfx::PaletteManager::Get();
  ASSERT_TRUE(palettes.IsManaging(state.game_data));
  ASSERT_TRUE(core::FeatureFlags::get().kSaveAllPalettes ||
              core::FeatureFlags::get().dungeon.kSavePalettes);

  // Establish a product-saved control: existing serializers can normalize data
  // on the first save. The color edit must add only its word to this baseline.
  const auto control_path = fixture.root / "control.sfc";
  ASSERT_OK(manager_->SaveRomAs(control_path.string()));
  const auto control = ReadFile(control_path);
  const auto before = state.source_context->render_preview();
  ASSERT_OK(before.status());
  ASSERT_FALSE(before->empty());
  ASSERT_EQ(before->format, usage_preview::PreviewImage::Format::kIndexed);
  const std::string group = dungeon_source ? "dungeon_main" : "ow_main";
  const int colors_per_row = dungeon_source ? 15 : 7;
  const int last_row = dungeon_source ? 7 : 6;
  // Choose a color actually drawn in the unmodified room/map, rather than
  // inserting a synthetic Tile16 or changing the source object's tilewords.
  const auto used = std::find_if(
      before->pixels.begin(), before->pixels.end(), [&](uint8_t pixel) {
        return pixel / 16 >= 2 && pixel / 16 <= last_row && pixel % 16 >= 1 &&
               pixel % 16 <= colors_per_row;
      });
  ASSERT_NE(used, before->pixels.end());
  const int display_index = *used;
  const int color_index =
      (display_index / 16 - 2) * colors_per_row + display_index % 16 - 1;
  const auto original = palettes.GetColor(group, palette_id, color_index);
  const gfx::SnesColor changed(original.snes() ^ 0x7FFF);
  const auto address = gfx::GetPaletteAddress(group, palette_id, color_index);
  ASSERT_LT(address + 1, control.size());
  ASSERT_EQ(control[address] | (control[address + 1] << 8), original.snes());
  const auto sheet =
      state.game_data->sheet_store.Sheet(state.SourceTarget()->sheet_id);
  const std::vector<uint8_t> original_pixels(sheet.begin(), sheet.end());
  const auto before_rgba = before->ToRgba();
  auto check_preview = [&](const gfx::SnesColor& color, bool edited) {
    ASSERT_OK(graphics->Update());
    ASSERT_TRUE(state.source_context->palette_error.empty());
    const auto image = state.source_context->render_preview();
    ASSERT_OK(image.status());
    ASSERT_LT(display_index, image->colors.size());
    EXPECT_EQ(image->pixels, before->pixels);
    const auto rgb = color.rgb();
    EXPECT_EQ(image->colors[display_index].r, static_cast<uint8_t>(rgb.x));
    EXPECT_EQ(image->colors[display_index].g, static_cast<uint8_t>(rgb.y));
    EXPECT_EQ(image->colors[display_index].b, static_cast<uint8_t>(rgb.z));
    EXPECT_EQ(image->ToRgba() == before_rgba, !edited);
    EXPECT_EQ(
        state.game_data->sheet_store.Sheet(state.SourceTarget()->sheet_id),
        absl::MakeConstSpan(original_pixels));
    EXPECT_FALSE(graphics->HasPendingGraphicsChanges());
  };
  check_preview(original, false);
  const auto undo_count = palettes.GetUndoStackSize();
  ASSERT_OK(palettes.BeginColorEdit(group, palette_id, color_index));
  ASSERT_OK(palettes.SetColor(group, palette_id, color_index,
                              gfx::SnesColor(original.snes() ^ 0x001F)));
  ASSERT_OK(palettes.SetColor(group, palette_id, color_index, changed));
  check_preview(changed, true);
  palettes.CommitColorEdit();
  EXPECT_EQ(palettes.GetUndoStackSize(), undo_count + 1);
  palettes.Undo();
  check_preview(original, false);
  palettes.Redo();
  check_preview(changed, true);
  ASSERT_TRUE(palettes.HasUnsavedChanges());
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), control);

  const auto destination = fixture.root / "palette-edited.sfc";
  const auto filename = manager_->GetCurrentRom()->filename();
  {
    test::ScopedRomStagingFailure fault;
    const auto failed = manager_->SaveRomAs(destination.string());
    EXPECT_FALSE(failed.ok());
    EXPECT_NE(failed.message().find("staging failure injected for testing"),
              absl::string_view::npos)
        << failed;
  }
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), filename);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), control);
  EXPECT_EQ(ReadFile(control_path), control);
  EXPECT_TRUE(palettes.HasUnsavedChanges());
  EXPECT_EQ(palettes.GetUndoStackSize(), undo_count + 1);
  check_preview(changed, true);
  palettes.Undo();
  check_preview(original, false);
  palettes.Redo();
  check_preview(changed, true);
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_FALSE(palettes.HasUnsavedChanges());
  const auto saved = ReadFile(destination);
  ASSERT_EQ(saved.size(), control.size());
  auto expected = control;
  expected[address] = changed.snes() & 0xFF;
  expected[address + 1] = changed.snes() >> 8;
  // The normal file save may update the SNES checksum/complement.
  std::copy_n(saved.begin() + 0x7FDC, 4, expected.begin() + 0x7FDC);
  EXPECT_EQ(saved, expected);
  ExpectProtectedRegionsMatch(
      ReadFile(fixture.rom), saved,
      manager_->GetCurrentProject()->hack_manifest.protected_regions());

  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  ASSERT_OK(reopened->EnsureEditorAssetsLoaded(editor_type));
  EXPECT_EQ(palettes.GetColor(group, palette_id, color_index).snes(),
            changed.snes());
  EXPECT_FALSE(palettes.HasUnsavedChanges());
  if (dungeon_source) {
    auto* dungeon =
        reopened->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
            editor_type);
    AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kRoom);
    ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
    auto& room = dungeon->rooms()[kRoom];
    room.PrepareForRender();
    EXPECT_EQ(room.ResolveDungeonPaletteId(), palette_id);
    EXPECT_EQ(room.rendered_dungeon_palette()[color_index].snes(),
              changed.snes());
  } else {
    auto* ow = reopened->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
        editor_type);
    ow->SelectMapForEditing(kMap, false);
    ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
    EXPECT_EQ(ow->map_bitmap(kMap).palette()[display_index].snes(),
              changed.snes());
  }
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  RecordProperty("palette_word_pc", address);
  RecordProperty("palette_group", group);
  RecordProperty("palette_id", palette_id);
  RecordProperty("color_index", color_index);
  RecordProperty("original_word", original.snes());
  RecordProperty("saved_word", changed.snes());
  RecordProperty("saved_rom_sha1",
                 util::ComputeFileSha1Hex(destination.string()));
}

TEST_F(AuthoringSaveWorkflowTest,
       OverworldPaletteColorsRefreshCanvasAndOpenGraphicsWithoutSave) {
  const auto fixture = CopyProject("yaze-overworld-live-colors");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* ow = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ow->SelectMapForEditing(0, false);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
  auto& world = ow->overworld();
  ASSERT_OK(world.EnsureMapBuilt(0x40));
  // A declared disposable Tile16 variant addresses main-palette color 0:
  // slot 1 uses the left half, row 2, raw pixel index 1 -> display index 33.
  const gfx::TileInfo info(64, 2, false, false, false);
  (*world.mutable_tiles16())[0] = gfx::Tile16(info, info, info, info);
  ASSERT_OK(ow->OpenGraphicsForTile16Quadrant(0, 0));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ASSERT_TRUE(state.SourceTarget());
  const auto target = *state.SourceTarget();
  const auto* map = world.overworld_map(0);
  const auto* other_world = world.overworld_map(0x40);
  const int palette_id = map->render_main_palette();
  const auto unrelated_before = other_world->current_palette()[33];
  auto& palettes = gfx::PaletteManager::Get();
  ASSERT_TRUE(palettes.IsManaging(state.game_data));
  const auto original = palettes.GetColor("ow_main", palette_id, 0);
  ASSERT_EQ(target.palette[1].snes(), original.snes());
  const gfx::SnesColor changed(original.snes() ^ 0x7FFF);
  const auto bytes = manager_->GetCurrentRom()->vector();
  const auto indices = ow->map_bitmap(0).vector();
  const int offset =
      (target.tile_index / 16) * 8 * 128 + (target.tile_index % 16) * 8;
  const int before_pixel =
      state.game_data->sheet_store.Sheet(target.sheet_id)[offset];
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(
      *graphics, offset % 128, offset / 128, (before_pixel + 1) % 8);
  const auto sheet_revision =
      state.game_data->sheet_store.Revision(target.sheet_id);
  auto check = [&](const gfx::SnesColor& color) {
    EXPECT_OK(graphics->Update());
    EXPECT_TRUE(state.source_context->palette_error.empty())
        << state.source_context->palette_error;
    EXPECT_EQ(state.SourceTarget()->palette[1].snes(), color.snes());
    EXPECT_EQ(map->current_palette()[33].snes(), color.snes());
    EXPECT_EQ(ow->map_bitmap(0).palette()[33].snes(), color.snes());
    const auto preview = state.source_context->render_preview();
    ASSERT_OK(preview.status());
    const auto rgb = color.rgb();
    EXPECT_EQ(preview->colors[33].r, static_cast<uint8_t>(rgb.x));
    EXPECT_EQ(preview->colors[33].g, static_cast<uint8_t>(rgb.y));
    EXPECT_EQ(preview->colors[33].b, static_cast<uint8_t>(rgb.z));
  };
  ASSERT_OK(palettes.SetColor("ow_main", palette_id, 0, changed));
  check(changed);
  palettes.Undo();
  check(original);
  palettes.Redo();
  check(changed);
  palettes.DiscardAllChanges();
  check(original);
  EXPECT_EQ(ow->map_bitmap(0).vector(), indices);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), bytes);
  EXPECT_EQ(state.game_data->sheet_store.Revision(target.sheet_id),
            sheet_revision);
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  if (other_world->render_main_palette() != palette_id)
    EXPECT_EQ(other_world->current_palette()[33].snes(),
              unrelated_before.snes());

  // Activating another actual editor session must not recolor this canvas.
  auto other = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*other, &renderer_);
  other->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(other->OpenRomOrProject(fixture.project.string()));
  ASSERT_OK(other->EnsureEditorAssetsLoaded(EditorType::kPalette));
  ASSERT_OK(palettes.SetColor("ow_main", palette_id, 0, changed));
  EXPECT_EQ(map->current_palette()[33].snes(), original.snes());
  EXPECT_EQ(ow->map_bitmap(0).palette()[33].snes(), original.snes());
  gfx::Arena::Get().ClearTextureQueue();
  other.reset();
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       OverworldLiveGraphicsAndAreaPaletteStayInOverworldAndRefresh) {
  const auto fixture = CopyProject("yaze-overworld-live-side-by-side");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  manager_->SwitchToEditor(EditorType::kOverworld, true);
  ASSERT_NE(manager_->GetCurrentEditor(), nullptr);
  EXPECT_EQ(manager_->GetCurrentEditor()->type(), EditorType::kOverworld);

  auto* ow = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  ASSERT_NE(ow, nullptr);
  ow->SelectMapForEditing(0, false);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));

  auto& world = ow->overworld();
  absl::Status opened = absl::NotFoundError("No editable tile on map");
  OverworldContextTarget accepted_target;
  int accepted_quadrant = 0;
  for (int y = 0; y < 32 && !opened.ok(); ++y) {
    for (int x = 0; x < 32 && !opened.ok(); ++x) {
      const auto tile = world.GetMapTiles(0)[x][y];
      for (int quadrant = 0; quadrant < 4 && !opened.ok(); ++quadrant) {
        OverworldContextTarget clicked;
        clicked.map_id = 0;
        clicked.parent_map_id = world.overworld_map(0)->parent();
        clicked.world = 0;
        clicked.game_state = 0;
        clicked.world_position =
            ImVec2(x * 16 + (quadrant % 2) * 8, y * 16 + (quadrant / 2) * 8);
        clicked.tile16_id = tile;
        opened = ow->OpenGraphicsForContextTile16Live(clicked);
        if (opened.ok()) {
          accepted_target = clicked;
          accepted_quadrant = quadrant;
        }
      }
    }
  }
  ASSERT_OK(opened);
  const auto expected_palette = ResolveOverworldPaletteTarget(
      *world.overworld_map(0), world.tiles16()[accepted_target.tile16_id],
      accepted_quadrant, ow->game_data());
  ASSERT_TRUE(expected_palette.ok()) << expected_palette.status();
  ASSERT_OK(ow->OpenAreaPaletteForContext(accepted_target));

  // Both actions must keep Overworld active while pinning Pixel + Palette
  // panels open for side-by-side editing.
  ASSERT_NE(manager_->GetCurrentEditor(), nullptr);
  EXPECT_EQ(manager_->GetCurrentEditor()->type(), EditorType::kOverworld);
  const size_t session_id = manager_->GetCurrentSessionId();
  EXPECT_TRUE(manager_->window_manager().IsWindowOpen(session_id,
                                                      "graphics.pixel_editor"));
  EXPECT_TRUE(manager_->window_manager().IsWindowPinned(
      session_id, "graphics.pixel_editor"));
  EXPECT_TRUE(manager_->window_manager().IsWindowOpen(
      session_id, expected_palette->window_id));
  EXPECT_TRUE(manager_->window_manager().IsWindowPinned(
      session_id, expected_palette->window_id));

  // Sheet pixel edits in the shared session store must refresh the Overworld
  // bitmap while remaining in OverworldEditor.
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(graphics, nullptr);
  auto& gfx_state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ASSERT_TRUE(gfx_state.SourceTarget());
  const auto gfx_target = *gfx_state.SourceTarget();
  const int offset =
      (gfx_target.tile_index / 16) * 8 * 128 + (gfx_target.tile_index % 16) * 8;
  const uint8_t before_px =
      gfx_state.game_data->sheet_store.Sheet(gfx_target.sheet_id)[offset];
  const auto before_bitmap = ow->map_bitmap(0).vector();
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(
      *graphics, offset % 128, offset / 128, (before_px + 1) % 8);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
  EXPECT_EQ(manager_->GetCurrentEditor()->type(), EditorType::kOverworld);
  EXPECT_NE(ow->map_bitmap(0).vector(), before_bitmap);

  // Area palette edits through PaletteManager must recolor the Overworld map
  // without leaving OverworldEditor.
  auto* map = world.overworld_map(0);
  const int palette_id = map->render_main_palette();
  auto& palettes = gfx::PaletteManager::Get();
  const auto original_color = palettes.GetColor("ow_main", palette_id, 0);
  const gfx::SnesColor updated_color(original_color.snes() ^ 0x7FFF);
  ASSERT_OK(palettes.SetColor("ow_main", palette_id, 0, updated_color));
  EXPECT_EQ(map->current_palette()[33].snes(), updated_color.snes());
  EXPECT_EQ(ow->map_bitmap(0).palette()[33].snes(), updated_color.snes());
  EXPECT_EQ(manager_->GetCurrentEditor()->type(), EditorType::kOverworld);

  palettes.DiscardAllChanges();
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
}

TEST_F(AuthoringSaveWorkflowTest, OverworldSourcePixelsUndoReturnSaveAsReopen) {
  const auto fixture = CopyProject("yaze-overworld-source-pixels");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* overworld =
      manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  overworld->SetCurrentMap(0);
  auto& world = overworld->overworld();
  absl::Status opened = absl::NotFoundError("No editable tile on map");
  OverworldContextTarget accepted_target;
  for (int y = 0; y < 32 && !opened.ok(); ++y) {
    for (int x = 0; x < 32 && !opened.ok(); ++x) {
      const auto tile = world.GetMapTiles(0)[x][y];
      for (int quadrant = 0; quadrant < 4 && !opened.ok(); ++quadrant) {
        OverworldContextTarget clicked;
        clicked.map_id = 0;
        clicked.parent_map_id = world.overworld_map(0)->parent();
        clicked.world = 0;
        clicked.game_state = 0;
        clicked.world_position =
            ImVec2(x * 16 + (quadrant % 2) * 8, y * 16 + (quadrant / 2) * 8);
        clicked.tile16_id = tile;
        // Navigation since menu opening must not choose another map's colors.
        overworld->SetCurrentMap(0x30);
        opened = overworld->OpenGraphicsForContextTile16(clicked);
        if (opened.ok()) {
          accepted_target = clicked;
        }
      }
    }
  }
  ASSERT_OK(opened);
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ASSERT_TRUE(state.source_context);
  EXPECT_EQ(state.source_context->resolved.id, 0);
  EXPECT_EQ(state.source_context->resolved.slots.size(), 16u);
  EXPECT_EQ(overworld->current_map_id(), 0);
  ASSERT_FALSE(state.source_context->targets.empty());
  EXPECT_NE(state.SourceTarget()->source_orientation_mask, 0);
  state.selection.is_floating = true;
  overworld->SetCurrentMap(0x30);
  const auto refused = overworld->OpenGraphicsForContextTile16(accepted_target);
  EXPECT_EQ(refused.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(refused.message().find("floating paste"), absl::string_view::npos);
  EXPECT_EQ(overworld->current_map_id(), 0x30);
  EXPECT_TRUE(state.selection.is_floating);
  state.selection.is_floating = false;
  ASSERT_OK(overworld->OpenGraphicsForContextTile16(accepted_target));
  QualifySourcePixelRoundTrip(fixture);
}

TEST_F(AuthoringSaveWorkflowTest, SpriteSourcePixelsUndoReturnSaveAsReopen) {
  const auto fixture = CopyProject("yaze-sprite-source-pixels");
  zsprite::ZSprite source;
  source.editor.Frames.resize(1);
  source.editor.Frames[0].Tiles.emplace_back(128, 112, false, false, 0x100, 0,
                                             false, 3);
  const auto asset = fixture.root / "context-sprite.zsm";
  ASSERT_OK(source.Save(asset.string()));
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kSprite));
  auto* sprite = manager_->GetCurrentEditorSet()->GetEditorAs<SpriteEditor>(
      EditorType::kSprite);
  ASSERT_OK(sprite->OpenSpriteAsset(asset.string()));
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::OpenSpriteGraphics(*sprite));
  QualifySourcePixelRoundTrip(fixture);
}

TEST_F(AuthoringSaveWorkflowTest,
       DungeonSheetAssignmentUndoAfterNavigationSaveAsReopen) {
  QualifySharedGraphicsAssignment(/*custom_sheets=*/true);
}

TEST_F(AuthoringSaveWorkflowTest,
       SharedDungeonOverworldAssignmentUndoRedoSaveAsReopen) {
  QualifySharedGraphicsAssignment(/*custom_sheets=*/false);
}

TEST_F(AuthoringSaveWorkflowTest, RoomsetGraphicsHostSaveAsReopen) {
  QualifySharedGraphicsAssignment(true, EditorType::kGraphics);
}

TEST_F(AuthoringSaveWorkflowTest, RoomsetOverworldHostSaveAsReopen) {
  QualifySharedGraphicsAssignment(false, EditorType::kOverworld);
}

void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    QualifySharedGraphicsAssignment(bool custom_sheets, EditorType host_type) {
  auto fixture = CopyProject("yaze-room-sheet-assignment");
  if (!custom_sheets) {
    // Declared legacy-assignment fixture: Oracle normally overrides every
    // background slot. Disable that feature only in this disposable copy.
    std::fstream rom(fixture.rom,
                     std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(rom.good());
    rom.seekp(zelda3::OverworldCustomTileGFXGroupEnabled);
    rom.put(0);
    rom.close();
    fixture.source_hash = util::ComputeFileSha1Hex(fixture.rom.string());
  }
  const auto assets = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/Objects/Data";
  for (const auto& entry : std::filesystem::directory_iterator(assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin") {
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
    }
  }
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().kSaveGfxGroups);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  constexpr int kRoom = 0x89;
  constexpr int kSlot = 3;
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, 5));
  auto& room = dungeon->rooms()[kRoom];
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, kRoom);
  room.PrepareForRender();
  auto* data = room.game_data();
  const int group = room.blockset();
  ASSERT_TRUE(data->gfx_groups_loaded);
  // Reading usage must not initialize the other editor merely to show counts.
  const bool overworld_was_created =
      manager_->GetCurrentEditorSet()->GetExistingEditor(
          EditorType::kOverworld) != nullptr;
  auto room_usage = dungeon->GetRoomGraphicsUsage(group);
  ASSERT_OK(room_usage.status());
  const auto measure_usage = [&](const char* property) {
    const auto start = std::chrono::steady_clock::now();
    for (int scan = 0; scan < 20; ++scan) {
      EXPECT_OK(dungeon->GetRoomGraphicsUsage(group).status());
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start);
    RecordProperty(property, static_cast<int>(elapsed.count() / 20));
  };
  measure_usage("room_usage_rom_mean_us");
  const auto zero_group_before = dungeon->GetRoomGraphicsUsage(0);
  ASSERT_OK(zero_group_before.status());
  ASSERT_FALSE(dungeon->rooms()[0x100].IsLoaded());
  const auto zero_group_after = dungeon->GetRoomGraphicsUsage(0);
  ASSERT_OK(zero_group_after.status());
  EXPECT_EQ(zero_group_before->rooms, zero_group_after->rooms);
  EXPECT_FALSE(room_usage->uses_live_overworld);
  EXPECT_EQ(manager_->GetCurrentEditorSet()->GetExistingEditor(
                EditorType::kOverworld) != nullptr,
            overworld_was_created);
  EXPECT_NE(
      std::find(room_usage->rooms.begin(), room_usage->rooms.end(), kRoom),
      room_usage->rooms.end());
  const int other_group = (group + 1) % data->room_blockset_ids.size();
  ASSERT_OK(dungeon->EditRoomMetadata(
      kRoom, {RoomMetadataField::kBlockset, other_group}));
  room_usage = dungeon->GetRoomGraphicsUsage(group);
  ASSERT_OK(room_usage.status());
  EXPECT_EQ(
      std::find(room_usage->rooms.begin(), room_usage->rooms.end(), kRoom),
      room_usage->rooms.end());
  ASSERT_OK(dungeon->Undo());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* overworld =
      manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::EditAreaGraphics(*overworld, 0,
                                                            other_group));
  auto other_usage = dungeon->GetRoomGraphicsUsage(group);
  ASSERT_OK(other_usage.status());
  EXPECT_TRUE(other_usage->uses_live_overworld);
  EXPECT_EQ(
      std::find(other_usage->ow_areas.begin(), other_usage->ow_areas.end(), 0),
      other_usage->ow_areas.end());
  EXPECT_EQ(std::find(other_usage->overridden_ow_areas.begin(),
                      other_usage->overridden_ow_areas.end(), 0),
            other_usage->overridden_ow_areas.end());
  // Explicitly share the room's group through the normal property edit path.
  ASSERT_OK(
      AuthoringSaveWorkflowTestPeer::EditAreaGraphics(*overworld, 0, group));
  overworld->SelectMapForEditing(0, false);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*overworld));
  const auto shared_usage = dungeon->GetRoomGraphicsUsage(group);
  ASSERT_OK(shared_usage.status());
  measure_usage("room_usage_live_mean_us");
  EXPECT_TRUE(shared_usage->uses_live_overworld);
  EXPECT_EQ(shared_usage->unscanned_rooms, 0);
  EXPECT_EQ(shared_usage->unscanned_ow_areas, 0);
  const auto& map_users = custom_sheets ? shared_usage->overridden_ow_areas
                                        : shared_usage->ow_areas;
  EXPECT_NE(std::find(map_users.begin(), map_users.end(), 0), map_users.end());
  if (custom_sheets)
    EXPECT_TRUE(shared_usage->ow_areas.empty());
  auto capture_overworld = [&]() {
    const auto* map = overworld->overworld().overworld_map(0);
    EXPECT_EQ(map->game_state(), overworld->game_state());
    std::vector<uint16_t> palette;
    for (const auto& color : map->current_palette())
      palette.push_back(color.snes());
    return std::make_tuple(
        map->current_graphics(), overworld->map_bitmap(0).vector(),
        overworld->tile16_blockset().atlas.vector(), palette);
  };
  auto expect_overworld = [&](const auto& expected, const char* phase) {
    SCOPED_TRACE(phase);
    const auto actual = capture_overworld();
    const auto compare = [](const auto& a, const auto& b, const char* surface) {
      SCOPED_TRACE(surface);
      ASSERT_EQ(a.size(), b.size());
      const auto mismatch = std::mismatch(a.begin(), a.end(), b.begin());
      EXPECT_TRUE(mismatch.first == a.end())
          << "first differing element "
          << std::distance(a.begin(), mismatch.first) << ", actual "
          << static_cast<int>(*mismatch.first) << ", expected "
          << static_cast<int>(*mismatch.second);
    };
    compare(std::get<0>(actual), std::get<0>(expected), "resolved graphics");
    compare(std::get<1>(actual), std::get<1>(expected), "map bitmap");
    compare(std::get<2>(actual), std::get<2>(expected), "Tile16 atlas");
    compare(std::get<3>(actual), std::get<3>(expected), "palette");
  };
  const auto original_overworld = capture_overworld();
  ASSERT_FALSE(std::get<1>(original_overworld).empty());
  ASSERT_FALSE(std::get<2>(original_overworld).empty());
  const auto original_groups = data->room_blockset_ids;
  const auto original_main = data->main_blockset_ids;
  const auto original_sprites = data->spriteset_ids;
  const auto original_pixels = room.get_gfx_buffer();
  const auto original_sheet = room.blocks()[kSlot];
  int replacement = 1;
  while (replacement < 113 &&
         std::equal(data->sheet_store.Sheet(replacement).begin(),
                    data->sheet_store.Sheet(replacement).end(),
                    data->sheet_store.Sheet(original_sheet).begin()))
    ++replacement;
  ASSERT_LT(replacement, 113);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(host_type));
  Editor* host = manager_->GetCurrentEditorSet()->GetEditor(host_type);
  GfxGroupEditor* group_panel = nullptr;
  if (host_type == EditorType::kGraphics) {
    group_panel = &AuthoringSaveWorkflowTestPeer::MainGroups(
        *static_cast<GraphicsEditor*>(host));
  } else if (host_type == EditorType::kOverworld) {
    group_panel = &AuthoringSaveWorkflowTestPeer::MainGroups(*overworld);
  }
  if (group_panel) {
    group_panel->SetSelectedRoomset(group);
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(1100, 1400), ImGuiCond_Always);
    ImGui::Begin("Roomset shared usage acceptance");
    ImGui::LogToBuffer(2);
    group_panel->DrawRoomsetViewer();
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
    EXPECT_NE(text.find(absl::StrFormat(
                  "Shared by %zu rooms and %zu map screens",
                  shared_usage->rooms.size(), shared_usage->ow_areas.size())),
              std::string::npos);
  }
  const auto edit = [&](int slot, int sheet) {
    return group_panel
               ? group_panel->EditRoomsetGraphicsSheet(group, slot - 3, sheet)
               : dungeon->EditRoomGraphicsSheet(kRoom, slot, sheet);
  };
  ASSERT_OK(edit(kSlot, replacement));
  room.PrepareForRender();
  EXPECT_EQ(room.blocks()[kSlot], replacement);
  EXPECT_NE(room.get_gfx_buffer(), original_pixels);
  const auto edited_pixels = room.get_gfx_buffer();
  const auto edited_groups = data->room_blockset_ids;
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*overworld));
  const auto edited_overworld = capture_overworld();
  EXPECT_EQ(overworld->current_map_id(), 0);
  if (custom_sheets) {
    EXPECT_EQ(edited_overworld, original_overworld);
  } else {
    EXPECT_NE(std::get<0>(edited_overworld), std::get<0>(original_overworld));
    EXPECT_NE(std::get<1>(edited_overworld), std::get<1>(original_overworld));
    EXPECT_NE(std::get<2>(edited_overworld), std::get<2>(original_overworld));
    EXPECT_EQ(overworld->overworld().overworld_map(0)->static_graphics(kSlot),
              replacement);
  }
  EXPECT_EQ(std::get<3>(edited_overworld), std::get<3>(original_overworld));
  const auto context = zelda3::DescribeOverworldGraphicsContext(
      *overworld->overworld().overworld_map(0));
  EXPECT_TRUE(context.loader_agrees);
  EXPECT_EQ(context.slots[kSlot].sheet_id,
            overworld->overworld().overworld_map(0)->static_graphics(kSlot));
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  if (group_panel)
    group_panel->SetSelectedRoomset(other_group);
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, 5);
  ASSERT_OK(host->Undo());
  room.PrepareForRender();
  EXPECT_EQ(dungeon->current_room_id(), 5);
  EXPECT_EQ(data->room_blockset_ids, original_groups);
  EXPECT_EQ(room.get_gfx_buffer(), original_pixels);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*overworld));
  expect_overworld(original_overworld, "Undo");
  ASSERT_OK(host->Redo());
  room.PrepareForRender();
  EXPECT_EQ(room.get_gfx_buffer(), edited_pixels);
  EXPECT_EQ(data->room_blockset_ids, edited_groups);
  // Selection is also a refresh boundary: do not require a canvas draw first.
  overworld->SelectMapForEditing(0, false);
  expect_overworld(edited_overworld, "Redo and select");
  // No-op and invalid edits do not add undo steps or alter neighboring groups.
  ASSERT_OK(edit(kSlot, replacement));
  EXPECT_FALSE(edit(7, replacement).ok());
  EXPECT_FALSE(edit(kSlot, 113).ok());
  EXPECT_EQ(data->main_blockset_ids, original_main);
  EXPECT_EQ(data->spriteset_ids, original_sprites);
  // Zero is an inheritance instruction, not a request for physical sheet zero.
  ASSERT_OK(edit(kSlot, 0));
  room.PrepareForRender();
  EXPECT_EQ(room.blocks()[kSlot],
            original_main[room.resolved_main_blockset()][kSlot]);
  ASSERT_OK(host->Undo());
  // A newer assignment outside this undo stack must survive a failed Undo.
  const uint8_t external = replacement == 2 ? 3 : 2;
  data->room_blockset_ids[group][0] = external;
  EXPECT_TRUE(absl::IsFailedPrecondition(host->Undo()));
  EXPECT_EQ(data->room_blockset_ids[group][0], external);
  data->room_blockset_ids[group][0] = replacement;
  ASSERT_OK(host->Undo());
  EXPECT_EQ(data->room_blockset_ids, original_groups);
  if (host_type != EditorType::kOverworld)
    EXPECT_FALSE(
        host->CanUndo());  // Overworld retains its earlier selector edits.
  ASSERT_OK(host->Redo());
  room.PrepareForRender();
  EXPECT_EQ(room.get_gfx_buffer(), edited_pixels);
  const auto destination = fixture.root / "room-sheets.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ExpectProtectedRegionsMatch(
      ReadFile(fixture.rom), ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  ASSERT_NO_FATAL_FAILURE(OpenSavedCopyForInspection(fixture, destination));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
  auto& reopened = dungeon->rooms()[kRoom];
  reopened.PrepareForRender();
  EXPECT_EQ(reopened.game_data()->room_blockset_ids, edited_groups);
  EXPECT_EQ(reopened.blocks()[kSlot], replacement);
  EXPECT_EQ(reopened.get_gfx_buffer(), edited_pixels);
  EXPECT_EQ(reopened.game_data()->main_blockset_ids, original_main);
  EXPECT_EQ(reopened.game_data()->spriteset_ids, original_sprites);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  overworld = manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
      EditorType::kOverworld);
  overworld->SelectMapForEditing(0, false);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*overworld));
  expect_overworld(edited_overworld, "Fresh reopen");
  const auto reopened_usage = dungeon->GetRoomGraphicsUsage(group);
  ASSERT_OK(reopened_usage.status());
  EXPECT_EQ(reopened_usage->rooms, shared_usage->rooms);
  EXPECT_EQ(reopened_usage->ow_areas, shared_usage->ow_areas);
  EXPECT_EQ(reopened_usage->overridden_ow_areas,
            shared_usage->overridden_ow_areas);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest, MainAssignmentGraphicsHostSaveAsReopen) {
  QualifyMainGraphicsAssignment(/*custom_sheets=*/true);
}

TEST_F(AuthoringSaveWorkflowTest, MainAssignmentOverworldHostSaveAsReopen) {
  QualifyMainGraphicsAssignment(/*custom_sheets=*/false);
}

void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    QualifyMainGraphicsAssignment(bool custom_sheets) {
  auto fixture = CopyProject("yaze-main-sheet-assignment");
  if (!custom_sheets) {
    // Deliberate disposable legacy-table variant. Actual Oracle uses custom8.
    std::fstream rom(fixture.rom,
                     std::ios::binary | std::ios::in | std::ios::out);
    rom.seekp(zelda3::OverworldCustomTileGFXGroupEnabled);
    rom.put(0);
    rom.close();
    fixture.source_hash = util::ComputeFileSha1Hex(fixture.rom.string());
  }
  const auto assets = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/Objects/Data";
  for (const auto& entry : std::filesystem::directory_iterator(assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin")
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
  }
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().kSaveGfxGroups);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* set = manager_->GetCurrentEditorSet();
  auto* ow = set->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
  auto* dungeon = set->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  auto* graphics = set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ow->SelectMapForEditing(0, false);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
  const int group = ow->overworld().overworld_map(0)->main_gfx_id();
  constexpr int kRoom = 0x89;
  constexpr int kOtherRoom = 5;
  constexpr int kUnaffected = 6;
  for (const int id : {kRoom, kOtherRoom, kUnaffected})
    ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, id));
  auto& room = dungeon->rooms()[kRoom];
  auto& other = dungeon->rooms()[kOtherRoom];
  auto& unaffected = dungeon->rooms()[kUnaffected];
  // Explicit preview entrance groups exercise the same session main group in
  // dungeon and OW. These are preview settings, not authored entrance edits.
  room.PrepareForRender(group);
  other.PrepareForRender(group);
  unaffected.PrepareForRender((group + 1) % 37);
  const auto unaffected_pixels = unaffected.get_gfx_buffer();
  const auto original_pixels = room.get_gfx_buffer();
  const auto other_pixels = other.get_gfx_buffer();
  auto* data = room.game_data();
  const auto original_main = data->main_blockset_ids;
  const auto original_roomsets = data->room_blockset_ids;
  const auto original_spritesets = data->spriteset_ids;
  auto capture_ow = [&] {
    const auto* map = ow->overworld().overworld_map(0);
    std::vector<uint16_t> palette;
    for (const auto& color : map->current_palette())
      palette.push_back(color.snes());
    return std::make_tuple(map->current_graphics(), ow->map_bitmap(0).vector(),
                           ow->tile16_blockset().atlas.vector(), palette);
  };
  const auto before_ow = capture_ow();
  const int original = original_main[group][0];
  int replacement = 0;
  while (replacement < 113 &&
         std::equal(data->sheet_store.Sheet(replacement).begin(),
                    data->sheet_store.Sheet(replacement).end(),
                    data->sheet_store.Sheet(original).begin()))
    ++replacement;
  ASSERT_LT(replacement, 113);
  auto& panel = custom_sheets
                    ? AuthoringSaveWorkflowTestPeer::MainGroups(*graphics)
                    : AuthoringSaveWorkflowTestPeer::MainGroups(*ow);
  Editor* host =
      custom_sheets ? static_cast<Editor*>(graphics) : static_cast<Editor*>(ow);
  const auto host_type =
      custom_sheets ? EditorType::kGraphics : EditorType::kOverworld;
  panel.SetSelectedBlockset(group);
  const auto usage_text = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(900, 1400), ImGuiCond_Always);
    ImGui::Begin("Main group usage acceptance");
    ImGui::LogToBuffer(2);
    panel.DrawBlocksetViewer();
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
    return text;
  };
  // The production EditorSet callback reads unsaved explicit preview choices.
  EXPECT_NE(usage_text().find("Explicit room previews (2)"), std::string::npos);
  other.SetRenderEntranceBlockset((group + 1) % 37);
  EXPECT_NE(usage_text().find("Explicit room previews (1)"), std::string::npos);
  other.SetRenderEntranceBlockset(group);
  ASSERT_OK(panel.EditMainGraphicsSheet(group, 0, replacement));
  room.PrepareForRender();
  other.PrepareForRender();
  unaffected.PrepareForRender();
  EXPECT_NE(room.get_gfx_buffer(), original_pixels);
  EXPECT_NE(other.get_gfx_buffer(), other_pixels);
  EXPECT_EQ(unaffected.get_gfx_buffer(), unaffected_pixels);
  const auto edited_pixels = room.get_gfx_buffer();
  const auto edited_groups = data->main_blockset_ids;
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
  const auto edited_ow = capture_ow();
  if (custom_sheets) {
    EXPECT_EQ(edited_ow, before_ow);
  } else {
    EXPECT_NE(std::get<0>(edited_ow), std::get<0>(before_ow));
    EXPECT_NE(std::get<1>(edited_ow), std::get<1>(before_ow));
    EXPECT_NE(std::get<2>(edited_ow), std::get<2>(before_ow));
  }
  EXPECT_EQ(std::get<3>(edited_ow), std::get<3>(before_ow));
  panel.SetSelectedBlockset((group + 1) % 37);
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kUnaffected);
  ASSERT_OK(host->Undo());
  room.PrepareForRender();
  other.PrepareForRender();
  EXPECT_EQ(room.get_gfx_buffer(), original_pixels);
  EXPECT_EQ(other.get_gfx_buffer(), other_pixels);
  EXPECT_EQ(dungeon->current_room_id(), kUnaffected);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
  EXPECT_EQ(capture_ow(), before_ow);
  ASSERT_OK(host->Redo());
  room.PrepareForRender();
  EXPECT_EQ(room.get_gfx_buffer(), edited_pixels);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
  EXPECT_EQ(capture_ow(), edited_ow);
  EXPECT_EQ(data->room_blockset_ids, original_roomsets);
  EXPECT_EQ(data->spriteset_ids, original_spritesets);
  const auto destination = fixture.root / "main-sheets.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ExpectProtectedRegionsMatch(
      ReadFile(fixture.rom), ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  // Save As leaves this session on the copy without rebinding the source
  // project. Revert reloads that backing file at the same session addresses.
  const auto session_id = manager_->GetCurrentSessionId();
  auto* editor_set = manager_->GetCurrentEditorSet();
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), destination.string());
  ASSERT_OK(manager_->RevertRomToSaved());
  EXPECT_EQ(manager_->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager_->GetCurrentEditorSet(), editor_set);
  EXPECT_EQ(manager_->GetCurrentEditorSet()->GetEditor(host_type), host);
  EXPECT_EQ(manager_->GetCurrentGameData(), data);
  // Old undo must not apply even when the freshly loaded table still has the
  // edited byte. A separate descriptor below proves a fresh-editor reopen.
  const auto stale_undo = host->Undo();
  ASSERT_TRUE(absl::IsFailedPrecondition(stale_undo));
  EXPECT_EQ(stale_undo.message(),
            "Graphics assignment belongs to another session");
  EXPECT_EQ(data->main_blockset_ids, edited_groups);
  ASSERT_NO_FATAL_FAILURE(OpenSavedCopyForInspection(fixture, destination));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  set = manager_->GetCurrentEditorSet();
  dungeon = set->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
  auto& reopened = dungeon->rooms()[kRoom];
  reopened.PrepareForRender(group);
  EXPECT_EQ(reopened.game_data()->main_blockset_ids, edited_groups);
  EXPECT_EQ(reopened.get_gfx_buffer(), edited_pixels);
  EXPECT_EQ(reopened.game_data()->room_blockset_ids, original_roomsets);
  EXPECT_EQ(reopened.game_data()->spriteset_ids, original_spritesets);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  ow = set->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
  ow->SelectMapForEditing(0, false);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::DrawOverworld(*ow));
  EXPECT_EQ(capture_ow(), edited_ow);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       GraphicsBrowserToggleRestoresDockAndPreservesPendingPixels) {
  const auto fixture = CopyProject("yaze-graphics-browser");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(graphics, nullptr);
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  auto& windows = manager_->window_manager();
  constexpr const char* kBrowser = "graphics.sheet_browser_v2";
  ASSERT_TRUE(windows.OpenWindow(kBrowser));
  windows.SetWindowPinned(kBrowser, true);
  state.SetZoom(5);
  const auto original = state.game_data->sheet_store.Sheet(0);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, 0, 0,
                                                    (original[0] + 1) % 8);
  const auto authored = state.game_data->sheet_store.Sheet(0);
  const auto revision = state.game_data->sheet_store.Revision(0);
  const auto rom = manager_->GetCurrentRom()->vector();
  state.selection.is_active = true;
  state.selection.x = state.selection.y = 8;
  state.selection.width = state.selection.height = 8;

  auto& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  bool create_dock = true;
  ImGuiID browser_dock = 0;
  const auto frame = [&] {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1200, 700), ImGuiCond_Always);
    ImGui::Begin(
        "GraphicsDockHost", nullptr,
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    const auto dock = ImGui::GetID("GraphicsDock");
    if (create_dock) {
      ImGui::DockBuilderRemoveNode(dock);
      ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
      ImGui::DockBuilderSetNodeSize(dock, ImGui::GetContentRegionAvail());
      ImGuiID center = dock;
      browser_dock = ImGui::DockBuilderSplitNode(dock, ImGuiDir_Left, 0.27f,
                                                 nullptr, &center);
      ImGui::DockBuilderDockWindow("Browser", browser_dock);
      ImGui::DockBuilderDockWindow("Pixels", center);
      ImGui::DockBuilderFinish(dock);
      create_dock = false;
    }
    ImGui::DockSpace(dock);
    ImGui::End();
    if (windows.IsWindowOpen(kBrowser)) {
      ImGui::Begin("Browser");
      ImGui::TextUnformatted("Existing sheet browser dock");
      ImGui::End();
    }
    ImGui::Begin("Pixels");
    AuthoringSaveWorkflowTestPeer::DrawGraphics(*graphics);
    ImGui::End();
    ImGui::Render();
  };
  const auto settle = [&] {
    for (int i = 0; i < 5; ++i)
      frame();
  };
  const auto toggle = [&] {
    std::optional<gui::WidgetIdRegistry::WidgetInfo> button;
    for (const auto& [path, item] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (item.label ==
          gui::WidgetIdRegistry::NormalizeLabel("Toggle Sheet Browser"))
        button = item;
    }
    ASSERT_TRUE(button);
    io.AddMousePosEvent((button->bounds.min_x + button->bounds.max_x) / 2,
                        (button->bounds.min_y + button->bounds.max_y) / 2);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    settle();
  };
  settle();
  auto* canvas = ImGui::FindWindowByName("Pixels");
  ASSERT_NE(canvas, nullptr);
  const float original_width = canvas->Size.x;
  toggle();
  EXPECT_FALSE(windows.IsWindowOpen(kBrowser));
  EXPECT_GT(canvas->Size.x, original_width + 250);
  EXPECT_TRUE(windows.IsWindowPinned(kBrowser));
  toggle();
  EXPECT_TRUE(windows.IsWindowOpen(kBrowser));
  EXPECT_NEAR(canvas->Size.x, original_width, 1);
  EXPECT_EQ(ImGui::FindWindowByName("Browser")->DockId, browser_dock);
  // A menu/close action and the toolbar use the same visibility owner.
  ASSERT_TRUE(windows.CloseWindow(kBrowser));
  settle();
  toggle();
  EXPECT_TRUE(windows.IsWindowOpen(kBrowser));
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0), authored);
  EXPECT_EQ(state.game_data->sheet_store.Revision(0), revision);
  EXPECT_TRUE(state.HasUnsavedChanges());
  EXPECT_TRUE(state.selection.is_active);
  EXPECT_EQ(state.selection.x, 8);
  EXPECT_FLOAT_EQ(state.zoom_level, 5);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom);
  ASSERT_OK(graphics->Undo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0), original);
  ASSERT_OK(graphics->Redo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0), authored);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       DungeonObjectGraphicsKeepsContextThroughPixelsUndoAndReturn) {
  auto fixture = CopyProject("yaze-graphics-source");
  const auto assets = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/Objects/Data";
  ASSERT_TRUE(std::filesystem::is_directory(assets));
  for (const auto& entry : std::filesystem::directory_iterator(assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin") {
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
    }
  }
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* editors = manager_->GetCurrentEditorSet();
  auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  auto* graphics = editors->GetGraphicsEditor();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_NE(graphics, nullptr);
  manager_->window_manager().CloseWindow("graphics.prototype_viewer");
  manager_->window_manager().CloseWindow("graphics.polyhedral");
  manager_->window_manager().CloseWindow("graphics.usage_preview");
  constexpr int kRoom = 5;
  auto& room = dungeon->rooms()[kRoom];
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, kRoom);
  AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  room.PrepareForRender();
  ASSERT_FALSE(room.GetTileObjects().empty());
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  size_t chosen = 0;
  for (; chosen < room.GetTileObjects().size(); ++chosen) {
    AuthoringSaveWorkflowTestPeer::OpenObjectGraphics(
        *dungeon, kRoom, room.GetTileObjects()[chosen]);
    if (state.source_context)
      break;
  }
  ASSERT_LT(chosen, room.GetTileObjects().size());
  ASSERT_TRUE(state.SourceTarget());
  EXPECT_TRUE(manager_->window_manager().IsWindowOpen("graphics.pixel_editor"));
  EXPECT_FALSE(
      manager_->window_manager().IsWindowOpen("graphics.usage_preview"));
  // A deliberate comparison window remains open on subsequent source entry.
  manager_->window_manager().OpenWindow("graphics.usage_preview");
  ASSERT_OK(graphics->OpenInContext(*state.source_context));
  EXPECT_TRUE(
      manager_->window_manager().IsWindowOpen("graphics.usage_preview"));
  EXPECT_FALSE(
      manager_->window_manager().IsWindowOpen("graphics.prototype_viewer"));
  EXPECT_FALSE(manager_->window_manager().IsWindowOpen("graphics.polyhedral"));
  const auto inspector = graphics->BuildContextSnapshot();
  EXPECT_EQ(inspector.category, "Graphics");
  EXPECT_TRUE(std::any_of(inspector.metadata.begin(), inspector.metadata.end(),
                          [](const auto& value) {
                            return value.id == "gfx.raw_palette" &&
                                   !value.value.empty();
                          }));
  const auto context = *state.source_context;
  EXPECT_EQ(context.resolved.id, kRoom);
  EXPECT_EQ(context.resolved.slots.size(), 16u);
  EXPECT_EQ(context.owner, state.game_data);
  const auto target = *state.SourceTarget();
  ASSERT_FALSE(context.drawing_description.empty());
  ASSERT_NE(target.source_orientation_mask, 0);
  ASSERT_EQ(target.palette.size(), 8u);
  auto& arena_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(target.sheet_id);
  const auto original_palette = arena_sheet.palette();
  const auto original_pixels = arena_sheet.vector();
  const auto before = context.render_preview();
  ASSERT_OK(before.status());
  ASSERT_FALSE(before->empty());

  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  auto frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(800, 600), ImGuiCond_Always);
    ImGui::Begin("ContextGraphics", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToBuffer(2);
    AuthoringSaveWorkflowTestPeer::DrawGraphics(*graphics);
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    EXPECT_NE(text.find("Source preview"), std::string::npos);
    EXPECT_NE(text.find("Return to source"), std::string::npos);
    // Detailed pattern metadata is available through Source details; it no
    // longer consumes permanent canvas height.
    EXPECT_EQ(text.find("Drawing: " + context.drawing_description),
              std::string::npos);
    ImGui::End();
    ImGui::Begin("ContextUsage", nullptr, ImGuiWindowFlags_NoSavedSettings);
    AuthoringSaveWorkflowTestPeer::DrawUsage(*graphics);
    ImGui::End();
    ImGui::Render();
  };
  frame();
  frame();
  ASSERT_EQ(state.current_sheet_id, target.sheet_id);
  const auto& displayed =
      AuthoringSaveWorkflowTestPeer::GraphicsDisplay(*graphics);
  EXPECT_EQ(displayed.vector(), original_pixels);
  for (size_t i = 0; i < 8; ++i) {
    EXPECT_EQ(displayed.palette()[i].snes(), target.palette[i].snes());
  }
  ASSERT_EQ(arena_sheet.palette().size(), original_palette.size());
  for (size_t i = 0; i < original_palette.size(); ++i) {
    EXPECT_EQ(arena_sheet.palette()[i].snes(), original_palette[i].snes());
  }

  // Recolor the room's full dungeon bank in one batch so whichever standard
  // wall tile this fixture selects must refresh from that bank. This changes
  // only temporary in-memory palette words, then discards them before the
  // existing pixel Save As/reopen proof.
  auto& palette_manager = gfx::PaletteManager::Get();
  const int palette_id = room.ResolveDungeonPaletteId();
  const auto original_bank =
      state.game_data->palette_groups.dungeon_main.palette(palette_id);
  palette_manager.BeginBatch();
  for (size_t i = 0; i < original_bank.size(); ++i) {
    ASSERT_OK(palette_manager.SetColor(
        "dungeon_main", palette_id, i,
        gfx::SnesColor(original_bank[i].snes() ^ 0x7FFF)));
  }
  palette_manager.EndBatch();
  ASSERT_OK(graphics->Update());
  ASSERT_TRUE(state.source_context->palette_error.empty())
      << state.source_context->palette_error;
  bool recolored_target = false;
  for (size_t i = 0; i < context.targets.size(); ++i) {
    for (size_t c = 1; c < 8; ++c) {
      recolored_target |= context.targets[i].palette[c].snes() !=
                          state.source_context->targets[i].palette[c].snes();
    }
  }
  EXPECT_TRUE(recolored_target);
  EXPECT_EQ(arena_sheet.vector(), original_pixels);
  palette_manager.DiscardAllChanges();
  ASSERT_OK(graphics->Update());
  for (size_t i = 0; i < context.targets.size(); ++i) {
    for (size_t c = 0; c < 8; ++c) {
      EXPECT_EQ(context.targets[i].palette[c].snes(),
                state.source_context->targets[i].palette[c].snes());
    }
  }

  // A stroke on a used tile, through the production pixel/undo path.
  const int x = (target.tile_index % 16) * 8;
  const int y = (target.tile_index / 16) * 8;
  const uint8_t color = (original_pixels[y * 128 + x] + 1) % 8;
  const auto original_graphics = room.get_gfx_buffer();
  const auto revision = state.game_data->sheet_store.Revision(target.sheet_id);
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, x, y, color,
                                                    /*finish=*/false);
  auto edited = context.render_preview();
  ASSERT_OK(edited.status());
  EXPECT_EQ(state.game_data->sheet_store.Revision(target.sheet_id), revision);
  EXPECT_NE(room.get_gfx_buffer(), original_graphics);
  AuthoringSaveWorkflowTestPeer::EndGraphicsStroke(*graphics);
  // Some object tiles are covered by later room objects, so compare the loaded
  // source buffer as well as the full preview's successful rendering.
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id)[y * 128 + x],
            color);
  const auto changed_graphics = room.get_gfx_buffer();
  ASSERT_OK(graphics->Undo());
  auto undone = context.render_preview();
  ASSERT_OK(undone.status());
  EXPECT_EQ(undone->pixels, before->pixels);
  EXPECT_EQ(undone->ToRgba(), before->ToRgba());
  EXPECT_EQ(arena_sheet.vector(), original_pixels);
  ASSERT_OK(graphics->Redo());
  auto redone = context.render_preview();
  ASSERT_OK(redone.status());
  EXPECT_EQ(redone->pixels, edited->pixels);
  EXPECT_EQ(room.get_gfx_buffer(), changed_graphics);
  ASSERT_OK(graphics->Undo());

  // A real unsaved source-room edit must appear, rather than a ROM reload.
  auto metadata = room.CaptureMetadataSnapshot();
  const auto old_palette = room.palette();
  room.SetPalette(static_cast<uint8_t>(old_palette ^ 1));
  auto recolored = context.render_preview();
  ASSERT_OK(recolored.status());
  EXPECT_NE(recolored->ToRgba(), before->ToRgba());
  room.RestoreMetadataSnapshot(metadata);
  ASSERT_OK(context.render_preview().status());

  zelda3::GameData foreign;
  auto wrong_session = context;
  wrong_session.owner = &foreign;
  EXPECT_TRUE(
      absl::IsFailedPrecondition(graphics->OpenInContext(wrong_session)));
  EXPECT_EQ(state.source_context->owner, context.owner);
  state.selection.is_floating = true;
  EXPECT_TRUE(absl::IsFailedPrecondition(graphics->OpenInContext(context)));
  state.selection.Clear();
  context.return_to_source();
  EXPECT_EQ(dungeon->current_room_id(), kRoom);
  ASSERT_OK(graphics->Redo());
  const auto destination = fixture.root / "graphics-edited.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_FALSE(graphics->HasPendingGraphicsChanges());
  ExpectProtectedRegionsMatch(
      ReadFile(fixture.rom), ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  ASSERT_OK(reopened->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* reopened_graphics =
      reopened->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& reopened_state =
      AuthoringSaveWorkflowTestPeer::GraphicsState(*reopened_graphics);
  EXPECT_EQ(
      reopened_state.game_data->sheet_store.Sheet(target.sheet_id)[y * 128 + x],
      color);
  EXPECT_FALSE(reopened_state.source_context);
  reopened.reset();
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  graphics->SetGameData(&foreign);
  EXPECT_FALSE(state.source_context);
  graphics->SetGameData(const_cast<zelda3::GameData*>(context.owner));
}

}  // namespace yaze::editor
