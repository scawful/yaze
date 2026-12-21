#include "unit/editor/authoring_save_workflow_test_support.h"

namespace yaze::editor {

using namespace authoring_save_workflow_test_support;

TEST_F(AuthoringSaveWorkflowTest, DoorAdmissionUndoSaveAsReopens) {
  const auto fixture = CopyProject("yaze-door-admission");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto* rom = manager_->GetCurrentRom();
  const auto before = rom->vector();
  dungeon->rooms()[kDungeonRoom] = zelda3::LoadRoomFromRom(rom, kDungeonRoom);
  auto& room = dungeon->rooms()[kDungeonRoom];
  ASSERT_FALSE(room.GetDoors().empty());
  const auto original = room.EncodeObjects();
  const auto door = room.GetDoors().front();
  const auto type = door.type == zelda3::DoorType::NormalDoor
                        ? zelda3::DoorType::SmallKeyDoor
                        : zelda3::DoorType::NormalDoor;
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kDungeonRoom);
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kDungeonRoom);
  auto& handler =
      viewer->object_interaction().entity_coordinator().door_handler();
  ASSERT_TRUE(handler.MutateDoorType(0, type)) << handler.mutation_status();
  const auto expected = room.EncodeObjects();
  ASSERT_NE(expected, original);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.EncodeObjects(), original);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.EncodeObjects(), expected);
  const auto output = fixture.root / "door-admission.sfc";
  ASSERT_OK(manager_->SaveRomAs(output.string()));
  ExpectProtectedRegionsMatch(
      before, ReadFile(output),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(output.string()));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto reopened =
      zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kDungeonRoom);
  EXPECT_EQ(reopened.EncodeObjects(), expected);
  ASSERT_FALSE(reopened.GetDoors().empty());
  EXPECT_EQ(reopened.GetDoors().front().type, type);
  EXPECT_EQ(reopened.GetDoors().front().position, door.position);
  EXPECT_EQ(reopened.GetDoors().front().direction, door.direction);
}

TEST_F(AuthoringSaveWorkflowTest, ObjectAndSpriteAdmissionUndoSaveAsReopens) {
  const auto fixture = CopyProject("yaze-stream-admission");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto* rom = manager_->GetCurrentRom();
  const auto before = rom->vector();
  dungeon->rooms()[kDungeonRoom] = zelda3::LoadRoomFromRom(rom, kDungeonRoom);
  auto& room = dungeon->rooms()[kDungeonRoom];
  room.EnsureSpritesLoaded();
  const auto initial_objects = room.GetTileObjects().size();
  const auto initial_sprites = room.GetSprites().size();
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kDungeonRoom);
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kDungeonRoom);
  auto& coordinator = viewer->object_interaction().entity_coordinator();
  zelda3::RoomObject object(0x01, 20, 20, 0, 0);
  ASSERT_TRUE(
      coordinator.tile_handler().PlaceObjectAt(kDungeonRoom, object, 20, 20));
  auto& handler = coordinator.sprite_handler();
  handler.SetSpriteId(9);
  handler.BeginPlacement();
  handler.HandleClick(384, 384);
  handler.CancelPlacement();
  ASSERT_OK(handler.mutation_status());
  ASSERT_EQ(room.GetSprites().size(), initial_sprites + 1);
  ASSERT_OK(dungeon->Undo());
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects().size(), initial_objects);
  EXPECT_EQ(room.GetSprites().size(), initial_sprites);
  ASSERT_OK(dungeon->Redo());
  ASSERT_OK(dungeon->Redo());
  ASSERT_TRUE(handler.UpdateSprite(initial_sprites, 9, 24, 24, 0, 1, 1));
  ASSERT_OK(handler.mutation_status());
  const auto objects = room.EncodeObjects();
  const auto sprites = room.EncodeSprites();
  const auto output = fixture.root / "stream-admission.sfc";
  ASSERT_OK(manager_->SaveRomAs(output.string()));
  ExpectProtectedRegionsMatch(
      before, ReadFile(output),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(output.string()));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto reopened =
      zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kDungeonRoom);
  reopened.EnsureSpritesLoaded();
  EXPECT_EQ(reopened.EncodeObjects(), objects);
  EXPECT_EQ(reopened.EncodeSprites(), sprites);
  ASSERT_EQ(reopened.GetSprites().size(), initial_sprites + 1);
  EXPECT_EQ(reopened.GetSprites().back().key_drop(), 1);
  EXPECT_EQ(reopened.GetSprites().back().layer(), 1);
}

TEST_F(AuthoringSaveWorkflowTest,
       SpecialObjectCapacityRecoveryUndoSaveAsReopens) {
  const auto fixture = CopyProject("yaze-special-capacity");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto* rom = manager_->GetCurrentRom();
  const auto original_bytes = rom->vector();
  const auto original_length = rom->ReadWord(zelda3::kBlocksLength);
  ASSERT_OK(original_length.status());
  ASSERT_EQ(*original_length, 99 * 4);
  const auto first_page = rom->ReadLong(zelda3::kBlocksPointer1);
  ASSERT_OK(first_page.status());
  const auto source_id = rom->ReadWord(SnesToPc(*first_page));
  ASSERT_OK(source_id.status());
  ASSERT_NE(*source_id, kDungeonRoom);
  dungeon->rooms()[kDungeonRoom] = zelda3::LoadRoomFromRom(rom, kDungeonRoom);
  dungeon->rooms()[*source_id] = zelda3::LoadRoomFromRom(rom, *source_id);
  auto& target = dungeon->rooms()[kDungeonRoom];
  auto& source = dungeon->rooms()[*source_id];
  const auto target_count = target.GetTileObjects().size();
  const auto source_count = source.GetTileObjects().size();
  auto get_handler = [&](int id) -> TileObjectHandler& {
    auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, id);
    viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), id);
    return viewer->object_interaction().entity_coordinator().tile_handler();
  };
  zelda3::RoomObject block(0x0E00, 20, 20, 0, 1);
  block.set_options(zelda3::ObjectOption::Block);
  block.set_block_behavior_layer(1);
  block.set_block_load_order(zelda3::RoomObject::kBlockLoadOrderNew);
  EXPECT_FALSE(
      get_handler(kDungeonRoom).PlaceObjectAt(kDungeonRoom, block, 20, 20));
  EXPECT_FALSE(dungeon->CanUndo());
  EXPECT_EQ(target.GetTileObjects().size(), target_count);
  EXPECT_EQ(rom->vector(), original_bytes);

  const auto old_block =
      std::find_if(source.GetTileObjects().begin(),
                   source.GetTileObjects().end(), [](const auto& object) {
                     return (object.options() & zelda3::ObjectOption::Block) !=
                            zelda3::ObjectOption::Nothing;
                   });
  ASSERT_NE(old_block, source.GetTileObjects().end());
  const size_t old_index = old_block - source.GetTileObjects().begin();
  ASSERT_TRUE(get_handler(*source_id).DeleteObjects(*source_id, {old_index}));
  ASSERT_TRUE(
      get_handler(kDungeonRoom).PlaceObjectAt(kDungeonRoom, block, 20, 20));
  ASSERT_OK(dungeon->Undo());
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(source.GetTileObjects().size(), source_count);
  EXPECT_EQ(target.GetTileObjects().size(), target_count);
  ASSERT_OK(dungeon->Redo());
  ASSERT_OK(dungeon->Redo());
  zelda3::RoomObject torch(0x150, 24, 20, 0, 1);
  torch.set_options(zelda3::ObjectOption::Torch);
  torch.set_torch_reserved_bit(1);
  torch.lit_ = true;
  ASSERT_TRUE(
      get_handler(kDungeonRoom).PlaceObjectAt(kDungeonRoom, torch, 24, 20));
  ASSERT_OK(dungeon->Undo());
  ASSERT_OK(dungeon->Redo());
  const auto protected_regions =
      manager_->GetCurrentProject()->hack_manifest.protected_regions();
  const auto output = fixture.root / "special-capacity.sfc";
  ASSERT_OK(manager_->SaveRomAs(output.string()));
  ExpectProtectedRegionsMatch(original_bytes, ReadFile(output),
                              protected_regions);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(output.string()));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* reopened_rom = manager_->GetCurrentRom();
  const auto reopened_length = reopened_rom->ReadWord(zelda3::kBlocksLength);
  ASSERT_OK(reopened_length.status());
  EXPECT_EQ(*reopened_length, *original_length);
  auto reopened_target = zelda3::LoadRoomFromRom(reopened_rom, kDungeonRoom);
  auto reopened_source = zelda3::LoadRoomFromRom(reopened_rom, *source_id);
  EXPECT_EQ(reopened_source.GetTileObjects().size(), source_count - 1);
  EXPECT_EQ(reopened_target.GetTileObjects().size(), target_count + 2);
  EXPECT_EQ(
      std::count_if(reopened_target.GetTileObjects().begin(),
                    reopened_target.GetTileObjects().end(),
                    [](const auto& object) {
                      return (object.options() & zelda3::ObjectOption::Block) !=
                                 zelda3::ObjectOption::Nothing &&
                             object.x() == 20 && object.y() == 20 &&
                             object.GetLayerValue() == 1 &&
                             object.block_behavior_layer() == 1;
                    }),
      1);
  EXPECT_EQ(
      std::count_if(reopened_target.GetTileObjects().begin(),
                    reopened_target.GetTileObjects().end(),
                    [](const auto& object) {
                      return (object.options() & zelda3::ObjectOption::Torch) !=
                                 zelda3::ObjectOption::Nothing &&
                             object.x() == 24 && object.y() == 20 &&
                             object.GetLayerValue() == 1 &&
                             object.torch_reserved_bit() == 1 && object.lit_;
                    }),
      1);
}

TEST_F(AuthoringSaveWorkflowTest,
       ObjectAdmissionPreservesDragHistoryAndSavesLegalEdge) {
  const auto fixture = CopyProject("yaze-object-admission");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  dungeon->rooms()[kDungeonRoom] =
      zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kDungeonRoom);
  auto& room = dungeon->rooms()[kDungeonRoom];
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kDungeonRoom);
  ASSERT_NE(viewer, nullptr);
  auto& interaction = viewer->object_interaction();
  interaction.SetCurrentRoom(&dungeon->rooms(), kDungeonRoom);
  auto& handler = interaction.entity_coordinator().tile_handler();
  const auto original_count = room.GetTileObjects().size();
  const auto original_bytes = manager_->GetCurrentRom()->vector();
  zelda3::RoomObject object(0x10, 0, 0, 0, 0);
  ASSERT_FALSE(dungeon->CanUndo());

  EXPECT_FALSE(handler.PlaceObjectAt(kDungeonRoom, object, 63, 20));
  EXPECT_FALSE(dungeon->CanUndo());
  EXPECT_EQ(room.GetTileObjects().size(), original_count);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), original_bytes);

  ASSERT_TRUE(handler.PlaceObjectAt(kDungeonRoom, object, 61, 20));
  ASSERT_OK(dungeon->Undo());
  EXPECT_FALSE(handler.PlaceObjectAt(kDungeonRoom, object, 63, 20));
  // A refused edit must not clear the preceding placement's redo action.
  ASSERT_OK(dungeon->Redo());
  ASSERT_EQ(room.GetTileObjects().size(), original_count + 1);
  handler.context()->selection->SelectObject(original_count);

  interaction.mode_manager().SetMode(InteractionMode::DraggingObjects);
  handler.InitDrag(ImVec2(80, 80));
  handler.HandleDrag(ImVec2(88, 80), ImVec2(8, 0));
  ASSERT_EQ(room.GetTileObjects()[original_count].x_, 62);
  handler.HandleDrag(ImVec2(96, 80), ImVec2(8, 0));
  EXPECT_FALSE(handler.mutation_status().ok());
  handler.HandleDrag(ImVec2(88, 80), ImVec2(-8, 0));
  EXPECT_EQ(room.GetTileObjects()[original_count].x_, 62);
  interaction.mode_manager().SetMode(InteractionMode::Select);
  handler.HandleRelease();
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects()[original_count].x_, 61);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects().size(), original_count);
  ASSERT_OK(dungeon->Redo());
  ASSERT_OK(dungeon->Redo());
  ASSERT_EQ(room.GetTileObjects()[original_count].x_, 62);

  interaction.mode_manager().SetMode(InteractionMode::DraggingObjects);
  handler.InitDrag(ImVec2(80, 80));
  handler.HandleDrag(ImVec2(88, 80), ImVec2(8, 0));
  interaction.mode_manager().SetMode(InteractionMode::Select);
  handler.HandleRelease();
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects()[original_count].x_, 61);
  ASSERT_OK(dungeon->Redo());

  const auto output = fixture.root / "legal-edge.sfc";
  const auto protected_regions =
      manager_->GetCurrentProject()->hack_manifest.protected_regions();
  ASSERT_OK(manager_->SaveRomAs(output.string()));
  ExpectProtectedRegionsMatch(original_bytes, ReadFile(output),
                              protected_regions);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(output.string()));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto reopened =
      zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kDungeonRoom);
  ASSERT_EQ(reopened.GetTileObjects().size(), original_count + 1);
  EXPECT_EQ(std::count_if(reopened.GetTileObjects().begin(),
                          reopened.GetTileObjects().end(),
                          [](const auto& entry) {
                            return entry.id_ == 0x10 && entry.x_ == 62 &&
                                   entry.y_ == 20 && entry.size_ == 0 &&
                                   entry.GetLayerValue() == 0;
                          }),
            1);
}

TEST_F(AuthoringSaveWorkflowTest,
       SourceWallPatternsPreviewMoveUndoSaveAsReopenPreservesRomPatterns) {
  constexpr int kRoom = 0xE6;
  const auto fixture = CopyProject("yaze-source-wall-patterns");
  const auto source = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/house_walls.asm";
  ASSERT_TRUE(std::filesystem::is_regular_file(source));
  const auto patterns_path = fixture.root / "walls.asm";
  std::filesystem::copy_file(source, patterns_path);
  const auto assets = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/Objects/Data";
  for (const auto& entry : std::filesystem::directory_iterator(assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin") {
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
    }
  }
  {
    std::ofstream project(fixture.project, std::ios::app);
    project << "\n[files]\ndungeon_tile_patterns=walls.asm\n";
  }
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  dungeon->add_room(kRoom);
  auto& room = dungeon->rooms()[kRoom];
  const auto memory_before = manager_->GetCurrentRom()->vector();
  AuthoringSaveWorkflowTestPeer::SynchronizePatternAssets(*dungeon);
  room.PrepareForRender();
  const auto preview = room.object_bg1_buffer().bitmap().vector();
  const auto source_patterns =
      zelda3::CustomObjectManager::Get().GetTilePatterns();
  ASSERT_TRUE(source_patterns.ok()) << source_patterns.status();
  ASSERT_NE(*source_patterns, nullptr);
  EXPECT_EQ((*source_patterns)->words.size(), 96);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory_before);
  EXPECT_EQ(ReadFile(patterns_path), ReadFile(source));

  zelda3::RoomObject corner(0x100, 0, 0, 0, 0);
  corner.SetRom(manager_->GetCurrentRom());
  const auto graphics_context =
      MakeDungeonGraphicsEditContext(room, corner, room.game_data());
  ASSERT_TRUE(graphics_context.ok()) << graphics_context.status();
  ASSERT_FALSE(graphics_context->targets.empty());
  // Source corner starts with $C89E: slot 2, tile $1E, palette row 2.
  EXPECT_EQ(graphics_context->targets.front().sheet_id, room.blocks()[2]);
  EXPECT_EQ(graphics_context->targets.front().tile_index, 0x1E);

  // A raw ROM view has the original patterns. Changing the preview does not
  // change the object's cached source payload or the ROM's dirty bytes.
  zelda3::CustomObjectManager::Get().SetTilePatternsSource("");
  AuthoringSaveWorkflowTestPeer::SynchronizePatternAssets(*dungeon);
  room.PrepareForRender();
  EXPECT_NE(room.object_bg1_buffer().bitmap().vector(), preview);
  zelda3::CustomObjectManager::Get().SetTilePatternsSource(
      patterns_path.string());
  AuthoringSaveWorkflowTestPeer::SynchronizePatternAssets(*dungeon);
  room.PrepareForRender();
  EXPECT_EQ(room.object_bg1_buffer().bitmap().vector(), preview);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory_before);

  // Exercise the same tile editor action used by the catalog and canvas.
  // Publish twice in one session to verify its source snapshot is refreshed.
  auto* tiles =
      AuthoringSaveWorkflowTestPeer::OpenObjectTiles(*dungeon, kRoom, 0x100);
  ASSERT_NE(tiles, nullptr);
  AuthoringSaveWorkflowTestPeer::PublishFirstWallTile(*tiles);
  const auto changed_patterns = ReadFile(patterns_path);
  EXPECT_NE(changed_patterns, ReadFile(source));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory_before);
  room.PrepareForRender();
  EXPECT_NE(room.object_bg1_buffer().bitmap().vector(), preview);
  AuthoringSaveWorkflowTestPeer::PublishFirstWallTile(*tiles);
  EXPECT_EQ(ReadFile(patterns_path), ReadFile(source));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory_before);
  AuthoringSaveWorkflowTestPeer::PublishFirstWallTile(*tiles);

  const auto object = room.GetTileObjects().front();
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  ASSERT_NE(viewer, nullptr);
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kRoom);
  viewer->object_interaction().entity_coordinator().tile_handler().MoveObjects(
      kRoom, {0}, 1, 0);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects().front().x_, object.x_);
  ASSERT_OK(dungeon->Redo());
  room.PrepareForRender();
  const auto edited_preview = room.object_bg1_buffer().bitmap().vector();
  const auto destination = fixture.root / "walls-authoring.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  const auto saved = ReadFile(destination);
  const auto original = ReadFile(fixture.rom);
  for (const auto& [pc, word] : (*source_patterns)->words) {
    ASSERT_LT(pc + 1, saved.size());
    EXPECT_EQ(saved[pc], original[pc]) << pc;
    EXPECT_EQ(saved[pc + 1], original[pc + 1]) << pc;
  }
  ExpectProtectedRegionsMatch(
      original, saved,
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  ASSERT_NO_FATAL_FAILURE(OpenSavedCopyForInspection(fixture, destination));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  dungeon->add_room(kRoom);
  auto& reopened = dungeon->rooms()[kRoom];
  reopened.PrepareForRender();
  EXPECT_EQ(reopened.GetTileObjects().front().x_, object.x_ + 1);
  EXPECT_EQ(reopened.object_bg1_buffer().bitmap().vector(), edited_preview);
  EXPECT_EQ(ReadFile(patterns_path), changed_patterns);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest, RoomUsageDefersUnselectedSharedSheetRender) {
  constexpr int kSelected = 0x89;
  constexpr int kOther = 0x4A;
  const auto fixture = CopyProject("yaze_lazy_room_usage");
  const auto assets = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/Objects/Data";
  for (const auto& entry : std::filesystem::directory_iterator(assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin") {
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
    }
  }
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kOther);
  ASSERT_OK(
      AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kSelected));
  // Hold an explicit entrance while checking rendering, independently of the
  // background census that can refine Automatic entrance selection.
  AuthoringSaveWorkflowTestPeer::PreviewDungeonEntrance(
      *dungeon, zelda3::kNumDungeonSpawnPoints);
  graphics->SelectSheet(0);
  auto draw = [&] {
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
    ImGui::Begin("Lazy room usage");
    AuthoringSaveWorkflowTestPeer::DrawRoomUsage(*graphics);
    ImGui::End();
    ImGui::EndFrame();
  };
  draw();
  const auto references =
      AuthoringSaveWorkflowTestPeer::RoomUsageReferences(*graphics);
  ASSERT_FALSE(references.empty());
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kSelected);
  draw();
  const auto selected_blocks =
      AuthoringSaveWorkflowTestPeer::RoomUsageBlocks(*graphics, kSelected);
  auto& other = dungeon->rooms()[kOther];
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  bool visible_edit = false;
  int attempts = 0;
  for (const auto& use : references) {
    const int tile = use.tile_word & 0x3FF;
    if (use.sheet >= 0x73 || (tile >= 0x1B0 && tile < 0x1D0) ||
        std::find(selected_blocks.begin(), selected_blocks.begin() + 8,
                  use.sheet) == selected_blocks.begin() + 8) {
      continue;
    }
    if (++attempts > 16) {
      break;
    }
    ASSERT_EQ(use.sheet, other.blocks()[use.slot]);
    graphics->SelectSheet(use.sheet);
    draw();
    AuthoringSaveWorkflowTestPeer::ChooseRoomUsage(*graphics, kOther);
    draw();
    const auto before =
        AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics);
    ASSERT_FALSE(before.empty());
    AuthoringSaveWorkflowTestPeer::ChooseRoomUsage(*graphics, kSelected);
    draw();
    const auto other_revision = other.graphics_revision();
    const int x = (tile % 16) * 8 + 3;
    const int y = ((tile % 64) / 16) * 8 + 3;
    const auto old_pixel =
        state.game_data->sheet_store.Sheet(use.sheet)[y * 128 + x];
    AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, x, y,
                                                      old_pixel == 7 ? 1 : 7);
    draw();
    EXPECT_EQ(other.graphics_revision(), other_revision)
        << "Index refresh rasterized an unselected loaded room";
    EXPECT_TRUE(other.SourceSheetsChanged());
    AuthoringSaveWorkflowTestPeer::ChooseRoomUsage(*graphics, kOther);
    draw();
    EXPECT_NE(other.graphics_revision(), other_revision);
    EXPECT_FALSE(other.SourceSheetsChanged());
    visible_edit = AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                       .CountDifferentPixels(before) > 0;
    ASSERT_OK(graphics->Undo());
    draw();
    EXPECT_EQ(AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                  .CountDifferentPixels(before),
              0);
    if (visible_edit) {
      break;
    }
  }
  ASSERT_TRUE(visible_edit) << "No visible shared background pixel qualified";

  // Use a shared main slot so changing an auxiliary assignment cannot filter
  // the other room out of the chooser. Both rooms use the explicit entrance.
  graphics->SelectSheet(other.blocks()[0]);
  draw();
  AuthoringSaveWorkflowTestPeer::ChooseRoomUsage(*graphics, kSelected);
  draw();
  const auto assignment_revision = other.graphics_revision();
  auto& group = state.game_data->room_blockset_ids[other.blockset()];
  group[0] = other.blocks()[3] == 0x11 ? 0x12 : 0x11;
  draw();
  EXPECT_EQ(other.graphics_revision(), assignment_revision);
  EXPECT_EQ(other.blocks()[3], group[0]);
  AuthoringSaveWorkflowTestPeer::ChooseRoomUsage(*graphics, kOther);
  draw();
  EXPECT_NE(other.graphics_revision(), assignment_revision);
}

TEST_F(AuthoringSaveWorkflowTest, RoomUsageFollowsUnsavedMinesContext) {
  constexpr int kRoom = 0x89;
  const auto fixture = CopyProject("yaze_live_room_usage");
  const auto source_root = std::filesystem::path(kSharedProject).parent_path();
  for (const auto& entry : std::filesystem::directory_iterator(
           source_root / "Dungeons/Objects/Data")) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin")
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
  }
  std::filesystem::copy_file(source_root / "Dungeons/house_walls.asm",
                             fixture.root / "house_walls.asm");
  auto project_text_bytes = ReadFile(fixture.project);
  std::string project_text(project_text_bytes.begin(),
                           project_text_bytes.end());
  ReplaceAssignment(&project_text, "dungeon_tile_patterns", "house_walls.asm");
  {
    std::ofstream output(fixture.project);
    output << project_text;
  }
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().dungeon.kSaveRoomHeaders);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kRoom);
  auto& room = dungeon->rooms()[kRoom];
  ASSERT_TRUE(room.IsLoaded());
  room.PrepareForRender();
  const auto saved_blocks = room.blocks();
  graphics->SelectSheet(saved_blocks[2]);
  manager_->window_manager().OpenWindow("graphics.usage_preview");
  auto draw = [](GraphicsEditor& editor) {
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
    ImGui::Begin("Live room usage");
    AuthoringSaveWorkflowTestPeer::DrawRoomUsage(editor);
    ImGui::End();
    ImGui::EndFrame();
  };
  draw(*graphics);
  const auto original_image =
      AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics);
  ASSERT_FALSE(original_image.empty());
  const auto idle_revision = room.composite_source_revision();
  for (int frame = 0; frame < 3; ++frame)
    draw(*graphics);
  EXPECT_EQ(room.composite_source_revision(), idle_revision)
      << "Idle usage frames must not rerender the room";
  EXPECT_NE(
      AuthoringSaveWorkflowTestPeer::RoomUsageContextLabel(*graphics, kRoom)
          .find("Live ·"),
      std::string::npos);

  AuthoringSaveWorkflowTestPeer::PreviewDungeonEntrance(
      *dungeon, zelda3::kNumDungeonSpawnPoints);
  draw(*graphics);
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::RoomUsageBlocks(*graphics, kRoom),
            room.blocks());
  EXPECT_GT(AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                .CountDifferentPixels(original_image),
            0);
  AuthoringSaveWorkflowTestPeer::PreviewDungeonEntrance(*dungeon, -1);
  draw(*graphics);
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                .CountDifferentPixels(original_image),
            0);

  const int new_blockset = room.blockset() == 1 ? 2 : 1;
  ASSERT_OK(dungeon->EditRoomMetadata(
      kRoom, {RoomMetadataField::kBlockset, new_blockset}));
  draw(*graphics);
  ASSERT_NE(room.blocks(), saved_blocks);
  const auto usage =
      AuthoringSaveWorkflowTestPeer::RoomUsageBlocks(*graphics, kRoom);
  for (int slot = 0; slot < 16; ++slot)
    EXPECT_EQ(usage[slot], room.blocks()[slot]) << "slot " << slot;
  const auto roomset_image =
      AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics);
  EXPECT_GT(roomset_image.CountDifferentPixels(original_image), 0);
  ASSERT_OK(dungeon->Undo());
  draw(*graphics);
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                .CountDifferentPixels(original_image),
            0);
  ASSERT_OK(dungeon->Redo());
  draw(*graphics);

  // Choose a traced source and prove visibility separately from sheet loading.
  const auto references =
      AuthoringSaveWorkflowTestPeer::RoomUsageReferences(*graphics);
  ASSERT_FALSE(references.empty());
  bool changed_reference = false;
  for (const auto& use : references) {
    ASSERT_GE(use.slot, 0);
    ASSERT_LT(use.slot, 8);
    EXPECT_EQ(use.sheet, room.blocks()[use.slot]);
    EXPECT_EQ(use.slot, (use.tile_word & 0x3FF) / 64);
    changed_reference |= use.sheet != saved_blocks[use.slot];
  }
  EXPECT_TRUE(changed_reference)
      << "Affected-object feedback kept the old sheets";
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  int edited_sheet = -1, edited_x = 0, edited_y = 0, edited_color = 0;
  usage_preview::PreviewImage edited_image;
  int attempts = 0;
  for (const auto& use : references) {
    if (++attempts > 16)
      break;
    ASSERT_EQ(use.sheet, room.blocks()[use.slot]);
    ASSERT_EQ(use.slot, (use.tile_word & 0x3FF) / 64);
    if (use.sheet >= 0x73)
      continue;  // This fixture qualifies the background 3bpp persistence lane.
    graphics->SelectSheet(use.sheet);
    draw(*graphics);
    const auto before =
        AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics);
    const int tile = use.tile_word & 63;
    const int x = (tile % 16) * 8 + 3;
    const int y = (tile / 16) * 8 + 3;
    const int old_color =
        state.game_data->sheet_store.Sheet(use.sheet)[y * 128 + x];
    const int color = old_color == 7 ? 1 : 7;
    AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(*graphics, x, y, color);
    draw(*graphics);
    const auto after = AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics);
    if (after.CountDifferentPixels(before) > 0) {
      edited_sheet = use.sheet;
      edited_x = x;
      edited_y = y;
      edited_color = color;
      edited_image = after;
      ASSERT_OK(graphics->Undo());
      draw(*graphics);
      EXPECT_EQ(AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                    .CountDifferentPixels(before),
                0);
      ASSERT_OK(graphics->Redo());
      draw(*graphics);
      EXPECT_EQ(AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                    .CountDifferentPixels(after),
                0);
      break;
    }
    ASSERT_OK(graphics->Undo());
  }
  ASSERT_GE(edited_sheet, 0) << "No visible background pixel qualified";
  EXPECT_TRUE(
      manager_->window_manager().IsWindowOpen("graphics.usage_preview"));
  const auto destination = fixture.root / "usage-edited.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ExpectProtectedRegionsMatch(
      ReadFile(fixture.rom), ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  ASSERT_NO_FATAL_FAILURE(OpenSavedCopyForInspection(fixture, destination));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kRoom);
  EXPECT_EQ(dungeon->rooms()[kRoom].blockset(), new_blockset);
  graphics->SelectSheet(edited_sheet);
  draw(*graphics);
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                .CountDifferentPixels(edited_image),
            0);
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics)
                .game_data->sheet_store.Sheet(
                    edited_sheet)[edited_y * 128 + edited_x],
            edited_color);

  // A second session resolves its own original room, not the first session's
  // unsaved/live context or cached renderer. Revert also rebinds same addresses.
  const auto second_path = fixture.root / "second.sfc";
  std::filesystem::copy_file(fixture.rom, second_path);
  ASSERT_OK(manager_->OpenRomOrProject(second_path.string()));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* second_dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  auto* second_graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(second_graphics, graphics);
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*second_dungeon, kRoom);
  second_graphics->SelectSheet(edited_sheet);
  draw(*second_graphics);
  EXPECT_EQ(
      AuthoringSaveWorkflowTestPeer::RoomUsageBlocks(*second_graphics, kRoom),
      second_dungeon->rooms()[kRoom].blocks());
  EXPECT_NE(second_dungeon->rooms()[kRoom].blockset(), new_blockset);
  ASSERT_OK(manager_->RevertRomToSaved());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*second_dungeon, kRoom);
  draw(*second_graphics);
  EXPECT_EQ(
      AuthoringSaveWorkflowTestPeer::RoomUsageBlocks(*second_graphics, kRoom),
      second_dungeon->rooms()[kRoom].blocks());
  manager_->SwitchToSession(0);
  draw(*graphics);
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::RoomUsageImage(*graphics)
                .CountDifferentPixels(edited_image),
            0);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       GoronMinesGraphicsAndLayersUndoRedoSaveAsReopen) {
  constexpr int kRoom = 0x89;
  const auto fixture = CopyProject("yaze_mines_graphics_save_as");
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
  ASSERT_TRUE(core::FeatureFlags::get().dungeon.kSaveRoomHeaders);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  dungeon->add_room(kRoom);
  auto& room = dungeon->rooms()[kRoom];
  ASSERT_TRUE(room.IsLoaded());
  ASSERT_NE(room.game_data(), nullptr);
  const auto entrance = room.game_data()->room_default_entrances.at(kRoom);
  ASSERT_GE(entrance.entrance_id, 0);
  const int entrance_slot =
      entrance.entrance_id + zelda3::kNumDungeonSpawnPoints;
  AuthoringSaveWorkflowTestPeer::SelectDungeonEntrance(*dungeon, entrance_slot);
  dungeon->add_room(kRoom);
  room.PrepareForRender();
  const int original_palette = room.palette();
  const int original_bg2 = room.layer_merging().ID;
  const int edited_palette = original_palette == 1 ? 0 : 1;
  const int edited_bg2 = original_bg2 == 1 ? 0 : 1;
  const auto original_sheets = room.blocks();
  ASSERT_FALSE(room.GetTileObjects().empty());
  const auto object = room.GetTileObjects().front();
  const int delta_x = object.x_ >= 63 ? -1 : 1;
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  ASSERT_NE(viewer, nullptr);
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kRoom);
  viewer->object_interaction().entity_coordinator().tile_handler().MoveObjects(
      kRoom, {0}, delta_x, 0);
  ASSERT_OK(dungeon->EditRoomMetadataBatch({
      {kRoom, {RoomMetadataField::kPalette, edited_palette}},
      {kRoom, {RoomMetadataField::kBg2, edited_bg2}},
  }));
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.palette(), original_palette);
  EXPECT_EQ(room.layer_merging().ID, original_bg2);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects().front().x_, object.x_);
  ASSERT_OK(dungeon->Redo());
  ASSERT_OK(dungeon->Redo());
  room.PrepareForRender();
  EXPECT_EQ(room.palette(), edited_palette);
  EXPECT_EQ(room.layer_merging().ID, edited_bg2);
  EXPECT_EQ(room.blocks(), original_sheets);
  const auto bg1 = room.bg1_buffer().bitmap().vector();
  const auto bg2 = room.bg2_buffer().bitmap().vector();
  const auto palette = room.rendered_dungeon_palette();
  const auto registers = room.GameLayerRegisters();
  ASSERT_FALSE(bg1.empty());
  ASSERT_FALSE(bg2.empty());
  ASSERT_FALSE(palette.empty());
  const auto destination = fixture.root / "mines-authoring.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  ExpectProtectedRegionsMatch(
      ReadFile(fixture.rom), ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  // Inspect the copy with the same custom assets and entrance context, without
  // rebinding the source project or changing its manifest development ROM.
  ASSERT_NO_FATAL_FAILURE(OpenSavedCopyForInspection(fixture, destination));
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), destination.string());
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  AuthoringSaveWorkflowTestPeer::SelectDungeonEntrance(*dungeon, entrance_slot);
  dungeon->add_room(kRoom);
  auto& reopened = dungeon->rooms()[kRoom];
  reopened.PrepareForRender();
  EXPECT_EQ(reopened.GetTileObjects().front().x_, object.x_ + delta_x);
  EXPECT_EQ(reopened.GetTileObjects().front().y_, object.y_);
  EXPECT_EQ(reopened.palette(), edited_palette);
  EXPECT_EQ(reopened.layer_merging().ID, edited_bg2);
  EXPECT_EQ(reopened.blocks(), original_sheets);
  EXPECT_EQ(reopened.bg1_buffer().bitmap().vector(), bg1);
  EXPECT_EQ(reopened.bg2_buffer().bitmap().vector(), bg2);
  EXPECT_EQ(reopened.rendered_dungeon_palette(), palette);
  EXPECT_EQ(reopened.GameLayerRegisters().tm, registers.tm);
  EXPECT_EQ(reopened.GameLayerRegisters().ts, registers.ts);
  EXPECT_EQ(reopened.GameLayerRegisters().cgadsub, registers.cgadsub);
}

TEST_F(AuthoringSaveWorkflowTest,
       PalettePixelCommandLiveSourceAtomicSaveAsFreshReopen) {
  const auto fixture = CopyProject("yaze-palette-pixel-command");
  Open(fixture);
  auto* ow = LoadedOverworld(manager_.get());
  ASSERT_NE(ow, nullptr);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ow->SetCurrentMap(0);
  int tile16 = -1, quadrant = -1;
  PalettePermutation permutation{0, 1, 2, 3, 4, 5, 6, 7};
  // Select an actual map tile with an addressable palette and a used nonzero
  // index whose color differs from another slot. No synthetic art is inserted.
  for (int y = 0; y < 32 && tile16 < 0; ++y) {
    for (int x = 0; x < 32 && tile16 < 0; ++x) {
      const int id = ow->overworld().GetMapTiles(0)[x][y];
      for (int q = 0; q < 4 && tile16 < 0; ++q) {
        if (!ow->OpenGraphicsForTile16Quadrant(id, q).ok())
          continue;
        const auto* t = state.SourceTarget();
        if (!t || !t->writable_palette ||
            t->writable_palette->colors[1]->group !=
                zelda3::PaletteAddressGroup::kOverworldMain)
          continue;
        const auto pixels = state.game_data->sheet_store.Sheet(t->sheet_id);
        const int start =
            (t->tile_index / 16) * 8 * 128 + (t->tile_index % 16) * 8;
        for (int py = 0; py < 8 && tile16 < 0; ++py)
          for (int px = 0; px < 8 && tile16 < 0; ++px) {
            const int raw = pixels[start + py * 128 + px];
            if (raw == 0 || raw > 7)
              continue;
            for (int other = 1; other < 8; ++other) {
              if (t->palette[raw].snes() == t->palette[other].snes())
                continue;
              std::swap(permutation[raw], permutation[other]);
              tile16 = id;
              quadrant = q;
              break;
            }
          }
      }
    }
  }
  ASSERT_GE(tile16, 0);
  const auto target = *state.SourceTarget();
  RecordProperty("tile16", tile16);
  RecordProperty("quadrant", quadrant);
  RecordProperty("sheet", target.sheet_id);
  const auto control_path = fixture.root / "control.sfc";
  ASSERT_OK(manager_->SaveRomAs(control_path.string()));
  const auto control = ReadFile(control_path);
  auto plan =
      PlanPalettePixelPermutation(*state.source_context, {0}, permutation);
  ASSERT_OK(plan.status());
  ASSERT_FALSE(plan->colors.empty());
  ASSERT_FALSE(plan->sheets.empty());
  const auto span = state.game_data->sheet_store.Sheet(target.sheet_id);
  const std::vector<uint8_t> before(span.begin(), span.end());
  auto& palettes = gfx::PaletteManager::Get();
  const auto palette_undo = palettes.GetUndoStackSize();
  const auto graphics_undo = graphics->undo_manager().UndoStackSize();

  // Retained negative reproduction: the display-only refresh still resolves
  // the old copied map. The mutation boundary must consult the actual parent.
  auto* parent = ow->overworld().mutable_overworld_map(
      ow->overworld().overworld_map(0)->parent());
  const auto old_assignment = parent->main_palette();
  ASSERT_GT(state.game_data->palette_groups.overworld_main.size(), 1u);
  parent->set_main_palette(
      (old_assignment + 1) %
      state.game_data->palette_groups.overworld_main.size());
  ASSERT_OK(state.source_context->refresh_palettes(*state.source_context));
  EXPECT_EQ(state.SourceTarget()->sheet_id, target.sheet_id);
  const auto refused = graphics->ReorderSourcePalette({0}, permutation);
  EXPECT_FALSE(refused.ok())
      << "Captured preview must not authorize a stale assignment";
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(before));
  EXPECT_FALSE(palettes.HasUnsavedChanges());
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), graphics_undo);
  parent->set_main_palette(old_assignment);

  // Drive the actual Pixel Editor control and the callback installed by
  // GraphicsEditor::Initialize, not a private encoder or test-only UI.
  auto& io = ImGui::GetIO();
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  const auto frame = [&] {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(600, 650), ImGuiCond_Always);
    ImGui::Begin("PaletteReorderHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    AuthoringSaveWorkflowTestPeer::DrawGraphicsPalette(*graphics);
    ImGui::End();
    ImGui::Render();
  };
  const auto click = [&](const std::string& label) {
    std::optional<gui::WidgetIdRegistry::WidgetInfo> button;
    for (const auto& [path, item] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (item.label == gui::WidgetIdRegistry::NormalizeLabel(label))
        button = item;
    }
    ASSERT_TRUE(button) << label;
    io.AddMousePosEvent((button->bounds.min_x + button->bounds.max_x) / 2,
                        (button->bounds.min_y + button->bounds.max_y) / 2);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    frame();
  };
  frame();
  frame();
  click("Reorder source colors");
  for (int slot = 1; slot < 8; ++slot)
    if (permutation[slot] != slot)
      click(absl::StrFormat("Reorder after slot %d", slot));
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(before));
  EXPECT_FALSE(palettes.HasUnsavedChanges());
  click("Apply palette reorder");
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), graphics_undo + 1);
  EXPECT_EQ(palettes.GetUndoStackSize(), palette_undo);
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  EXPECT_TRUE(palettes.HasUnsavedChanges());
  const auto changed_span = state.game_data->sheet_store.Sheet(target.sheet_id);
  const std::vector<uint8_t> after(changed_span.begin(), changed_span.end());
  auto appearance = [&](const std::vector<uint8_t>& pixels,
                        const gfx::SnesPalette& colors) {
    std::vector<uint16_t> words;
    const int start =
        (target.tile_index / 16) * 8 * 128 + (target.tile_index % 16) * 8;
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        words.push_back(colors[pixels[start + y * 128 + x]].snes());
    return words;
  };
  const auto expected_appearance = appearance(before, target.palette);
  GraphicsEditContext fresh;
  ASSERT_OK(state.source_context->resolve_live_source(fresh));
  EXPECT_EQ(appearance(after, fresh.targets[0].palette), expected_appearance);
  const int tile_x = (target.tile_index % 16) * 8;
  const int tile_y = (target.tile_index / 16) * 8;
  AuthoringSaveWorkflowTestPeer::PaintGraphicsPixel(
      *graphics, tile_x, tile_y, after[tile_y * 128 + tile_x], false);
  EXPECT_FALSE(graphics->Undo().ok());
  EXPECT_FALSE(graphics->ReorderSourcePalette({0}, permutation).ok());
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), graphics_undo + 1);
  AuthoringSaveWorkflowTestPeer::EndGraphicsStroke(*graphics);
  ASSERT_OK(graphics->Undo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(before));
  for (const auto& change : plan->colors)
    EXPECT_EQ(palettes
                  .GetColor(change.group_name, change.palette_index,
                            change.color_index)
                  .snes(),
              change.original_color.snes());
  ASSERT_OK(graphics->Redo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(after));
  const auto destination = fixture.root / "palette-pixel.sfc";
  const auto filename = manager_->GetCurrentRom()->filename();
  {
    test::ScopedRomStagingFailure failure;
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
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), graphics_undo + 1);
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  EXPECT_TRUE(palettes.HasUnsavedChanges());
  ASSERT_OK(graphics->Undo());
  ASSERT_OK(graphics->Redo());
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  const auto saved = ReadFile(destination);
  for (const auto& change : plan->colors) {
    const auto pc = gfx::GetPaletteAddress(
        change.group_name, change.palette_index, change.color_index);
    ASSERT_LT(pc + 1, saved.size());
    EXPECT_EQ(saved[pc] | (saved[pc + 1] << 8), change.new_color.snes());
  }
  ExpectProtectedRegionsMatch(
      control, saved,
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  EXPECT_FALSE(graphics->HasPendingGraphicsChanges());
  EXPECT_FALSE(palettes.HasUnsavedChanges());

  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  auto* reopened_ow = LoadedOverworld(reopened.get());
  ASSERT_NE(reopened_ow, nullptr);
  reopened_ow->SetCurrentMap(0);
  ASSERT_OK(reopened_ow->OpenGraphicsForTile16Quadrant(tile16, quadrant));
  auto& loaded = AuthoringSaveWorkflowTestPeer::GraphicsState(
      *reopened->GetCurrentEditorSet()->GetGraphicsEditor());
  ASSERT_TRUE(loaded.SourceTarget());
  EXPECT_EQ(loaded.SourceTarget()->sheet_id, target.sheet_id);
  EXPECT_EQ(loaded.SourceTarget()->tile_index, target.tile_index);
  EXPECT_EQ(loaded.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(after));
  EXPECT_EQ(appearance(after, loaded.SourceTarget()->palette),
            expected_appearance);
  EXPECT_TRUE(ValidateGraphicsPaletteAddressing(*loaded.SourceTarget(),
                                                loaded.game_data)
                  .ok());
  // The original session's command cannot operate while the second owns Arena.
  EXPECT_FALSE(graphics->Undo().ok());
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), graphics_undo + 1);
  gfx::Arena::Get().ClearTextureQueue();
  reopened.reset();
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       DungeonCatalogObjectTryApplyUndoRedoSaveAsFreshReopen) {
  const auto fixture = CopyProject("yaze-catalog-object-save");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* editors = manager_->GetCurrentEditorSet();
  auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  auto* graphics = editors->GetGraphicsEditor();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_NE(graphics, nullptr);
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  const auto control_path = fixture.root / "control.sfc";
  ASSERT_OK(manager_->SaveRomAs(control_path.string()));
  const auto original_pixels = state.game_data->graphics_buffer;
  const auto color_revision =
      gfx::PaletteManager::Get().ColorRevision(state.game_data);
  const auto undo_depth = graphics->undo_manager().UndoStackSize();
  CatalogTileBrowserState browser;
  const PalettePermutation permutation{0, 2, 3, 4, 5, 6, 7, 1};
  absl::Status last_candidate =
      absl::NotFoundError("No placed object has an editable source pattern");
  bool found = false;
  for (const int room_id : {0x89, 5}) {
    AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, room_id);
    ASSERT_OK(
        AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, room_id));
    auto& room = dungeon->rooms()[room_id];
    room.PrepareForRender();
    for (const auto& object : room.GetTileObjects()) {
      const auto geometry =
          MakeDungeonGraphicsEditContext(room, object, state.game_data);
      if (!geometry.ok() || geometry->pattern_cells.empty())
        continue;
      AuthoringSaveWorkflowTestPeer::OpenObjectGraphics(*dungeon, room_id,
                                                        object);
      if (!state.source_context)
        continue;
      const auto& source = *state.source_context;
      std::map<uint16_t, int> pages;
      std::vector<CatalogAssemblyCell> assembly;
      for (const auto& cell : source.pattern_cells) {
        ASSERT_LT(cell.target, source.targets.size());
        const auto& target = source.targets[cell.target];
        const auto entry =
            pages.emplace(target.sheet_id, static_cast<int>(pages.size()))
                .first;
        assembly.push_back({cell.x, cell.y, entry->second, target.tile_index,
                            cell.hflip, cell.vflip});
      }
      CancelCatalogArtPreview(browser);
      browser.sources.clear();
      browser.sources.resize(pages.size());
      browser.asset_preview.reset();
      browser.asset_cache_id.clear();
      for (const auto& [sheet, page] : pages) {
        auto& item = browser.sources[page];
        item.id = "save.object.page-" + std::to_string(page);
        item.asset_id = "save.object";
        item.title = "Placed object artwork";
        item.page = page;
        item.page_count = static_cast<int>(pages.size());
        item.pixel_width = source.pattern_width;
        item.pixel_height = source.pattern_height;
        item.assembly = assembly;
        const auto pixels = state.game_data->sheet_store.Sheet(sheet);
        ASSERT_EQ(pixels.size(), 4096u);
        for (const auto pixel : pixels) {
          ASSERT_LT(pixel, permutation.size());
          item.indexed_pixels.push_back(permutation[pixel]);
        }
      }
      browser.source = 0;
      last_candidate = TryCatalogArtOnObject(browser, state);
      if (last_candidate.ok() && browser.object_pending &&
          !browser.object_pending->sheets.empty()) {
        found = true;
        break;
      }
    }
    if (found)
      break;
  }
  ASSERT_TRUE(found) << last_candidate;
  ASSERT_TRUE(browser.object_pending);
  auto expected = browser.object_pending->before_sheets;
  for (const auto& diff : browser.object_pending->sheets)
    for (size_t i = 0; i < diff.offsets.size(); ++i)
      expected.at(diff.sheet)[diff.offsets[i]] = diff.after[i];
  EXPECT_EQ(state.game_data->graphics_buffer, original_pixels);
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_depth);
  ASSERT_OK(ValidateCatalogArtPreview(browser, state));
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::ApplyCatalogArt(*graphics, browser));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_depth + 1);
  EXPECT_EQ(gfx::PaletteManager::Get().ColorRevision(state.game_data),
            color_revision);
  ASSERT_OK(graphics->Undo());
  EXPECT_EQ(state.game_data->graphics_buffer, original_pixels);
  ASSERT_OK(graphics->Redo());
  for (const auto& [sheet, pixels] : expected) {
    const auto current = state.game_data->sheet_store.Sheet(sheet);
    EXPECT_EQ(std::vector<uint8_t>(current.begin(), current.end()), pixels);
  }

  const auto destination = fixture.root / "catalog-object.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ExpectProtectedRegionsMatch(
      ReadFile(control_path), ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  manager_.reset();
  gfx::Arena::Get().ClearTextureQueue();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(destination.string()));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  const auto* loaded = manager_->GetCurrentGameData();
  ASSERT_NE(loaded, nullptr);
  for (const auto& [sheet, pixels] : expected) {
    const auto current = loaded->sheet_store.Sheet(sheet);
    EXPECT_EQ(std::vector<uint8_t>(current.begin(), current.end()), pixels);
  }
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       DungeonWallPalettePatternSaveAsFreshReopenPreservesAppearance) {
  constexpr int kRoom = 0x89;
  const auto fixture = CopyProject("yaze-wall-palette-permutation");
  const auto oracle = std::filesystem::path(kSharedProject).parent_path();
  std::filesystem::copy_file(oracle / "Dungeons/house_walls.asm",
                             fixture.root / "walls.asm");
  for (const auto& entry :
       std::filesystem::directory_iterator(oracle / "Dungeons/Objects/Data")) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin")
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
  }
  {
    std::ofstream project(fixture.project, std::ios::app);
    project << "\n[files]\ndungeon_tile_patterns=walls.asm\n";
  }
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kRoom);
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
  AuthoringSaveWorkflowTestPeer::SynchronizePatternAssets(*dungeon);
  zelda3::RoomObject corner(0x100, 0, 0, 0, 0);
  corner.SetRom(manager_->GetCurrentRom());
  AuthoringSaveWorkflowTestPeer::OpenObjectGraphics(*dungeon, kRoom, corner);
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ASSERT_TRUE(state.source_context);
  const auto source = *state.source_context;
  ASSERT_GT(source.targets.size(), 1u);
  std::vector<size_t> targets;
  for (size_t i = 0; i < source.targets.size(); ++i)
    targets.push_back(i);
  std::optional<PalettePermutation> permutation;
  for (uint8_t a = 1; a < 8 && !permutation; ++a) {
    for (uint8_t b = a + 1; b < 8 && !permutation; ++b) {
      PalettePermutation candidate{0, 1, 2, 3, 4, 5, 6, 7};
      std::swap(candidate[a], candidate[b]);
      auto plan = PlanPalettePixelPermutation(source, targets, candidate);
      if (plan.ok() && !plan->colors.empty() && !plan->sheets.empty())
        permutation = candidate;
    }
  }
  ASSERT_TRUE(permutation) << "Custom corner needs an addressable used palette";
  const auto plan = PlanPalettePixelPermutation(source, targets, *permutation);
  ASSERT_OK(plan.status());
  auto appearance = [](const zelda3::GameData& data,
                       const GraphicsEditTarget& target) {
    std::vector<uint16_t> colors;
    const auto pixels = data.sheet_store.Sheet(target.sheet_id);
    const int start =
        (target.tile_index / 16) * 8 * 128 + (target.tile_index % 16) * 8;
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        const int raw = pixels[start + y * 128 + x];
        if (raw == 0) {
          colors.push_back(0);  // Fixed transparency.
        } else {
          const auto color = zelda3::ReadPaletteColor(
              data, *target.writable_palette->colors[raw]);
          EXPECT_TRUE(color.ok()) << color.status();
          colors.push_back(color.ok() ? color->snes() : 0xffff);
        }
      }
    }
    return colors;
  };
  std::vector<std::vector<uint16_t>> before;
  for (const auto& target : source.targets)
    before.push_back(appearance(*state.game_data, target));
  const auto control_path = fixture.root / "control.sfc";
  ASSERT_OK(manager_->SaveRomAs(control_path.string()));
  const auto undo_depth = graphics->undo_manager().UndoStackSize();
  ASSERT_OK(graphics->ReorderSourcePalette(targets, *permutation));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_depth + 1);
  for (size_t i = 0; i < source.targets.size(); ++i)
    EXPECT_EQ(appearance(*state.game_data, source.targets[i]), before[i]);
  ASSERT_OK(graphics->Undo());
  ASSERT_OK(graphics->Redo());
  const auto destination = fixture.root / "wall-palette.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ExpectProtectedRegionsMatch(
      ReadFile(control_path), ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  manager_.reset();
  gfx::Arena::Get().ClearTextureQueue();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(destination.string()));
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  const auto* loaded = manager_->GetCurrentGameData();
  for (size_t i = 0; i < source.targets.size(); ++i)
    EXPECT_EQ(appearance(*loaded, source.targets[i]), before[i]);
  for (const auto& diff : plan->sheets) {
    const auto pixels = loaded->sheet_store.Sheet(diff.sheet);
    for (size_t i = 0; i < diff.offsets.size(); ++i)
      EXPECT_EQ(pixels[diff.offsets[i]], diff.after[i]);
  }
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest, MainMenusStayOpenWithRightSettingsDrawer) {
  const auto fixture = CopyProject("yaze-menu-settings");
  Open(fixture);
  ASSERT_NE(LoadedOverworld(manager_.get()), nullptr);
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  manager_->SwitchToEditor(EditorType::kOverworld, true);
  ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  auto* drawer = manager_->right_drawer_manager();
  ASSERT_NE(drawer, nullptr);
  const auto frame = [&]() {
    gui::WidgetIdRegistry::Instance().BeginFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(48, 0));
    ImGui::SetNextWindowSize(ImVec2(1280 - 48 - drawer->GetDrawerWidth(), 720));
    ImGui::Begin("DockSpaceWindow", nullptr,
                 ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoTitleBar |
                     ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoNavFocus);
    gui::DockSpaceRenderer::BeginEnhancedDockSpace(
        ImGui::GetID("MainDockSpace"), ImVec2(0, 0),
        ImGuiDockNodeFlags_PassthruCentralNode);
    manager_->DrawMainMenuBar();
    gui::DockSpaceRenderer::EndEnhancedDockSpace();
    ImGui::End();
    EXPECT_OK(manager_->Update());
    ImGui::Render();
    gui::WidgetIdRegistry::Instance().EndFrame();
  };
  for (int i = 0; i < 3; ++i)
    frame();
  drawer->OpenDrawer(RightDrawerManager::DrawerType::kSettings);
  for (int i = 0; i < 30; ++i)
    frame();
  for (const char* name :
       {"File", "Edit", "View", "Windows", "Tools", "Help"}) {
    SCOPED_TRACE(name);
    const auto search = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "Settings/input:Search");
    ASSERT_TRUE(search.has_value());
    ASSERT_TRUE(search->bounds.valid);
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((search->bounds.min_x + search->bounds.max_x) / 2,
                        (search->bounds.min_y + search->bounds.max_y) / 2);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    ASSERT_EQ(GImGui->ActiveId, search->imgui_id)
        << "hovered="
        << (GImGui->HoveredWindow ? GImGui->HoveredWindow->Name : "none")
        << " nav=" << (GImGui->NavWindow ? GImGui->NavWindow->Name : "none")
        << " popups=" << GImGui->OpenPopupStack.Size
        << " search=" << search->bounds.min_x << ',' << search->bounds.min_y;
    const auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        std::string("MainMenu/menu:") + name);
    ASSERT_TRUE(info.has_value());
    ASSERT_TRUE(info->bounds.valid);
    io.AddMousePosEvent((info->bounds.min_x + info->bounds.max_x) / 2,
                        (info->bounds.min_y + info->bounds.max_y) / 2);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    for (int i = 0; i < 3; ++i)
      frame();
    ASSERT_EQ(drawer->GetActiveDrawer(),
              RightDrawerManager::DrawerType::kSettings);
    ASSERT_FALSE(GImGui->OpenPopupStack.empty());
    EXPECT_EQ(GImGui->OpenPopupStack[0].PopupId, info->imgui_id);
    // Dismiss back into the drawer. An arbitrary canvas coordinate can raise
    // the synthetic undocked Dashboard over it in this headless host.
    io.AddMousePosEvent((search->bounds.min_x + search->bounds.max_x) / 2,
                        (search->bounds.min_y + search->bounds.max_y) / 2);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
  }
}

TEST_F(AuthoringSaveWorkflowTest,
       OverworldToolbarStaysOneRowAtLaptopDockWidths) {
  const auto fixture = CopyProject("yaze-compact-toolbar");
  Open(fixture);
  auto* overworld = LoadedOverworld(manager_.get());
  ASSERT_NE(overworld, nullptr);
  // Automatic Lyra admission starts at A0; these controls edit native maps.
  overworld->SelectMapForEditing(0, false);
  ASSERT_EQ(overworld->current_map_id(), 0);
  ASSERT_EQ(overworld->current_world_id(), 0);
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  for (OverworldCanvasLayoutMode mode :
       {OverworldCanvasLayoutMode::kSingleWorld,
        OverworldCanvasLayoutMode::kUnified,
        OverworldCanvasLayoutMode::kSplitView}) {
    SCOPED_TRACE(static_cast<int>(mode));
    overworld->SetCanvasLayoutMode(mode);
    overworld->SelectMapForEditing(0, false);
    for (float dock_width : {320.0f, 480.0f, 680.0f, 980.0f}) {
      SCOPED_TRACE(dock_width);
      gui::WidgetIdRegistry::Instance().Clear();
      gui::WidgetIdRegistry::Instance().BeginFrame();
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0, 0));
      ImGui::SetNextWindowSize(ImVec2(dock_width, 600));
      ImGui::Begin("ToolbarLaptopHost", nullptr,
                   ImGuiWindowFlags_NoSavedSettings);
      const auto start = ImGui::GetCursorScreenPos();
      const float right = start.x + ImGui::GetContentRegionAvail().x;
      AuthoringSaveWorkflowTestPeer::DrawToolbar(*overworld);
      const auto* window = ImGui::GetCurrentWindow();
      EXPECT_LE(window->DC.CursorMaxPos.x, right);
      EXPECT_LE(window->DC.CursorMaxPos.y - start.y,
                ImGui::GetFontSize() + 6.0f);
      if (dock_width >= 680.0f) {
        for (const char* tool :
             {"Select", "Paint", "Fill", "Insert Item", "Annotate", "Tools"}) {
          const auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
              std::string("OverworldToolbar/button:") + tool);
          ASSERT_TRUE(info.has_value()) << tool;
          EXPECT_TRUE(info->bounds.valid) << tool;
          EXPECT_LE(info->bounds.max_x, right) << tool;
        }
        EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                         .GetWidgetInfo("OverworldToolbar/combo:LayoutMode")
                         .has_value());
      }
      ImGui::End();
      ImGui::Render();
      gui::WidgetIdRegistry::Instance().EndFrame();
    }
  }
  overworld->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       NarrowToolbarKeepsAppearanceAndStoryVisibleAndPaintReachable) {
  const auto fixture = CopyProject("yaze-toolbar-overflow");
  Open(fixture);
  auto* overworld = LoadedOverworld(manager_.get());
  ASSERT_NE(overworld, nullptr);
  // Automatic Lyra admission starts at A0; these controls edit native maps.
  overworld->SelectMapForEditing(0, false);
  ASSERT_EQ(overworld->current_map_id(), 0);
  ASSERT_EQ(overworld->current_world_id(), 0);
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  overworld->SetEditingMode(EditingMode::MOUSE);
  const auto items_before = overworld->overworld().all_items().size();
  const auto rom_before = ReadFile(fixture.rom);
  float dock_width = 480.0f;
  const auto frame = [&]() {
    gui::WidgetIdRegistry::Instance().BeginFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(dock_width, 600));
    ImGui::Begin("ToolbarInputHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    AuthoringSaveWorkflowTestPeer::DrawToolbar(*overworld);
    ImGui::End();
    ImGui::Render();
    gui::WidgetIdRegistry::Instance().EndFrame();
  };
  const auto click = [&](const char* name) {
    const auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        std::string("OverworldToolbar/") + name);
    ASSERT_TRUE(info.has_value()) << name;
    ASSERT_TRUE(info->bounds.valid);
    const auto b = info->bounds;
    ImGui::GetIO().AddMousePosEvent((b.min_x + b.max_x) / 2,
                                    (b.min_y + b.max_y) / 2);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    frame();
    frame();
  };
  frame();
  frame();
  // Native custom-sheet-per-map projects hide the unused toolbar Graphics ID
  // (paired with agy/ui-props-1221 OverworldSidebar::DrawQuickProperties);
  // Palette and Story stay visible and fit within 480px.
  EXPECT_FALSE(gui::WidgetIdRegistry::Instance()
                   .GetWidgetInfo("OverworldToolbar/field:Graphics")
                   .has_value());
  for (const char* id : {"field:Palette", "combo:Story"}) {
    const auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        std::string("OverworldToolbar/") + id);
    ASSERT_TRUE(info.has_value()) << id;
    EXPECT_TRUE(info->bounds.valid) << id;
    EXPECT_LT(info->bounds.max_x, 480.0f) << id;
  }
  for (int state : {0, 2, 1}) {
    click("combo:Story");
    click(absl::StrFormat("story:%d", state).c_str());
    EXPECT_EQ(overworld->game_state(), state);
    // Sprite rendering and insertion both use the editor's selected state.
    for (int id : {0, 0x30, 0x40, 0x80}) {
      EXPECT_EQ(overworld->overworld().overworld_map(id)->game_state(), state);
    }
  }
  EXPECT_EQ(overworld->overworld().all_items().size(), items_before);
  EXPECT_EQ(ReadFile(fixture.rom), rom_before);
  click("button:Tools");
  click("button:Paint");
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::EditingModeOf(*overworld),
            EditingMode::DRAW_TILE);

  // Widening the dock restores direct access without another Tools click.
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  frame();
  dock_width = 680.0f;
  gui::WidgetIdRegistry::Instance().Clear();
  frame();
  frame();
  click("button:Fill");
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::EditingModeOf(*overworld),
            EditingMode::FILL_TILE);
  click("button:Select");
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::EditingModeOf(*overworld),
            EditingMode::MOUSE);
  click("button:Tools");
  ASSERT_FALSE(GImGui->OpenPopupStack.empty());
  ASSERT_NE(GImGui->OpenPopupStack.back().Window, nullptr);
  EXPECT_TRUE(GImGui->OpenPopupStack.back().Window->Active);

  gui::WidgetIdRegistry::Instance().Clear();
}

TEST_F(AuthoringSaveWorkflowTest, TileEditSurvivesLateSaveFailureRetryAndUndo) {
  const std::string vanilla = ResolveVanillaEditRom();
  ASSERT_FALSE(vanilla.empty())
      << test::TestRomManager::GetRomRoleHint(test::RomRole::kVanilla);
  const std::string vanilla_hash = util::ComputeFileSha1Hex(vanilla);
  ASSERT_FALSE(vanilla_hash.empty());

  root_ = test::UniqueTempPath("yaze_tile_save_retry");
  std::filesystem::create_directories(root_);
  const auto source = root_ / "vanilla.sfc";
  std::filesystem::copy_file(vanilla, source);
  const std::string source_hash = util::ComputeFileSha1Hex(source.string());

  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(source.string()));
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
  auto* overworld = LoadedOverworld(manager_.get());
  ASSERT_NE(overworld, nullptr);
  const auto painted =
      AuthoringSaveWorkflowTestPeer::PaintTile(*overworld, 4, 4);
  ASSERT_NE(painted.edited, painted.original);
  EXPECT_EQ(
      AuthoringSaveWorkflowTestPeer::TileAt(*overworld, painted.x, painted.y),
      painted.edited);
  ASSERT_TRUE(overworld->CanUndo());

  const auto destination = root_ / "tile-retry.sfc";
  {
    test::ScopedRomStagingFailure fault;
    const auto failed = manager_->SaveRomAs(destination.string());
    EXPECT_FALSE(failed.ok()) << failed;
  }
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(util::ComputeFileSha1Hex(source.string()), source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(vanilla), vanilla_hash);
  EXPECT_EQ(
      AuthoringSaveWorkflowTestPeer::TileAt(*overworld, painted.x, painted.y),
      painted.edited);

  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_EQ(util::ComputeFileSha1Hex(vanilla), vanilla_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(source.string()), source_hash);

  {
    auto reopened = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*reopened, &renderer_);
    reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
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
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(util::ComputeFileSha1Hex(vanilla), vanilla_hash);

  auto undone = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*undone, &renderer_);
  undone->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(undone->OpenRomOrProject(destination.string()));
  auto* undone_overworld = LoadedOverworld(undone.get());
  ASSERT_NE(undone_overworld, nullptr);
  EXPECT_EQ(AuthoringSaveWorkflowTestPeer::TileAt(*undone_overworld, painted.x,
                                                  painted.y),
            painted.original);
}

TEST_F(AuthoringSaveWorkflowTest, OracleCanvasPatternUndoRedoSaveAsReopens) {
  const auto fixture = CopyProject("yaze_oracle_pattern_save");
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
  auto* editor = LoadedOverworld(manager_.get());
  ASSERT_NE(editor, nullptr);
  const auto original = *editor->overworld().mutable_map_tiles();

  // Cross the map 0/1 screen seam with existing Tile16s. This must be one
  // undoable operation even though two destination screens are refreshed.
  constexpr int kX = 31;
  constexpr int kY = 4;
  TileBrush brush{2, 2, {}};
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 2; ++x) {
      const auto old = original.light_world[kX + x][kY + y];
      brush.tile_ids.push_back(old == 0 ? 1 : 0);
    }
  }
  ASSERT_OK(
      AuthoringSaveWorkflowTestPeer::PastePattern(*editor, kX, kY, brush));
  auto expected = original;
  for (int y = 0; y < 2; ++y) {
    for (int x = 0; x < 2; ++x) {
      expected.light_world[kX + x][kY + y] = brush.at(x, y);
    }
  }
  EXPECT_EQ(editor->overworld().mutable_map_tiles()->light_world,
            expected.light_world);
  ASSERT_OK(editor->Undo());
  EXPECT_EQ(editor->overworld().mutable_map_tiles()->light_world,
            original.light_world);
  ASSERT_OK(editor->Redo());
  EXPECT_EQ(editor->overworld().mutable_map_tiles()->light_world,
            expected.light_world);

  const auto source = ReadFile(fixture.rom);
  const auto destination = fixture.root / "oracle-pattern.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ExpectProtectedRegionsMatch(
      source, ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);

  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(destination.string()));
  auto* reopened = LoadedOverworld(manager_.get());
  ASSERT_NE(reopened, nullptr);
  const auto& actual = *reopened->overworld().mutable_map_tiles();
  EXPECT_EQ(actual.light_world, expected.light_world);
  EXPECT_EQ(actual.dark_world, expected.dark_world);
  EXPECT_EQ(actual.special_world, expected.special_world);
}

// Configure only disposable maps. Existing Oracle maps $86/$87/$8E are

}  // namespace yaze::editor
