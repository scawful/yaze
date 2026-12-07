#include "unit/editor/authoring_save_workflow_test_support.h"

namespace yaze::editor {

using namespace authoring_save_workflow_test_support;

TEST_F(AuthoringSaveWorkflowTest,
       GraphicsHiddenLineReleaseSaveAsFailureUndoRedoReopens) {
  const auto fixture = CopyProject("yaze-graphics-line-save-gesture");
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
  constexpr int kRoom = 5;
  ASSERT_OK(AuthoringSaveWorkflowTestPeer::LoadDungeonRoom(*dungeon, kRoom));
  auto& room = dungeon->rooms()[kRoom];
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
  const auto target = *state.SourceTarget();
  const int tile_x = (target.tile_index % 16) * 8;
  const int tile_y = (target.tile_index / 16) * 8;
  const auto source = state.game_data->sheet_store.Sheet(target.sheet_id);
  const std::vector<uint8_t> before(source.begin(), source.end());
  uint8_t color = 0;
  for (; color < 8; ++color) {
    bool used = false;
    for (int dx = 2; dx <= 6; ++dx)
      used |= before[(tile_y + 2) * 128 + tile_x + dx] == color;
    if (!used)
      break;
  }
  ASSERT_LT(color, 8);
  auto expected = before;
  for (int dx = 2; dx <= 6; ++dx)
    expected[(tile_y + 2) * 128 + tile_x + dx] = color;

  state.SetTool(PixelTool::kLine);
  state.SetZoom(4);
  state.current_color_index = color;
  auto& io = ImGui::GetIO();
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  const auto frame = [&](bool show_pixel_panel = true) {
    ImGui::NewFrame();
    if (show_pixel_panel) {
      ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(1000, 760), ImGuiCond_Always);
      ImGui::Begin("GraphicsLineSaveHost", nullptr,
                   ImGuiWindowFlags_NoSavedSettings);
      AuthoringSaveWorkflowTestPeer::DrawGraphics(*graphics);
      ImGui::End();
    }
    ImGui::Render();
  };
  frame();
  frame();
  ASSERT_EQ(state.current_sheet_id, target.sheet_id);
  const ImVec2 origin =
      AuthoringSaveWorkflowTestPeer::GraphicsCanvasOrigin(*graphics);
  ASSERT_GT(origin.x, 0);
  ASSERT_GT(origin.y, 0);
  const auto point = [&](int dx) {
    return ImVec2(origin.x + (tile_x + dx + 0.5f) * state.zoom_level,
                  origin.y + (tile_y + 2.5f) * state.zoom_level);
  };
  const auto start = point(2);
  const auto end = point(6);
  const auto filename = manager_->GetCurrentRom()->filename();
  const auto rom_before = manager_->GetCurrentRom()->vector();
  const size_t undo_before = graphics->undo_manager().UndoStackSize();
  const auto revision_before =
      state.game_data->sheet_store.Revision(target.sheet_id);
  const auto destination = fixture.root / "graphics-line-save.sfc";
  ASSERT_FALSE(std::filesystem::exists(destination));

  io.AddMousePosEvent(start.x, start.y);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  io.AddMousePosEvent(end.x, end.y);
  frame();
  ASSERT_TRUE(
      AuthoringSaveWorkflowTestPeer::HasActiveGraphicsStroke(*graphics));
  EXPECT_EQ(state.game_data->sheet_store.Revision(target.sheet_id),
            revision_before);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(before));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_before);
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());

  const auto held = manager_->SaveRomAs(destination.string());
  EXPECT_TRUE(absl::IsFailedPrecondition(held)) << held;
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), filename);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
  EXPECT_EQ(state.game_data->sheet_store.Revision(target.sheet_id),
            revision_before);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(before));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_before);
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  EXPECT_TRUE(
      AuthoringSaveWorkflowTestPeer::HasActiveGraphicsStroke(*graphics));

  // The mouse release occurs while the pixel panel is hidden. Save As
  // must finish this gesture before staging its transaction snapshot.
  io.AddMousePosEvent(1200, 850);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame(false);
  ASSERT_TRUE(
      AuthoringSaveWorkflowTestPeer::HasActiveGraphicsStroke(*graphics));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_before);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(before));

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
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
  EXPECT_FALSE(
      AuthoringSaveWorkflowTestPeer::HasActiveGraphicsStroke(*graphics));
  EXPECT_GT(state.game_data->sheet_store.Revision(target.sheet_id),
            revision_before);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(expected));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_before + 1);
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  ASSERT_OK(graphics->Undo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(before));
  ASSERT_OK(graphics->Redo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(target.sheet_id),
            absl::MakeConstSpan(expected));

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
  ASSERT_NE(reopened_graphics, nullptr);
  const auto reopened_sheet =
      AuthoringSaveWorkflowTestPeer::GraphicsState(*reopened_graphics)
          .game_data->sheet_store.Sheet(target.sheet_id);
  EXPECT_EQ(std::vector<uint8_t>(reopened_sheet.begin(), reopened_sheet.end()),
            expected);
  reopened.reset();
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       FloatingGraphicsPasteSaveRefusalPreservesSession) {
  const auto fixture = CopyProject("yaze-floating-paste-save");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(graphics, nullptr);
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  graphics->SelectSheet(0);
  // Seed the decoded clipboard payload without accessing the user's clipboard.
  // It has not been committed to a sheet, so only the floating selection is dirty.
  state.selection.pixel_data = {1, 2, 3, 4};
  state.selection.x = state.selection.y = 8;
  state.selection.width = state.selection.height = 2;
  state.selection.is_active = state.selection.is_floating = true;
  const auto before = manager_->GetCurrentRom()->vector();
  const auto pixels = state.game_data->sheet_store.Sheet(0);
  const std::vector<uint8_t> original(pixels.begin(), pixels.end());
  const auto modified = state.modified_sheets;
  const auto undo_size = graphics->undo_manager().UndoStackSize();
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  EXPECT_TRUE(manager_->session_coordinator()->IsSessionModified(
      manager_->GetCurrentSessionIndex()));
  const auto direct = graphics->Save();
  EXPECT_TRUE(absl::IsFailedPrecondition(direct)) << direct;
  const auto transaction = graphics->BeginSaveTransaction();
  EXPECT_TRUE(absl::IsFailedPrecondition(transaction)) << transaction;
  if (transaction.ok())
    graphics->RollbackSaveTransaction();

  manager_->SwitchToEditor(EditorType::kDungeon, true);
  for (const bool save_sheets : {false, true}) {
    core::FeatureFlags::get().kSaveGraphicsSheet = save_sheets;
    const auto destination =
        fixture.root / (save_sheets ? "enabled.sfc" : "disabled.sfc");
    const auto saved = manager_->SaveRomAs(destination.string());
    EXPECT_TRUE(absl::IsFailedPrecondition(saved)) << saved;
    EXPECT_FALSE(std::filesystem::exists(destination));
    EXPECT_EQ(manager_->GetCurrentRom()->filename(), fixture.rom.string());
    EXPECT_EQ(manager_->GetCurrentRom()->vector(), before);
    EXPECT_EQ(state.game_data->sheet_store.Sheet(0),
              absl::MakeConstSpan(original));
    EXPECT_EQ(state.modified_sheets, modified);
    EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_size);
    EXPECT_TRUE(state.selection.is_floating);
    EXPECT_EQ(state.selection.pixel_data, (std::vector<uint8_t>{1, 2, 3, 4}));
  }
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       FloatingGraphicsPasteCancelCommitSaveAsReopens) {
  const auto fixture = CopyProject("yaze-floating-paste-commit");
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().kSaveGraphicsSheet);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(graphics, nullptr);
  graphics->SelectSheet(0);
  auto& state = AuthoringSaveWorkflowTestPeer::GraphicsState(*graphics);
  ASSERT_NE(state.game_data, nullptr);
  ASSERT_TRUE(state.game_data->sheet_store.HasSheet(0));
  ASSERT_TRUE(state.modified_sheets.empty());
  const auto source_sheet = state.game_data->sheet_store.Sheet(0);
  const std::vector<uint8_t> before(source_sheet.begin(), source_sheet.end());
  constexpr int kX = 8;
  constexpr int kY = 8;
  const uint8_t color = before[kY * 128 + kX] == 1 ? 2 : 1;
  const std::vector<uint8_t> payload(4, color);
  const SheetColors colors =
      AuthoringSaveWorkflowTestPeer::GraphicsSheetColors(*graphics);
  auto png = EncodeClipboardPng(payload, 2, 2, colors);
  ASSERT_OK(png.status());
  auto mapped = MapClipboardPng(*png, colors);
  ASSERT_OK(mapped.status());
  ASSERT_EQ(mapped->indices, payload);
  ASSERT_EQ(mapped->kept, 4);
  auto expected = before;
  for (int dy = 0; dy < 2; ++dy)
    for (int dx = 0; dx < 2; ++dx)
      expected[(kY + dy) * 128 + kX + dx] = color;
  ASSERT_NE(expected, before);
  const auto seed_float = [&] {
    state.selection.pixel_data = mapped->indices;
    state.selection.x = kX;
    state.selection.y = kY;
    state.selection.width = mapped->width;
    state.selection.height = mapped->height;
    state.selection.is_active = true;
    state.selection.is_floating = true;
  };
  seed_float();

  auto& io = ImGui::GetIO();
  io.ConfigInputTrickleEventQueue = false;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  const auto frame = [&] {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(900, 650), ImGuiCond_Always);
    ImGui::SetNextWindowFocus();
    ImGui::Begin("FloatingPasteGraphicsHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    AuthoringSaveWorkflowTestPeer::DrawGraphics(*graphics);
    ImGui::End();
    ImGui::Render();
  };
  const auto key = [&](ImGuiKey code) {
    io.AddKeyEvent(code, true);
    frame();
    io.AddKeyEvent(code, false);
    frame();
  };
  frame();
  frame();
  ASSERT_TRUE(state.selection.is_floating);
  const auto filename = manager_->GetCurrentRom()->filename();
  const auto rom_before = manager_->GetCurrentRom()->vector();
  const size_t undo_before = graphics->undo_manager().UndoStackSize();
  const auto cancelled_output = fixture.root / "floating-refused.sfc";
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  const auto refused = manager_->SaveRomAs(cancelled_output.string());
  EXPECT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_FALSE(std::filesystem::exists(cancelled_output));
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), filename);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0), absl::MakeConstSpan(before));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_before);
  ASSERT_TRUE(state.selection.is_floating);

  manager_->CloseRom();
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->CancelPendingUnsavedSessionAction();
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), filename);
  EXPECT_TRUE(state.selection.is_floating);

  key(ImGuiKey_Escape);
  EXPECT_FALSE(state.selection.is_floating);
  EXPECT_FALSE(graphics->HasPendingGraphicsChanges());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0), absl::MakeConstSpan(before));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_before);
  seed_float();
  frame();
  key(ImGuiKey_Enter);
  EXPECT_FALSE(state.selection.is_floating);
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0),
            absl::MakeConstSpan(expected));
  EXPECT_EQ(graphics->undo_manager().UndoStackSize(), undo_before + 1);
  EXPECT_TRUE(graphics->HasPendingGraphicsChanges());
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), rom_before);
  ASSERT_OK(graphics->Undo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0), absl::MakeConstSpan(before));
  ASSERT_OK(graphics->Redo());
  EXPECT_EQ(state.game_data->sheet_store.Sheet(0),
            absl::MakeConstSpan(expected));

  const auto destination = fixture.root / "floating-committed.sfc";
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
  ASSERT_NE(reopened_graphics, nullptr);
  const auto reopened_sheet =
      AuthoringSaveWorkflowTestPeer::GraphicsState(*reopened_graphics)
          .game_data->sheet_store.Sheet(0);
  EXPECT_EQ(std::vector<uint8_t>(reopened_sheet.begin(), reopened_sheet.end()),
            expected);
  reopened.reset();
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       OverworldPaletteUndoRedoSaveAsReopensOnFreshEditor) {
  const auto fixture = CopyProject("yaze_ow_authoring_save");
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldMaps);
  ASSERT_TRUE(core::FeatureFlags::get().overworld.kSaveOverworldProperties);

  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* overworld =
      manager_->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  ASSERT_NE(overworld, nullptr);
  const auto* map = overworld->overworld().overworld_map(kOverworldMap);
  ASSERT_NE(map, nullptr);
  const int parent = map->parent() == 0xFF ? kOverworldMap : map->parent();
  const auto* edited_map = overworld->overworld().overworld_map(parent);
  ASSERT_NE(edited_map, nullptr);
  const int original_palette = edited_map->area_palette();
  const int original_graphics = edited_map->area_graphics();
  const int edited_palette = original_palette == 0x21 ? 0x22 : 0x21;
  const auto profile_before =
      zelda3::DetectOverworldRomProfile(*manager_->GetCurrentRom());
  ASSERT_TRUE(profile_before.has_expanded_tile16);
  ASSERT_TRUE(profile_before.has_expanded_tile32);

  ASSERT_OK(AuthoringSaveWorkflowTestPeer::EditAreaPalette(
      *overworld, kOverworldMap, edited_palette));
  EXPECT_EQ(overworld->overworld().overworld_map(parent)->area_palette(),
            edited_palette);
  ASSERT_OK(overworld->Undo());
  EXPECT_EQ(overworld->overworld().overworld_map(parent)->area_palette(),
            original_palette);
  ASSERT_OK(overworld->Redo());
  EXPECT_EQ(overworld->overworld().overworld_map(parent)->area_palette(),
            edited_palette);
  EXPECT_EQ(overworld->overworld().overworld_map(parent)->area_graphics(),
            original_graphics);

  const auto destination = fixture.root / "overworld-authoring.sfc";
  const auto blocked = manager_->SaveRomAs(destination.string());
  if (!blocked.ok()) {
    std::string conflicts;
    const auto& pending = manager_->pending_write_conflicts();
    const size_t shown = std::min<size_t>(pending.size(), 40);
    for (size_t i = 0; i < shown; ++i) {
      absl::StrAppend(
          &conflicts,
          absl::StrFormat("%06x %s\n", pending[i].address, pending[i].module));
    }
    FAIL() << blocked << "\nconflicts=" << pending.size() << "\n" << conflicts;
  }
  auto* project = manager_->GetCurrentProject();

  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), destination.string());

  const auto source_bytes = ReadFile(fixture.rom);
  const auto saved_bytes = ReadFile(destination);
  ExpectProtectedRegionsMatch(source_bytes, saved_bytes,
                              project->hack_manifest.protected_regions());
  ExpectRangeEqual(source_bytes, saved_bytes, zelda3::kAreaGfxIdPtr, 64,
                   "area graphics");
  ExpectRangeEqual(source_bytes, saved_bytes, zelda3::kMap16TilesExpanded,
                   zelda3::NumberOfMap16Ex * 8, "expanded tile16");
  ExpectRangeEqual(source_bytes, saved_bytes, zelda3::kMap32TileTRExpanded,
                   zelda3::kMap32TileCountExpanded, "expanded tile32 TR");
  ExpectRangeEqual(source_bytes, saved_bytes, zelda3::kMap32TileBLExpanded,
                   zelda3::kMap32TileCountExpanded, "expanded tile32 BL");
  ExpectRangeEqual(source_bytes, saved_bytes, zelda3::kMap32TileBRExpanded,
                   zelda3::kMap32TileCountExpanded, "expanded tile32 BR");
  const int palette_address = zelda3::kOverworldPalettesScreenToSetNew + parent;
  ASSERT_LT(static_cast<size_t>(palette_address), saved_bytes.size());
  EXPECT_EQ(saved_bytes[palette_address], static_cast<uint8_t>(edited_palette));
  EXPECT_NE(saved_bytes[palette_address], source_bytes[palette_address]);
  const auto saved_profile =
      zelda3::DetectOverworldRomProfile(*manager_->GetCurrentRom());
  EXPECT_TRUE(saved_profile.has_expanded_tile16);
  EXPECT_TRUE(saved_profile.has_expanded_tile32);
  EXPECT_EQ(saved_profile.has_tail_map_expansion,
            profile_before.has_tail_map_expansion);

  manager_.reset();
  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  ASSERT_OK(reopened->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  auto* reopened_overworld =
      reopened->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
          EditorType::kOverworld);
  ASSERT_NE(reopened_overworld, nullptr);
  const auto* reopened_map =
      reopened_overworld->overworld().overworld_map(parent);
  ASSERT_NE(reopened_map, nullptr);
  EXPECT_EQ(reopened_map->area_palette(), edited_palette);
  EXPECT_EQ(reopened_map->area_graphics(), original_graphics);
  const auto reopened_profile =
      zelda3::DetectOverworldRomProfile(*reopened->GetCurrentRom());
  EXPECT_TRUE(reopened_profile.has_expanded_tile16);
  EXPECT_TRUE(reopened_profile.has_expanded_tile32);
  reopened.reset();
}

TEST_F(AuthoringSaveWorkflowTest, SourceOnlyTrackBuildExplainsPublishRecovery) {
  QualifyMinecartBuildRecovery(false);
}

TEST_F(AuthoringSaveWorkflowTest,
       PairedCartBuildExplainsPublishAndSaveRecovery) {
  QualifyMinecartBuildRecovery(true);
}

void authoring_save_workflow_test_support::AuthoringSaveWorkflowTest::
    QualifyMinecartBuildRecovery(bool move_cart) {
  const auto fixture = CopyProject("yaze-track-build-recovery");
  const auto source = fixture.root / "Sprites/Objects/data/minecart_tracks.asm";
  std::filesystem::create_directories(source.parent_path());
  std::filesystem::copy_file(kSharedTrackSource, source);
  const auto assets = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/Objects/Data";
  ASSERT_TRUE(std::filesystem::is_directory(assets));
  for (const auto& entry : std::filesystem::directory_iterator(assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin") {
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
    }
  }
  const auto marker = fixture.root / "build.marker";
  const auto project_bytes = ReadFile(fixture.project);
  std::string project_text(project_bytes.begin(), project_bytes.end());
  // A marker qualifies command admission, not assembly or playable output.
  ReplaceAssignment(&project_text, "build_script", "echo built > build.marker");
  {
    std::ofstream output(fixture.project);
    output << project_text;
  }
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  auto panel_or = AuthoringSaveWorkflowTestPeer::MinecartPanel(*dungeon);
  ASSERT_OK(panel_or.status());
  auto* panel = *panel_or;
  ASSERT_OK(panel->ReloadTracks());
  constexpr int kRoom = 0x89;
  constexpr int kTrack = 10;
  if (move_cart) {
    dungeon->add_room(kRoom);
    dungeon->rooms()[kRoom].EnsureSpritesLoaded();
  }
  const auto before = panel->GetTracks().at(kTrack);
  auto after = before;
  after.start_x = 0x1380;
  after.start_y = 0x1080;
  const bool originally_dirty = manager_->GetCurrentRom()->dirty();
  if (move_cart) {
    ASSERT_OK(panel->MoveCartStart(before, after));
  } else {
    ASSERT_OK(panel->UpdateTrack(kTrack, after));
    EXPECT_EQ(manager_->GetCurrentRom()->dirty(), originally_dirty);
    EXPECT_EQ(dungeon->PendingRoomCount(), 0);
  }
  ASSERT_TRUE(panel->HasUnpublishedChanges());
  const auto model = manager_->GetCurrentRom()->vector();
  const auto disk = ReadFile(fixture.rom);
  const auto published = ReadFile(source);
  const auto descriptor = ReadFile(fixture.project);
  const auto undo_count = dungeon->undo_manager().UndoStackSize();
  const auto redo_count = dungeon->undo_manager().RedoStackSize();
  const auto refused = manager_->BuildCurrentProject();
  ASSERT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
  EXPECT_NE(refused.message().find("Publish Tracks"), absl::string_view::npos);
  manager_->QueueBuildCurrentProject();
  const auto queued = ContentRegistry::Context::build_workflow_status();
  EXPECT_EQ(queued.summary, "Build unavailable");
  EXPECT_EQ(queued.detail, refused.message());
  EXPECT_FALSE(std::filesystem::exists(marker));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), model);
  EXPECT_EQ(ReadFile(fixture.rom), disk);
  EXPECT_EQ(ReadFile(source), published);
  EXPECT_EQ(ReadFile(fixture.project), descriptor);
  EXPECT_EQ(panel->GetTracks().at(kTrack), after);
  EXPECT_EQ(dungeon->undo_manager().UndoStackSize(), undo_count);
  EXPECT_EQ(dungeon->undo_manager().RedoStackSize(), redo_count);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(panel->GetTracks().at(kTrack), before);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(panel->GetTracks().at(kTrack), after);

  ASSERT_OK(panel->SaveTracks());
  ASSERT_FALSE(panel->HasUnpublishedChanges());
  EXPECT_NE(ReadFile(source), published);
  if (move_cart) {
    const auto needs_save = manager_->BuildCurrentProject();
    ASSERT_TRUE(absl::IsFailedPrecondition(needs_save)) << needs_save;
    EXPECT_NE(needs_save.message().find("Save project and ROM changes"),
              absl::string_view::npos);
    EXPECT_EQ(needs_save.message().find("Publish Tracks"),
              absl::string_view::npos);
    EXPECT_FALSE(std::filesystem::exists(marker));
  }
  ASSERT_OK(manager_->SaveRom());
  ASSERT_OK(manager_->BuildCurrentProject());
  EXPECT_TRUE(std::filesystem::exists(marker));
  const auto saved_source = ReadFile(source);
  manager_.reset();
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  panel_or = AuthoringSaveWorkflowTestPeer::MinecartPanel(*dungeon);
  ASSERT_OK(panel_or.status());
  panel = *panel_or;
  ASSERT_OK(panel->ReloadTracks());
  EXPECT_EQ(panel->GetTracks().at(kTrack), after);
  EXPECT_FALSE(panel->HasUnpublishedChanges());
  EXPECT_EQ(ReadFile(source), saved_source);
  if (move_cart) {
    auto room = zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kRoom);
    room.EnsureSpritesLoaded();
    EXPECT_EQ(std::count_if(room.GetSprites().begin(), room.GetSprites().end(),
                            [](const auto& sprite) {
                              return !sprite.deleted() && sprite.id() == 0xA3 &&
                                     sprite.subtype() == kTrack &&
                                     sprite.x() == 24 && sprite.y() == 8;
                            }),
              1);
  }
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       MinecartStartUndoPublishSaveAsReopensOnFreshEditor) {
  if (!std::filesystem::exists(kSharedTrackSource)) {
    GTEST_SKIP() << "Oracle minecart source fixture is not available";
  }
  constexpr int kRoom = 0x89;
  constexpr int kTrack = 10;
  const auto fixture = CopyProject("yaze_oracle_minecart_save");
  const auto source_path =
      fixture.root / "Sprites/Objects/data/minecart_tracks.asm";
  std::filesystem::create_directories(source_path.parent_path());
  std::filesystem::copy_file(kSharedTrackSource, source_path);
  // The room and connected overview render the project's existing rail art.
  // Copy those inputs too; missing assets must not masquerade as a canvas test.
  const auto object_assets =
      std::filesystem::path(kSharedProject).parent_path() /
      "Dungeons/Objects/Data";
  ASSERT_TRUE(std::filesystem::is_directory(object_assets));
  for (const auto& entry : std::filesystem::directory_iterator(object_assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin") {
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
    }
  }
  const auto shared_source_hash = util::ComputeFileSha1Hex(kSharedTrackSource);
  const auto source_before = ReadFile(source_path);
  const auto rom_before = ReadFile(fixture.rom);
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().dungeon.kSaveSprites);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto panel_or = AuthoringSaveWorkflowTestPeer::MinecartPanel(*dungeon);
  ASSERT_OK(panel_or.status());
  auto* panel = *panel_or;
  ASSERT_TRUE(panel->ResolveTrackSourcePath().ok());
  EXPECT_EQ(*panel->ResolveTrackSourcePath(),
            std::filesystem::weakly_canonical(source_path));

  auto loaded = zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kRoom);
  ASSERT_TRUE(loaded.IsLoaded());
  dungeon->rooms()[kRoom] = std::move(loaded);
  auto& room = dungeon->rooms()[kRoom];
  room.EnsureSpritesLoaded();
  const auto original_holewarp = room.holewarp();
  const int edited_holewarp = original_holewarp == 9 ? 10 : 9;
  ASSERT_OK(dungeon->EditRoomMetadataBatch(
      {{kRoom, {RoomMetadataField::kHolewarp, edited_holewarp}}}));
  const auto collision_before = room.custom_collision().tiles;
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  ASSERT_NE(viewer, nullptr);
  // This fixture hosts a standalone canvas. Workbench view controls are
  // intentionally supplied by its shared toolbar, not by this canvas.
  viewer->SetHeaderVisible(true);
  viewer->SetHeaderHiddenMetadataHudVisible(false);
  viewer->canvas().set_global_scale(1.25f);
  viewer->canvas().set_scrolling(ImVec2(-24, -40));
  auto& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGuiID tracks_toggle = 0;
  auto frame = [&](bool connected = false) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1100, 690), ImGuiCond_Always);
    ImGui::Begin("MinecartAuthoringCanvas", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize);
    tracks_toggle = ImGui::GetID("Tracks##canvas_tracks");
    if (connected) {
      viewer->DrawConnectedRoomMatrix(kRoom);
    } else {
      viewer->DrawDungeonCanvas(kRoom);
    }
    ImGui::End();
    ImGui::Render();
  };
  frame();
  frame();
  viewer->object_interaction().mode_manager().SetMode(
      InteractionMode::PaintCollision);
  // Reach the production Tracks control with real keyboard navigation. The
  // inspector has not been opened; enabling the canvas must load its source.
  for (int step = 0;
       step < 30 && ImGui::GetCurrentContext()->NavId != tracks_toggle;
       ++step) {
    io.AddKeyEvent(ImGuiKey_Tab, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Tab, false);
    frame();
  }
  ASSERT_EQ(ImGui::GetCurrentContext()->NavId, tracks_toggle);
  io.AddKeyEvent(ImGuiKey_Space, true);
  frame();
  io.AddKeyEvent(ImGuiKey_Space, false);
  frame();
  ASSERT_TRUE(panel->canvas_editing());
  EXPECT_TRUE(viewer->object_interaction().mode_manager().IsSelectMode());
  const auto before = panel->GetTracks().at(kTrack);
  ASSERT_EQ(before.room_id, kRoom);
  ASSERT_EQ(before.start_x, 0x1270);
  ASSERT_EQ(before.start_y, 0x1110);
  ASSERT_TRUE(room.has_custom_collision());
  EXPECT_EQ(room.custom_collision().tiles[34 * 64 + 14], 0xB8);
  EXPECT_EQ(room.custom_collision().tiles[16 * 64 + 48], 0xB7);
  const auto matching_cart = [&room](int x, int y) {
    return std::count_if(room.GetSprites().begin(), room.GetSprites().end(),
                         [=](const zelda3::Sprite& sprite) {
                           return !sprite.deleted() && sprite.id() == 0xA3 &&
                                  sprite.subtype() == kTrack &&
                                  sprite.layer() == 0 && sprite.x() == x &&
                                  sprite.y() == y;
                         });
  };
  ASSERT_EQ(matching_cart(7, 17), 1);
  ASSERT_EQ(matching_cart(24, 8), 0);
  auto after = before;
  after.start_x = 0x1380;
  after.start_y = 0x1080;
  auto point = [&](int x, int y) {
    const auto& canvas = viewer->canvas();
    const auto origin = canvas.zero_point();
    const auto scroll = canvas.scrolling();
    io.AddMousePosEvent(origin.x + scroll.x + (x + 8) * canvas.global_scale(),
                        origin.y + scroll.y + (y + 8) * canvas.global_scale());
    frame();
  };
  point(112, 272);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  EXPECT_EQ(panel->selected_track(), kTrack);
  point(384, 128);
  EXPECT_EQ(panel->GetTracks().at(kTrack), before);
  EXPECT_EQ(matching_cart(7, 17), 1);
  frame(/*connected=*/true);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame();
  EXPECT_EQ(panel->GetTracks().at(kTrack), before);
  EXPECT_EQ(matching_cart(7, 17), 1);
  // Settle the returning viewport before projecting the next pointer target.
  frame();
  point(112, 272);
  const auto& start_canvas = viewer->canvas();
  const auto start_origin = start_canvas.zero_point();
  const auto start_scroll = start_canvas.scrolling();
  const float start_scale = start_canvas.global_scale();
  ASSERT_GT(start_scale, 0.0f);
  ASSERT_TRUE(start_canvas.IsMouseHovering());
  ASSERT_NEAR((io.MousePos.x - start_origin.x - start_scroll.x) / start_scale,
              120.0f, 1.0f);
  ASSERT_NEAR((io.MousePos.y - start_origin.y - start_scroll.y) / start_scale,
              280.0f, 1.0f);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  point(384, 128);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame();
  EXPECT_EQ(room.custom_collision().tiles, collision_before);
  EXPECT_EQ(panel->GetTracks().at(kTrack), after);
  EXPECT_EQ(matching_cart(24, 8), 1);
  ASSERT_TRUE(dungeon->CanUndo());
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(panel->GetTracks().at(kTrack), before);
  EXPECT_EQ(matching_cart(7, 17), 1);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(panel->GetTracks().at(kTrack), after);
  EXPECT_EQ(matching_cart(24, 8), 1);
  EXPECT_EQ(ReadFile(source_path), source_before);
  ASSERT_OK(panel->SaveTracks());
  const auto published = ReadFile(source_path);
  EXPECT_NE(published, source_before);
  const auto parsed = MinecartTrackSourceDocument::Parse(
      std::string(published.begin(), published.end()));
  ASSERT_OK(parsed.status());
  EXPECT_EQ(parsed->tracks().at(kTrack), after);

  // Reloading the just-published source must preserve paired Undo and access
  // to the earlier room edit. Undo changes drafts, never the published file.
  ASSERT_OK(panel->ReloadTracks());
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, 0x98);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(panel->GetTracks().at(kTrack), before);
  EXPECT_EQ(matching_cart(7, 17), 1);
  EXPECT_TRUE(panel->HasUnpublishedChanges());
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.holewarp(), original_holewarp);
  EXPECT_EQ(ReadFile(source_path), published);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.holewarp(), edited_holewarp);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(panel->GetTracks().at(kTrack), after);
  EXPECT_EQ(matching_cart(24, 8), 1);
  EXPECT_FALSE(panel->HasUnpublishedChanges());
  EXPECT_EQ(ReadFile(source_path), published);

  const auto destination = fixture.root / "minecart-authoring.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedTrackSource), shared_source_hash);
  ExpectProtectedRegionsMatch(
      rom_before, ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());

  manager_.reset();
  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  auto reopened_room =
      zelda3::LoadRoomFromRom(reopened->GetCurrentRom(), kRoom);
  ASSERT_TRUE(reopened_room.IsLoaded());
  reopened_room.EnsureSpritesLoaded();
  EXPECT_EQ(reopened_room.holewarp(), edited_holewarp);
  EXPECT_EQ(std::count_if(reopened_room.GetSprites().begin(),
                          reopened_room.GetSprites().end(),
                          [](const zelda3::Sprite& sprite) {
                            return !sprite.deleted() && sprite.id() == 0xA3 &&
                                   sprite.subtype() == kTrack &&
                                   sprite.layer() == 0 && sprite.x() == 24 &&
                                   sprite.y() == 8;
                          }),
            1);
  EXPECT_EQ(std::count_if(reopened_room.GetSprites().begin(),
                          reopened_room.GetSprites().end(),
                          [](const zelda3::Sprite& sprite) {
                            return !sprite.deleted() && sprite.id() == 0xA3 &&
                                   sprite.subtype() == kTrack &&
                                   sprite.layer() == 0 && sprite.x() == 7 &&
                                   sprite.y() == 17;
                          }),
            0);
  EXPECT_EQ(ReadFile(source_path), published);
}

TEST_F(AuthoringSaveWorkflowTest, RailPaletteStampUndoSaveAsReopens) {
  constexpr int kRoom = 0x89;
  const auto fixture = CopyProject("yaze_rail_canvas_save");
  const auto source_path =
      fixture.root / "Sprites/Objects/data/minecart_tracks.asm";
  std::filesystem::create_directories(source_path.parent_path());
  std::filesystem::copy_file(kSharedTrackSource, source_path);
  const auto assets = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/Objects/Data";
  for (const auto& entry : std::filesystem::directory_iterator(assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin")
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
  }
  const auto rom_before = ReadFile(fixture.rom);
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto panel_or = AuthoringSaveWorkflowTestPeer::MinecartPanel(*dungeon);
  ASSERT_OK(panel_or.status());
  auto* panel = *panel_or;
  auto& room = dungeon->rooms()[kRoom];
  room = zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kRoom);
  room.EnsureObjectsLoaded();
  const auto collision_before = room.custom_collision();
  ASSERT_EQ(collision_before.tiles[16 * 64 + 48], 0xB7);
  ASSERT_EQ(collision_before.tiles[18 * 64 + 48], 0);
  const size_t object_count = room.GetTileObjects().size();
  AuthoringSaveWorkflowTestPeer::ActivateDungeonRoom(*dungeon, kRoom);
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kRoom);
  ASSERT_NE(viewer, nullptr);
  viewer->SetHeaderVisible(false);
  viewer->SetHeaderHiddenMetadataHudVisible(false);
  viewer->canvas().set_global_scale(1.25f);
  viewer->canvas().set_scrolling(ImVec2(-24, -40));
  auto& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGuiID art_id = 0, stamp_id = 0;
  auto frame = [&](bool focus_tools = false) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 20), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(300, 690), ImGuiCond_Always);
    if (focus_tools)
      ImGui::SetNextWindowFocus();
    ImGui::Begin("RailTools", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushID("MinecartRailPalette");
    art_id = ImGui::GetID("##Rail0");
    ImGui::PopID();
    stamp_id = ImGui::GetID("Stamp rail behavior");
    panel->DrawRailTools();
    ImGui::End();
    ImGui::SetNextWindowPos(ImVec2(320, 20), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(900, 690), ImGuiCond_Always);
    ImGui::Begin("RailCanvas", nullptr, ImGuiWindowFlags_NoSavedSettings);
    viewer->DrawDungeonCanvas(kRoom);
    ImGui::End();
    ImGui::Render();
  };
  frame();
  frame(true);
  auto activate = [&](ImGuiID id) {
    frame(true);
    for (int step = 0; step < 45 && ImGui::GetCurrentContext()->NavId != id;
         ++step) {
      io.AddKeyEvent(ImGuiKey_Tab, true);
      frame();
      io.AddKeyEvent(ImGuiKey_Tab, false);
      frame();
    }
    ASSERT_EQ(ImGui::GetCurrentContext()->NavId, id);
    io.AddKeyEvent(ImGuiKey_Space, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Space, false);
    frame();
  };
  auto point = [&](int x, int y) {
    const auto& canvas = viewer->canvas();
    io.AddMousePosEvent(canvas.zero_point().x + canvas.scrolling().x +
                            (x * 8 + 1) * canvas.global_scale(),
                        canvas.zero_point().y + canvas.scrolling().y +
                            (y * 8 + 1) * canvas.global_scale());
    frame();
  };
  auto click = [&]() {
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
  };
  activate(art_id);
  point(36, 10);
  EXPECT_EQ(room.GetTileObjects().size(), object_count);  // Ghost only.
  click();
  ASSERT_EQ(room.GetTileObjects().size(), object_count + 1);
  const auto placed = room.GetTileObjects().back();
  EXPECT_EQ(placed.id_, 0x31);
  EXPECT_EQ(placed.size_, 0);
  EXPECT_EQ(placed.x_, 36);
  EXPECT_EQ(placed.y_, 10);
  EXPECT_EQ(room.custom_collision().tiles, collision_before.tiles);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetTileObjects().size(), object_count);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.GetTileObjects().size(), object_count + 1);

  activate(stamp_id);
  ASSERT_TRUE(panel->collision_stamping());
  point(48, 18);
  EXPECT_EQ(room.custom_collision().tiles,
            collision_before.tiles);  // Hover only.
  click();
  auto expected = collision_before;
  for (int y = 18; y < 20; ++y)
    for (int x = 48; x < 50; ++x)
      expected.tiles[y * 64 + x] = 0xB1;
  EXPECT_EQ(room.custom_collision().tiles, expected.tiles);
  EXPECT_EQ(room.GetTileObjects().size(),
            object_count + 1);  // No stray object.
  point(48, 16);
  click();  // Refuse overwriting the neighboring stop.
  EXPECT_EQ(room.custom_collision().tiles, expected.tiles);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.custom_collision().tiles, collision_before.tiles);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.custom_collision().tiles, expected.tiles);
  io.AddKeyEvent(ImGuiKey_Escape, true);
  frame();
  io.AddKeyEvent(ImGuiKey_Escape, false);
  frame();
  EXPECT_FALSE(panel->collision_stamping());

  // Normal Oracle builds validate the tracked JSON against the edited ROM.
  const auto collision_source_before =
      ReadFile(fixture.root / "custom_collision.json");
  ASSERT_OK(manager_->SaveRom());
  const auto collision_source_after =
      ReadFile(fixture.root / "custom_collision.json");
  EXPECT_NE(collision_source_after, collision_source_before);
  const auto canonical =
      zelda3::DumpCustomCollisionSourceFromRom(manager_->GetCurrentRom());
  ASSERT_OK(canonical.status());
  EXPECT_EQ(
      std::string(collision_source_after.begin(), collision_source_after.end()),
      *canonical);
  const auto authored_hash = util::ComputeFileSha1Hex(fixture.rom.string());
  EXPECT_NE(authored_hash, fixture.source_hash);
  const auto destination = fixture.root / "rails-authored.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ExpectProtectedRegionsMatch(
      rom_before, ReadFile(destination),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()), authored_hash);
  EXPECT_EQ(ReadFile(fixture.root / "custom_collision.json"),
            collision_source_after);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  manager_.reset();
  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  auto fresh = zelda3::LoadRoomFromRom(reopened->GetCurrentRom(), kRoom);
  fresh.EnsureObjectsLoaded();
  EXPECT_EQ(fresh.custom_collision().tiles, expected.tiles);
  ASSERT_EQ(fresh.GetTileObjects().size(), object_count + 1);
  const auto saved = fresh.GetTileObjects().back();
  EXPECT_EQ(saved.id_, placed.id_);
  EXPECT_EQ(saved.size_, placed.size_);
  EXPECT_EQ(saved.x_, placed.x_);
  EXPECT_EQ(saved.y_, placed.y_);
}

TEST_F(AuthoringSaveWorkflowTest,
       SelectedEntranceKeepsOracleWallFamilyAcrossRoomNavigation) {
  const auto custom_state = zelda3::CustomObjectManager::Get().SnapshotState();
  absl::Cleanup restore_custom_state = [&] {
    manager_.reset();
    zelda3::CustomObjectManager::Get().RestoreState(custom_state);
  };
  const auto fixture = CopyProject("yaze_entrance_preview");
  const auto assets = std::filesystem::path(kSharedProject).parent_path() /
                      "Dungeons/Objects/Data";
  ASSERT_TRUE(std::filesystem::is_directory(assets));
  for (const auto& entry : std::filesystem::directory_iterator(assets)) {
    if (entry.is_regular_file() && entry.path().extension() == ".bin")
      std::filesystem::copy_file(entry.path(),
                                 fixture.root / entry.path().filename());
  }
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto* data = dungeon->game_data();
  ASSERT_NE(data, nullptr);
  const auto bytes = manager_->GetCurrentRom()->vector();
  ASSERT_OK(manager_->GetCurrentProject()->hack_manifest.LoadProjectRegistry(
      std::filesystem::path(kSharedProject).parent_path().string()));
  // Auto resolves project membership immediately, including a direct jump to
  // an interior room. Preview changes must not navigate to the entrance room.
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, 0x89);
  EXPECT_EQ(dungeon->current_room_id(), 0x89);
  auto* automatic_viewer =
      AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, 0x89);
  ASSERT_NE(automatic_viewer, nullptr);
  EXPECT_EQ(automatic_viewer->current_entrance_blockset(), 4);
  auto& automatic_room = dungeon->rooms()[0x89];
  automatic_room.PrepareForRender();
  EXPECT_EQ(automatic_room.blocks()[2], data->main_blockset_ids[4][2]);
  AuthoringSaveWorkflowTestPeer::PreviewDungeonEntrance(
      *dungeon, zelda3::kNumDungeonSpawnPoints);
  EXPECT_EQ(dungeon->current_room_id(), 0x89);
  EXPECT_EQ(automatic_viewer->current_entrance_blockset(), 3);
  AuthoringSaveWorkflowTestPeer::PreviewDungeonEntrance(*dungeon, -1);
  EXPECT_EQ(dungeon->current_room_id(), 0x89);
  EXPECT_EQ(automatic_viewer->current_entrance_blockset(), 4);
  for (const auto [room_id, main] : {std::pair{0x90, 1}, std::pair{0x89, 4}}) {
    AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, room_id);
    EXPECT_EQ(AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, room_id)
                  ->current_entrance_blockset(),
              main);
  }
  // 00 and 06 isolate preview persistence; 29 and 2D also exercise Oracle's
  // relocated records, whose main sets differ from the stale vanilla tables.
  // Expected sheets come from the ROM group table reached by PC6237.
  for (const auto [entrance, main, wall_sheet] :
       {std::tuple{0x00, 0x03, 0x13}, std::tuple{0x06, 0x06, 0x12},
        std::tuple{0x29, 0x01, 0x15}, std::tuple{0x2D, 0x0D, 0x12},
        std::tuple{0x00, 0x03, 0x13}}) {
    AuthoringSaveWorkflowTestPeer::SelectDungeonEntrance(
        *dungeon, zelda3::kNumDungeonSpawnPoints + entrance);
    if (entrance == 0x29)
      EXPECT_EQ(dungeon->current_room_id(), 0x90);
    for (const int room_id : {0x089, 0x098, 0x005, 0x089}) {
      SCOPED_TRACE(
          absl::StrFormat("entrance %02X room %03X", entrance, room_id));
      AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, room_id);
      auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, room_id);
      ASSERT_NE(viewer, nullptr);
      auto& room = dungeon->rooms()[room_id];
      const auto header = room.CaptureMetadataSnapshot();
      const auto dirty = room.CaptureSaveDirtySnapshot();
      room.PrepareForRender();
      EXPECT_EQ(viewer->current_entrance_blockset(), main);
      EXPECT_EQ(room.render_entrance_blockset(), main);
      EXPECT_EQ(room.blocks()[2], wall_sheet);
      for (int slot = 3; slot <= 6; ++slot) {
        const auto override_sheet =
            data->room_blockset_ids[room.blockset()][slot - 3];
        EXPECT_EQ(room.blocks()[slot], override_sheet == 0
                                           ? data->main_blockset_ids[main][slot]
                                           : override_sheet);
      }
      EXPECT_EQ(room.CaptureMetadataSnapshot(), header);
      EXPECT_EQ(room.CaptureSaveDirtySnapshot().header, dirty.header);
      EXPECT_EQ(room.CaptureSaveDirtySnapshot().object_stream,
                dirty.object_stream);
    }
  }
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), bytes);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest, AssertedWallSourceRendersCompleteRooms) {
  const auto fixture = CopyProject("yaze-asserted-wall-render");
  const auto source_root = std::filesystem::path(kSharedProject).parent_path();
  const auto source = source_root / "Dungeons/house_walls.asm";
  const auto original_source = ReadFile(source);
  const auto patterns_path = fixture.root / "walls.asm";
  std::filesystem::copy_file(source, patterns_path);
  for (const auto& entry : std::filesystem::directory_iterator(
           source_root / "Dungeons/Objects/Data")) {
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
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  auto& custom = zelda3::CustomObjectManager::Get();
  const auto patterns = custom.GetTilePatterns();
  ASSERT_OK(patterns.status());
  ASSERT_NE(*patterns, nullptr);
  EXPECT_EQ((*patterns)->words.size(), 96u);

  // The guards are zero-byte directives. The same literal words without the
  // guards must render identically, including layout walls and room objects.
  const auto reference_path = fixture.root / "unguarded-walls.asm";
  {
    std::ifstream input(patterns_path);
    std::ofstream output(reference_path);
    for (std::string line; std::getline(input, line);) {
      if (line.find("assert pc()") == std::string::npos)
        output << line << '\n';
    }
  }
  const auto bytes = manager_->GetCurrentRom()->vector();
  const char* capture_path = std::getenv("YAZE_DUNGEON_RENDER_CAPTURE");
  for (int id : {0x05, 0x27, 0x38, 0x89, 0xE6}) {
    SCOPED_TRACE(absl::StrFormat("room $%03X", id));
    AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, id);
    auto& room = dungeon->rooms()[id];
    auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, id);
    ASSERT_NE(viewer, nullptr);
    RoomCompositeOutput output;
    auto& composite = output.Prepare(room, viewer->GetRoomLayerManager(id));
    const auto pixels = composite.vector();
    const auto& coverage = room.object_bg1_buffer().coverage_data();
    EXPECT_GT(std::count_if(coverage.begin(), coverage.end(),
                            [](uint8_t value) { return value != 0; }),
              256);
    if (capture_path && *capture_path) {
      std::filesystem::create_directories(capture_path);
      const auto path = std::filesystem::path(capture_path) /
                        absl::StrFormat("%03X-composite.bmp", id);
      ASSERT_EQ(SDL_SaveBMP(composite.surface(), path.string().c_str()), 0)
          << SDL_GetError();
    }
    custom.SetTilePatternsSource(reference_path.string());
    room.MarkGraphicsDirty();
    const auto& reference =
        output.Prepare(room, viewer->GetRoomLayerManager(id));
    EXPECT_EQ(reference.vector(), pixels);
    custom.SetTilePatternsSource(patterns_path.string());
  }
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), bytes);
  EXPECT_EQ(ReadFile(source), original_source);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest, OracleRoom038PreservesSubmergedDetails) {
  constexpr int kRoom = 0x38;
  const auto fixture = CopyProject("yaze-water-composite");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  ASSERT_OK(manager_->GetCurrentProject()->hack_manifest.LoadProjectRegistry(
      std::filesystem::path(kSharedProject).parent_path().string()));
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kRoom);
  auto& room = dungeon->rooms()[kRoom];
  room.PrepareForRender();
  ASSERT_EQ(room.layer2_mode(), 4);
  ASSERT_TRUE(room.GameLayerRegisters().UpperTilemapBlended());
  const auto bytes = manager_->GetCurrentRom()->vector();
  const auto dirty = room.CaptureSaveDirtySnapshot();
  const auto upper = room.bg1_buffer().bitmap().vector();
  const auto upper_objects = room.object_bg1_buffer().bitmap().vector();

  zelda3::RoomLayerManager layers;
  layers.ApplyLayerMerging(room.layer_merging());
  layers.ApplyRoomEffect(room.effect());
  layers.ApplyGameLayerRegisters(room.GameLayerRegisters());
  gfx::Bitmap output;
  room.RenderComposite(layers, output);
  ASSERT_FALSE(output.IsIndexed());
  const auto blended = output.ToRgba();
  layers.SetPriorityCompositing(false);
  room.RenderComposite(layers, output);
  EXPECT_EQ(output.ToRgba(), blended)
      << "Turning off tile priority must not disable water blending";
  layers.SetLayerVisible(zelda3::LayerType::BG1_Layout, false);
  layers.SetLayerVisible(zelda3::LayerType::BG1_Objects, false);
  room.RenderComposite(layers, output);
  const auto water_only = output.ToRgba();
  const auto& layout_mask = room.bg1_buffer().bg1_reveal_mask_data();
  const auto& object_mask = room.object_bg1_buffer().bg1_reveal_mask_data();
  int submerged_detail_pixels = 0;
  for (size_t i = 0; i < layout_mask.size(); ++i) {
    // These are precisely the water-covered pixels the legacy rectangular
    // masks erased. Require visible RGB differences, not just distinct indices.
    if ((layout_mask[i] | object_mask[i]) == 0)
      continue;
    if (!std::equal(blended.begin() + i * 4, blended.begin() + i * 4 + 3,
                    water_only.begin() + i * 4))
      ++submerged_detail_pixels;
  }
  EXPECT_GT(submerged_detail_pixels, 1024)
      << "Room 038's submerged architecture must survive its D9 water masks";
  EXPECT_EQ(room.bg1_buffer().bitmap().vector(), upper);
  EXPECT_EQ(room.object_bg1_buffer().bitmap().vector(), upper_objects);
  EXPECT_EQ(room.CaptureSaveDirtySnapshot().header, dirty.header);
  EXPECT_EQ(room.CaptureSaveDirtySnapshot().object_stream, dirty.object_stream);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), bytes);
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       MixedRoomEditsRequireEnabledScopesThenReopen) {
  const auto fixture = CopyProject("yaze-mixed-save-scope");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  constexpr int kRoom = 5;
  dungeon->add_room(kRoom);
  auto& room = dungeon->rooms()[kRoom];
  const auto original_floor = room.floor1();
  const auto original_destination = room.holewarp();
  const int floor = original_floor == 1 ? 2 : 1;
  const int destination = original_destination == 9 ? 10 : 9;
  ASSERT_OK(dungeon->EditRoomMetadataBatch({
      {kRoom, {RoomMetadataField::kFloor1, floor}},
      {kRoom, {RoomMetadataField::kHolewarp, destination}},
  }));
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.floor1(), original_floor);
  EXPECT_EQ(room.holewarp(), original_destination);
  ASSERT_OK(dungeon->Redo());
  ASSERT_TRUE(room.header_dirty());
  ASSERT_TRUE(room.object_stream_header_dirty());
  auto& flags = core::FeatureFlags::get().dungeon;
  flags.kSaveRoomHeaders = false;
  flags.kSaveObjects = false;
  const auto memory = manager_->GetCurrentRom()->vector();
  const auto project_bytes = ReadFile(fixture.project);
  const auto binding = manager_->GetCurrentRom()->filename();
  const auto history = dungeon->undo_manager().UndoStackSize();
  const auto loaded = dungeon->LoadedRoomCount();
  const auto target = fixture.root / "mixed-scope.sfc";
  {
    std::ofstream out(target, std::ios::binary);
    out << "existing destination";
  }
  const auto target_before = ReadFile(target);
  const auto blocked = manager_->SaveRomAs(target.string());
  ASSERT_TRUE(absl::IsFailedPrecondition(blocked)) << blocked;
  EXPECT_NE(blocked.message().find("Save Objects"), absl::string_view::npos);
  EXPECT_NE(blocked.message().find("Save Room Headers"),
            absl::string_view::npos);
  EXPECT_NE(blocked.message().find("File > Save Scope"),
            absl::string_view::npos);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory);
  EXPECT_EQ(ReadFile(target), target_before);
  EXPECT_EQ(ReadFile(fixture.project), project_bytes);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), binding);
  EXPECT_EQ(dungeon->undo_manager().UndoStackSize(), history);
  EXPECT_EQ(dungeon->LoadedRoomCount(), loaded);
  EXPECT_TRUE(absl::IsFailedPrecondition(manager_->SaveRom()));
  EXPECT_TRUE(absl::IsFailedPrecondition(dungeon->SaveRoom(kRoom)));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory);

  auto* popup = manager_->popup_manager();
  auto& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  popup->Show(PopupID::kSaveScope);
  auto frame = [&]() {
    ImGui::NewFrame();
    popup->DrawPopups();
    ImGui::Render();
  };
  frame();
  frame();
  auto* window = ImGui::FindWindowByName(PopupID::kSaveScope);
  ASSERT_NE(window, nullptr);
  for (const char* label : {"Save Objects", "Save Room Headers"}) {
    const auto checkbox = window->GetID(label);
    for (int i = 0; i < 100 && ImGui::GetCurrentContext()->NavId != checkbox;
         ++i) {
      io.AddKeyEvent(ImGuiKey_Tab, true);
      frame();
      io.AddKeyEvent(ImGuiKey_Tab, false);
      frame();
    }
    ASSERT_EQ(ImGui::GetCurrentContext()->NavId, checkbox) << label;
    io.AddKeyEvent(ImGuiKey_Space, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Space, false);
    frame();
  }
  ASSERT_TRUE(flags.kSaveObjects);
  ASSERT_TRUE(flags.kSaveRoomHeaders);
  popup->Hide(PopupID::kSaveScope);
  ASSERT_OK(manager_->SaveRomAs(target.string()));
  EXPECT_FALSE(room.header_dirty());
  EXPECT_FALSE(room.object_stream_header_dirty());
  auto fresh = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*fresh, &renderer_);
  fresh->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(fresh->OpenRomOrProject(target.string()));
  ASSERT_OK(fresh->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* reopened = fresh->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  reopened->add_room(kRoom);
  EXPECT_EQ(reopened->rooms()[kRoom].floor1(), floor);
  EXPECT_EQ(reopened->rooms()[kRoom].holewarp(), destination);
  ExpectProtectedRegionsMatch(
      ReadFile(fixture.rom), ReadFile(target),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
}

TEST_F(AuthoringSaveWorkflowTest,
       PotHandlerDisabledSaveRejectsThenScopeRetryReopens) {
  const auto fixture = CopyProject("yaze-pot-scope-retry");
  Open(fixture);
  ASSERT_FALSE(core::FeatureFlags::get().dungeon.kSavePotItems);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  std::vector<std::vector<zelda3::PotItem>> original;
  int selected = -1;
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
    zelda3::Room room(id, manager_->GetCurrentRom());
    room.LoadPotItems();
    original.push_back(room.GetPotItems());
    if (selected < 0 && !original.back().empty())
      selected = id;
  }
  ASSERT_GE(selected, 0);
  dungeon->add_room(selected);
  auto& room = dungeon->rooms()[selected];
  room.LoadPotItems();
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, selected);
  ASSERT_NE(viewer, nullptr);
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), selected);
  auto& handler =
      viewer->object_interaction().entity_coordinator().item_handler();
  const auto old_type = room.GetPotItems()[0].item;
  const uint8_t changed = old_type == 1 ? 2 : 1;
  ASSERT_TRUE(handler.MutateItemType(0, changed));
  ASSERT_TRUE(room.pot_items_dirty());
  ASSERT_TRUE(dungeon->CanUndo());
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.GetPotItems()[0].item, old_type);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(room.GetPotItems()[0].item, changed);
  const auto history = dungeon->undo_manager().UndoStackSize();
  const auto loaded = dungeon->LoadedRoomCount();
  ASSERT_LT(loaded, zelda3::kNumberOfRooms);
  const auto memory = manager_->GetCurrentRom()->vector();
  const auto project_bytes = ReadFile(fixture.project);
  const auto binding = manager_->GetCurrentRom()->filename();
  const auto target = fixture.root / "pot-scope.sfc";
  // Existing destination bytes must also survive a refused Save As.
  {
    std::ofstream out(target, std::ios::binary);
    out << "existing destination";
  }
  const auto target_before = ReadFile(target);
  const auto blocked = manager_->SaveRomAs(target.string());
  EXPECT_TRUE(absl::IsFailedPrecondition(blocked)) << blocked;
  EXPECT_NE(blocked.message().find("File > Save Scope"),
            absl::string_view::npos);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory);
  EXPECT_EQ(ReadFile(target), target_before);
  EXPECT_EQ(ReadFile(fixture.project), project_bytes);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), binding);
  EXPECT_EQ(dungeon->undo_manager().UndoStackSize(), history);
  EXPECT_TRUE(room.pot_items_dirty());
  EXPECT_EQ(dungeon->LoadedRoomCount(), loaded);
  EXPECT_TRUE(absl::IsFailedPrecondition(manager_->SaveRom()));
  EXPECT_TRUE(absl::IsFailedPrecondition(dungeon->SaveRoom(selected)));
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory);
  EXPECT_EQ(dungeon->undo_manager().UndoStackSize(), history);
  ASSERT_FALSE(HasFailure());

  // Reach the existing File > Save Scope checkbox using headless keyboard input.
  auto* popup = manager_->popup_manager();
  auto& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  popup->Show(PopupID::kSaveScope);
  auto frame = [&]() {
    ImGui::NewFrame();
    popup->DrawPopups();
    ImGui::Render();
  };
  frame();
  frame();
  auto* window = ImGui::FindWindowByName(PopupID::kSaveScope);
  ASSERT_NE(window, nullptr);
  const auto checkbox = window->GetID("Save Pot Items");
  for (int i = 0; i < 80 && ImGui::GetCurrentContext()->NavId != checkbox;
       ++i) {
    io.AddKeyEvent(ImGuiKey_Tab, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Tab, false);
    frame();
  }
  ASSERT_EQ(ImGui::GetCurrentContext()->NavId, checkbox);
  io.AddKeyEvent(ImGuiKey_Space, true);
  frame();
  io.AddKeyEvent(ImGuiKey_Space, false);
  frame();
  ASSERT_TRUE(core::FeatureFlags::get().dungeon.kSavePotItems);
  popup->Hide(PopupID::kSaveScope);
  ASSERT_OK(manager_->SaveRomAs(target.string()));
  EXPECT_FALSE(manager_->HasPendingPotItemSaveConfirmation());
  EXPECT_EQ(dungeon->LoadedRoomCount(), loaded);
  EXPECT_FALSE(room.pot_items_dirty());
  auto fresh = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*fresh, &renderer_);
  fresh->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(fresh->OpenRomOrProject(target.string()));
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
    zelda3::Room reread(id, fresh->GetCurrentRom());
    reread.LoadPotItems();
    const auto& actual = reread.GetPotItems();
    ASSERT_EQ(actual.size(), original[id].size()) << id;
    for (size_t j = 0; j < actual.size(); ++j) {
      EXPECT_EQ(actual[j].position, original[id][j].position) << id;
      EXPECT_EQ(actual[j].item,
                id == selected && j == 0 ? changed : original[id][j].item)
          << id;
    }
  }
  EXPECT_EQ(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);
  ExpectProtectedRegionsMatch(
      ReadFile(fixture.rom), ReadFile(target),
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  // Enabled Apply Room uses the same sparse serializer without a disk prompt.
  ASSERT_TRUE(handler.MutateItemType(0, old_type));
  ASSERT_OK(dungeon->SaveRoom(selected));
  EXPECT_FALSE(room.pot_items_dirty());
  zelda3::Room applied(selected, manager_->GetCurrentRom());
  applied.LoadPotItems();
  EXPECT_EQ(applied.GetPotItems()[0].item, old_type);
  EXPECT_EQ(dungeon->LoadedRoomCount(), loaded);
}

TEST_F(AuthoringSaveWorkflowTest,
       PotScopeEnabledWithoutEditsSavesWithoutLoadingRooms) {
  const auto fixture = CopyProject("yaze-pot-no-edits");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  const auto loaded = dungeon->LoadedRoomCount();
  core::FeatureFlags::get().dungeon.kSavePotItems = true;
  ASSERT_OK(manager_->SaveRomAs((fixture.root / "unchanged.sfc").string()));
  EXPECT_FALSE(manager_->HasPendingPotItemSaveConfirmation());
  EXPECT_EQ(dungeon->LoadedRoomCount(), loaded);
}

TEST_F(AuthoringSaveWorkflowTest,
       DungeonObjectUndoRedoSaveReopensOnFreshEditor) {
  const auto fixture = CopyProject("yaze_dungeon_authoring_save");
  Open(fixture);
  ASSERT_TRUE(core::FeatureFlags::get().dungeon.kSaveObjects);
  ASSERT_FALSE(core::FeatureFlags::get().dungeon.kSavePotItems);

  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto loaded =
      zelda3::LoadRoomFromRom(manager_->GetCurrentRom(), kDungeonRoom);
  ASSERT_TRUE(loaded.IsLoaded());
  dungeon->rooms()[kDungeonRoom] = std::move(loaded);
  auto& objects = dungeon->rooms()[kDungeonRoom].GetTileObjects();
  ASSERT_FALSE(objects.empty());
  const int original_x = objects.front().x_;
  const int original_y = objects.front().y_;
  const int delta_x = original_x >= 63 ? -1 : 1;

  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kDungeonRoom);
  ASSERT_NE(viewer, nullptr);
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kDungeonRoom);
  viewer->object_interaction().entity_coordinator().tile_handler().MoveObjects(
      kDungeonRoom, {0}, delta_x, 0);
  EXPECT_EQ(dungeon->rooms()[kDungeonRoom].GetTileObjects().front().x_,
            original_x + delta_x);
  ASSERT_TRUE(dungeon->CanUndo());
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(dungeon->rooms()[kDungeonRoom].GetTileObjects().front().x_,
            original_x);
  ASSERT_OK(dungeon->Redo());
  EXPECT_EQ(dungeon->rooms()[kDungeonRoom].GetTileObjects().front().x_,
            original_x + delta_x);
  EXPECT_EQ(dungeon->rooms()[kDungeonRoom].GetTileObjects().front().y_,
            original_y);

  const auto before_save = ReadFile(fixture.rom);
  const auto profile_before =
      zelda3::DetectOverworldRomProfile(*manager_->GetCurrentRom());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(util::ComputeFileSha1Hex(kSharedRom), fixture.shared_hash);
  EXPECT_NE(util::ComputeFileSha1Hex(fixture.rom.string()),
            fixture.source_hash);

  const auto saved_bytes = ReadFile(fixture.rom);
  ExpectProtectedRegionsMatch(
      before_save, saved_bytes,
      manager_->GetCurrentProject()->hack_manifest.protected_regions());
  ASSERT_GT(saved_bytes.size(),
            static_cast<size_t>(zelda3::kAreaGfxIdPtr + 64));
  EXPECT_TRUE(std::equal(before_save.begin() + zelda3::kAreaGfxIdPtr,
                         before_save.begin() + zelda3::kAreaGfxIdPtr + 64,
                         saved_bytes.begin() + zelda3::kAreaGfxIdPtr));
  const auto profile_after =
      zelda3::DetectOverworldRomProfile(*manager_->GetCurrentRom());
  EXPECT_EQ(profile_after.has_expanded_tile16,
            profile_before.has_expanded_tile16);
  EXPECT_EQ(profile_after.has_expanded_tile32,
            profile_before.has_expanded_tile32);
  EXPECT_EQ(profile_after.has_tail_map_expansion,
            profile_before.has_tail_map_expansion);

  manager_.reset();
  auto reopened = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(fixture.rom.string()));
  ASSERT_OK(reopened->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto reopened_room =
      zelda3::LoadRoomFromRom(reopened->GetCurrentRom(), kDungeonRoom);
  ASSERT_TRUE(reopened_room.IsLoaded());
  ASSERT_FALSE(reopened_room.GetTileObjects().empty());
  EXPECT_EQ(reopened_room.GetTileObjects().front().x_, original_x + delta_x);
  EXPECT_EQ(reopened_room.GetTileObjects().front().y_, original_y);
  reopened.reset();
}

TEST_F(AuthoringSaveWorkflowTest, ObjectAndDoorUndoSaveAsNeedsNoStreamWrites) {
  const auto fixture = CopyProject("yaze-restored-object-save");
  Open(fixture);
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  auto* rom = manager_->GetCurrentRom();
  const auto before = rom->vector();
  dungeon->rooms()[kDungeonRoom] = zelda3::LoadRoomFromRom(rom, kDungeonRoom);
  auto& room = dungeon->rooms()[kDungeonRoom];
  ASSERT_FALSE(room.GetTileObjects().empty());
  ASSERT_FALSE(room.GetDoors().empty());
  const auto original = room.EncodeObjects();
  auto* viewer = AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kDungeonRoom);
  viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(), kDungeonRoom);
  auto& coordinator = viewer->object_interaction().entity_coordinator();
  const int x = room.GetTileObjects().front().x_;
  coordinator.tile_handler().MoveObjects(kDungeonRoom, {0}, x < 62 ? 1 : -1, 0);
  ASSERT_NE(room.EncodeObjects(), original);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.EncodeObjects(), original);
  const auto old_type = room.GetDoors().front().type;
  const auto new_type = old_type == zelda3::DoorType::NormalDoor
                            ? zelda3::DoorType::SmallKeyDoor
                            : zelda3::DoorType::NormalDoor;
  ASSERT_TRUE(coordinator.door_handler().MutateDoorType(0, new_type));
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(room.EncodeObjects(), original);
  ASSERT_TRUE(room.object_stream_dirty());
  const auto ranges = room.GetObjectSaveWriteRanges();
  ASSERT_OK(ranges.status());
  EXPECT_TRUE(ranges->empty());
  const auto output = fixture.root / "restored.sfc";
  ASSERT_OK(manager_->SaveRomAs(output.string()));
  EXPECT_FALSE(room.object_stream_dirty());
  EXPECT_EQ(ReadFile(fixture.rom), before);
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
  EXPECT_EQ(reopened.EncodeObjects(), original);
}

TEST_F(AuthoringSaveWorkflowTest,
       DungeonSelectionCopyAcrossRoomPanelsSaveAsReopens) {
  constexpr int kSourceRoom = 6;
  const auto fixture = CopyProject("yaze-room-selection-clipboard");
  Open(fixture);
  core::FeatureFlags::get().dungeon.kUseWorkbench = false;
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kDungeon));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetDungeonEditor();
  ASSERT_NE(dungeon, nullptr);
  auto* rom = manager_->GetCurrentRom();
  const auto before = rom->vector();

  // Keep the source fixture small and representable. Only the destination is
  // authored; Copy and Paste still use the editor's real command dispatcher.
  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kSourceRoom);
  auto& source = dungeon->rooms()[kSourceRoom];
  source.SetTileObjects({zelda3::RoomObject(0x01, 20, 20, 0, 0)});
  source.ClearSaveDirtyState();
  auto* source_viewer =
      AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kSourceRoom);
  ASSERT_NE(source_viewer, nullptr);
  source_viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(),
                                                     kSourceRoom);
  source_viewer->object_interaction().SetSelectedObjects({0});
  ASSERT_OK(dungeon->Copy());

  AuthoringSaveWorkflowTestPeer::SelectDungeonRoom(*dungeon, kDungeonRoom);
  auto& target = dungeon->rooms()[kDungeonRoom];
  const size_t original_count = target.GetTileObjects().size();
  const auto original_stream = target.EncodeObjects();
  auto* target_viewer =
      AuthoringSaveWorkflowTestPeer::Viewer(*dungeon, kDungeonRoom);
  ASSERT_NE(target_viewer, nullptr);
  ASSERT_NE(target_viewer, source_viewer);
  target_viewer->object_interaction().SetCurrentRoom(&dungeon->rooms(),
                                                     kDungeonRoom);
  ImGui::GetIO().MousePos = ImVec2(-1000, -1000);
  ASSERT_OK(dungeon->Paste());
  ASSERT_EQ(target.GetTileObjects().size(), original_count + 1);
  EXPECT_EQ(target.GetTileObjects().back().id_, 0x01);
  EXPECT_EQ(target.GetTileObjects().back().x_, 21);
  EXPECT_EQ(target.GetTileObjects().back().y_, 21);
  ASSERT_OK(dungeon->Undo());
  EXPECT_EQ(target.GetTileObjects().size(), original_count);
  ASSERT_OK(dungeon->Redo());
  ASSERT_EQ(target.GetTileObjects().size(), original_count + 1);
  const auto authored_stream = target.EncodeObjects();
  EXPECT_NE(authored_stream, original_stream);
  EXPECT_EQ(rom->vector(), before);

  const auto output = fixture.root / "selection-clipboard.sfc";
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
  ASSERT_EQ(reopened.GetTileObjects().size(), original_count + 1);
  // ROM storage groups objects by layer; reopening need not retain the live
  // vector's append order. Compare the complete authored stream instead.
  EXPECT_EQ(reopened.EncodeObjects(), authored_stream);
}

}  // namespace yaze::editor
