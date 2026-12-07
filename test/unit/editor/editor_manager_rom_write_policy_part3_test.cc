#include "unit/editor/editor_manager_rom_write_policy_test_support.h"

namespace yaze::editor {
namespace {

using namespace rom_write_policy_test_support;

TEST(GraphicsSaveStoplossTest,
     CurrentIdentityMalformedDfPreservesEagerAndLazySessionState) {
  using Failure = test::ExpandedDfStreamFailure;
  for (const bool eager : {true, false}) {
    for (const auto failure :
         {Failure::kMalformedCopy, Failure::kTruncated, Failure::kWrongSize}) {
      SCOPED_TRACE(eager ? "eager" : "lazy");
      SCOPED_TRACE(static_cast<int>(failure));
      FeatureFlagsGuard guard;
      ScopedImGuiContext imgui;
      auto renderer = std::make_unique<gfx::NullRenderer>();
      auto manager = std::make_unique<EditorManager>();
      InitializeWithIsolatedSettings(*manager, renderer.get());
      manager->SetAssetLoadMode(AssetLoadMode::kLazy);
      auto fixture = test::BuildOracleGfxSheetTestRom();
      const auto rom_path = MakeTempFilePath("yaze_expanded_bad_df.sfc");
      ScopedFileCleanup cleanup{rom_path};
      {
        std::ofstream out(rom_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
                  fixture.bytes.size());
        ASSERT_TRUE(out.good());
      }
      ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
      DisableRomWritesForTest();
      auto* session = manager->session_coordinator()->GetActiveRomSession();
      ASSERT_NE(session, nullptr);
      auto* project = manager->GetCurrentProject();
      project->rom_metadata.expected_hash.clear();
      project->rom_metadata.role = project::RomRole::kDev;
      ASSERT_OK(project->hack_manifest.LoadFromString(
          test::ExpandedGfxSheetTestManifest(session->rom)));
      session->project_context = *project;
      ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
      auto* graphics = manager->GetCurrentEditorSet()->GetGraphicsEditor();
      ASSERT_NE(graphics, nullptr);
      auto& state = GraphicsEditorSaveStoplossTestPeer::State(graphics);
      ASSERT_TRUE(state.modified_sheets.empty());
      state.current_sheet_id = 0xFE;
      state.current_color_index = 5;
      const std::vector<uint8_t> edited(4096, 3);
      ASSERT_OK(session->game_data.sheet_store.WriteSheet(0xFE, edited));
      session->ReloadGraphicsDisplay();
      auto* const display = gfx::Arena::Get().mutable_gfx_sheet(0xFE);
      ASSERT_NE(display, nullptr);
      ASSERT_EQ(display->vector(), edited);
      const auto pixels = session->game_data.graphics_buffer;
      const auto revision = session->game_data.sheet_store.Revision(0xFE);
      const auto state_revisions = state.arena_revisions;
      const auto diagnostics = session->game_data.diagnostics.ToJson();
      const auto editor_initialized = session->editor_initialized;
      const auto editor_loaded = session->editor_assets_loaded;
      const auto original_layout_sha1 =
          session->game_data.gfx_sheet_layout->rom_sha1;
      const auto baseline = *session->rom_baseline;
      const auto disk_hash = util::ComputeFileSha1Hex(rom_path.string());
      auto& palettes = gfx::PaletteManager::Get();
      ASSERT_TRUE(palettes.IsManaging(&session->game_data));
      const auto palette_revision = palettes.ColorRevision(&session->game_data);
      test::CorruptExpandedDfStream(fixture, failure);
      for (size_t i = 0; i < fixture.bytes.size(); ++i) {
        if (fixture.bytes[i] != session->rom.data()[i])
          ASSERT_OK(session->rom.WriteByte(i, fixture.bytes[i]));
      }
      // Avoid the fixture's main-group table at PC000000..000127, so this
      // control reaches stream decoding rather than the pending-group guard.
      ASSERT_OK(session->rom.WriteByte(0x1000, 0xA5));
      ASSERT_FALSE(session->HasPendingGfxGroupChanges());
      ASSERT_FALSE(session->editors.HasPendingGraphicsChanges());
      const auto dirty_rom = session->rom.vector();
      ASSERT_OK(project->hack_manifest.LoadFromString(
          test::ExpandedGfxSheetTestManifest(session->rom)));
      session->project_context = *project;
      const auto resolved = core::ResolveGfxSheetLayout(session->rom, *project);
      ASSERT_TRUE(resolved.ok()) << resolved.status();
      EXPECT_EQ(resolved->rom_sha1,
                util::ComputeSha1Hex(session->rom.data(), session->rom.size()));
      const auto status =
          eager ? ExpandedGraphicsLoadTestPeer::ReloadEager(*manager)
                : ExpandedGraphicsLoadTestPeer::ReloadLazy(*manager);
      const auto expected_code = failure == Failure::kMalformedCopy
                                     ? absl::StatusCode::kInvalidArgument
                                 : failure == Failure::kTruncated
                                     ? absl::StatusCode::kOutOfRange
                                     : absl::StatusCode::kDataLoss;
      EXPECT_EQ(status.code(), expected_code);
      EXPECT_NE(std::string(status.message()).find("Graphics sheet 0xDF"),
                std::string::npos)
          << status;
      EXPECT_TRUE(session->game_data_loaded);
      EXPECT_EQ(session->editor_initialized, editor_initialized);
      EXPECT_EQ(session->editor_assets_loaded, editor_loaded);
      EXPECT_EQ(session->game_data.graphics_buffer, pixels);
      EXPECT_EQ(session->game_data.sheet_store.Revision(0xFE), revision);
      EXPECT_EQ(session->game_data.gfx_sheet_layout->rom_sha1,
                original_layout_sha1);
      EXPECT_EQ(session->game_data.diagnostics.ToJson(), diagnostics);
      EXPECT_EQ(state.arena_revisions, state_revisions);
      EXPECT_EQ(state.current_sheet_id, 0xFE);
      EXPECT_EQ(state.current_color_index, 5);
      EXPECT_TRUE(state.modified_sheets.empty());
      EXPECT_EQ(gfx::Arena::Get().gfx_sheets_owner(), &session->game_data);
      EXPECT_EQ(gfx::Arena::Get().mutable_gfx_sheet(0xFE), display);
      EXPECT_EQ(display->vector(), edited);
      EXPECT_TRUE(palettes.IsManaging(&session->game_data));
      EXPECT_EQ(palettes.ColorRevision(&session->game_data), palette_revision);
      EXPECT_EQ(session->rom.vector(), dirty_rom);
      EXPECT_TRUE(session->rom.dirty());
      EXPECT_EQ(session->rom_baseline->hashes.sha1, baseline.hashes.sha1);
      EXPECT_EQ(session->rom_baseline->editing_source_path,
                baseline.editing_source_path);
      EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), disk_hash);
    }
  }
}

TEST(GraphicsSaveStoplossTest,
     RepeatedExpandedReplacementRetiresTemporaryPreflightSurfaces) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;
  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  const auto fixture = test::BuildOracleGfxSheetTestRom();
  const auto rom_path = MakeTempFilePath("yaze_expanded_replacement.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              fixture.bytes.size());
    ASSERT_TRUE(out.good());
  }
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  auto* project = manager->GetCurrentProject();
  project->rom_metadata.expected_hash.clear();
  project->rom_metadata.role = project::RomRole::kDev;
  project->rom_filename = rom_path.string();
  ASSERT_OK(project->hack_manifest.LoadFromString(
      test::ExpandedGfxSheetTestManifest(session->rom)));
  session->project_context = *project;
  ASSERT_OK(manager->EnsureGameDataLoaded());
  const auto expected_sha1 =
      util::ComputeSha1Hex(session->rom.data(), session->rom.size());
  const auto disk_sha1 = util::ComputeFileSha1Hex(rom_path.string());
  const auto session_id = session->session_id();
  auto& arena = gfx::Arena::Get();
  const auto active_surfaces =
      arena.GetSurfaceCount() - arena.GetPooledSurfaceCount();
  for (int iteration = 0; iteration < 3; ++iteration) {
    SCOPED_TRACE(iteration);
    Rom replacement;
    ASSERT_OK(replacement.LoadFromFile(rom_path.string()));
    ASSERT_OK(ExpandedGraphicsLoadTestPeer::Replace(
        *manager, std::move(replacement), rom_path.string()));
    ASSERT_EQ(manager->session_coordinator()->GetActiveRomSession(), session);
    EXPECT_EQ(session->session_id(), session_id);
    EXPECT_TRUE(session->game_data_loaded);
    ASSERT_TRUE(session->game_data.gfx_sheet_layout.has_value());
    EXPECT_TRUE(session->game_data.gfx_sheet_layout->explicit_layout);
    EXPECT_EQ(session->game_data.gfx_sheet_layout->rom_sha1, expected_sha1);
    EXPECT_EQ(session->game_data.diagnostics.sheets.size(), 255u);
    EXPECT_EQ(session->rom.vector(), fixture.bytes);
    EXPECT_FALSE(session->rom.dirty());
    EXPECT_EQ(session->rom_baseline->hashes.sha1, expected_sha1);
    EXPECT_EQ(arena.gfx_sheets_owner(), &session->game_data);
    for (uint16_t id : {0xDF, 0xFE}) {
      const std::vector<uint8_t> expected(4096, static_cast<uint8_t>(id & 7));
      EXPECT_EQ(session->game_data.raw_gfx_sheets[id], expected);
      EXPECT_EQ(session->game_data.gfx_bitmaps[id].vector(), expected);
      const auto pixels = session->game_data.sheet_store.Sheet(id);
      ASSERT_EQ(pixels.size(), expected.size());
      EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), expected.begin()));
      ASSERT_NE(arena.mutable_gfx_sheet(id), nullptr);
      EXPECT_EQ(arena.mutable_gfx_sheet(id)->vector(), expected);
    }
    EXPECT_FALSE(session->game_data.sheet_store.HasSheet(0xFF));
    // Pool warmup may retain reusable surfaces. The unpooled population must
    // remain constant on every success; repeated validation cannot accumulate.
    EXPECT_EQ(arena.GetSurfaceCount() - arena.GetPooledSurfaceCount(),
              active_surfaces)
        << "total=" << arena.GetSurfaceCount()
        << " pooled=" << arena.GetPooledSurfaceCount();
    EXPECT_EQ(util::ComputeFileSha1Hex(rom_path.string()), disk_sha1);
  }
}

TEST(GraphicsSaveStoplossTest, EnabledSaveWritesTheEditedSheetToDisk) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSheetId = 0x20;
  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX WRITEBACK";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  const auto rom_path = MakeTempFilePath("yaze_graphics_writeback.sfc");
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
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);

  // A smaller edit of the stored sheet, so it fits in place without a
  // manifest-registered free region.
  auto edited = fixture.sheets.at(kSheetId);
  std::fill(edited.begin(), edited.begin() + 0x100, 0x00);
  auto indexed = gfx::SnesTo8bppSheet(edited, /*bpp=*/3);
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
               gfx::kTilesheetDepth, indexed);
  ASSERT_TRUE(sheet.is_active());
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, kSheetId);

  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto readback = zelda3::ReadGfxSheetData(reopened, kSheetId);
  ASSERT_TRUE(readback.ok()) << readback.status();
  EXPECT_EQ(*readback, edited);
  for (uint16_t other = 0; other < zelda3::kGfxSheetCount; ++other) {
    if (other == kSheetId) {
      continue;
    }
    auto data = zelda3::ReadGfxSheetData(reopened, other);
    ASSERT_TRUE(data.ok()) << other;
    EXPECT_EQ(*data, fixture.sheets.at(other)) << "sheet " << other;
  }
}

// Found in review: the Arena is shared by every open ROM, and the pixel
// editor can hold indices up to 15 while a 3bpp sheet stores 0-7. A ROM read
// through Oracle's expanded sheet table would be packed through the vanilla
// arrays. All must refuse the save and leave the ROM on disk unchanged.
TEST(GraphicsSaveStoplossTest, SaveRefusesForeignSheetsAndColorsAboveSeven) {
  enum class Case { kForeignOwner, kColorAboveSeven, kOracleExpandedTable };
  for (const Case refusal : {Case::kForeignOwner, Case::kColorAboveSeven,
                             Case::kOracleExpandedTable}) {
    const bool foreign_owner = refusal == Case::kForeignOwner;
    SCOPED_TRACE(static_cast<int>(refusal));
    FeatureFlagsGuard guard;
    ScopedImGuiContext imgui;

    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;

    constexpr uint16_t kSheetId = 0x20;
    auto fixture = test::BuildGfxSheetTestRom();
    const std::string title = "GFX REFUSAL";
    std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
    fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
    const auto rom_path = MakeTempFilePath("yaze_graphics_refusal.sfc");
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
    project->workspace_settings.backup_on_save = false;
    project->rom_metadata.expected_hash.clear();

    auto* editor_set = manager->GetCurrentEditorSet();
    ASSERT_NE(editor_set, nullptr);
    auto* graphics =
        editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
    ASSERT_NE(graphics, nullptr);

    auto edited = fixture.sheets.at(kSheetId);
    std::fill(edited.begin(), edited.begin() + 0x100, 0x00);
    auto indexed = gfx::SnesTo8bppSheet(edited, /*bpp=*/3);
    if (refusal == Case::kColorAboveSeven) {
      indexed[0] = 9;
    }
    if (refusal == Case::kOracleExpandedTable) {
      graphics->game_data()->gfx_sheet_table.oracle_expanded = true;
    }
    auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
    ScopedGraphicsSheetRestore restore_sheet(&sheet);
    sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                 gfx::kTilesheetDepth, indexed);
    GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
    GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, kSheetId);

    const void* owner = gfx::Arena::Get().gfx_sheets_owner();
    ASSERT_NE(owner, nullptr);
    int other_rom_game_data = 0;
    if (foreign_owner) {
      gfx::Arena::Get().set_gfx_sheets_owner(&other_rom_game_data);
    }
    const absl::Status status = manager->SaveRom();
    gfx::Arena::Get().set_gfx_sheets_owner(owner);

    EXPECT_FALSE(status.ok());
    const char* expected = "another open ROM";
    if (refusal == Case::kColorAboveSeven) {
      expected = "above index 7";
    } else if (refusal == Case::kOracleExpandedTable) {
      expected = "expanded sheet table";
    }
    EXPECT_THAT(std::string(status.message()), ::testing::HasSubstr(expected));
    std::ifstream in(rom_path, std::ios::binary);
    const std::vector<uint8_t> disk((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    EXPECT_EQ(disk, fixture.bytes);
  }
}

// The Sheet Browser's PNG path end to end: export the Arena sheet, edit one
// pixel, preview and apply the import, then save through the graphics
// write-back and read the sheet back from disk.
void ExpectPngPixelEditSurvivesSave(EditorManager* manager, uint16_t sheet_id,
                                    const std::filesystem::path& rom_path) {
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  const auto& sheet = gfx::Arena::Get().gfx_sheets()[sheet_id];
  ASSERT_TRUE(sheet.is_active());
  const std::vector<uint8_t> before = sheet.vector();

  const auto palette = zelda3::GrayscaleSheetPalette();
  auto png = ExportSheetPixelsPng(sheet_id, before, palette);
  ASSERT_TRUE(png.ok()) << png.status();
  auto image = util::DecodePng(*png);
  ASSERT_TRUE(image.ok()) << image.status();
  constexpr int kX = 37;
  constexpr int kY = 11;
  const uint8_t new_index = (before[kY * 128 + kX] + 1) % 8;
  image->indices[kY * image->width + kX] = new_index;
  auto edited_png = util::EncodeIndexedPng(image->width, image->height,
                                           image->indices, image->palette);
  ASSERT_TRUE(edited_png.ok());

  auto preview = PreviewSheetPngImport(sheet_id, before, *edited_png, palette);
  ASSERT_TRUE(preview.ok()) << preview.status();
  ASSERT_EQ(preview->changed_tiles.size(), 1u);
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  ASSERT_TRUE(ApplySheetPngImport(
                  *preview, GraphicsEditorSaveStoplossTestPeer::State(graphics),
                  nullptr)
                  .ok());
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto readback = zelda3::ReadGfxSheetData(reopened, sheet_id);
  ASSERT_TRUE(readback.ok()) << readback.status();
  auto expected = before;
  expected[kY * 128 + kX] = new_index;
  EXPECT_EQ(gfx::SnesTo8bppSheet(*readback, /*bpp=*/3), expected);
}

TEST(GraphicsSaveStoplossTest, PngImportSavesThroughTheGraphicsWriteBack) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSheetId = 0x20;
  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX PNG IMPORT";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  const auto rom_path = MakeTempFilePath("yaze_graphics_png_import.sfc");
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
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  // Lazy mode does not load the sheets; put this ROM's sheet in the Arena
  // and claim it, as a full load does.
  auto* editor_set = manager->GetCurrentEditorSet();
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
               gfx::kTilesheetDepth,
               gfx::SnesTo8bppSheet(fixture.sheets.at(kSheetId), /*bpp=*/3));
  gfx::Arena::Get().set_gfx_sheets_owner(graphics->game_data());

  ExpectPngPixelEditSurvivesSave(manager.get(), kSheetId, rom_path);
}

// Same flow on a scratch copy of an Oracle of Secrets project (never the
// real one): YAZE_TEST_ORACLE_PROJECT_COPY names its .yaze file, whose ROM
// and custom_collision.json are copies. Skipped when unset.
TEST(GraphicsSaveStoplossTest, PngImportOnOracleProjectCopy) {
  const char* project_env = std::getenv("YAZE_TEST_ORACLE_PROJECT_COPY");
  if (project_env == nullptr || *project_env == '\0') {
    GTEST_SKIP() << "YAZE_TEST_ORACLE_PROJECT_COPY is not set";
  }
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_OK(manager->OpenRomOrProject(project_env));
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  const std::filesystem::path rom_path =
      project->GetAbsolutePath(project->rom_filename);
  ASSERT_TRUE(std::filesystem::exists(rom_path)) << rom_path;

  // Sheet 0x92 (Stalfos): a compressed 3bpp sprite sheet.
  ExpectPngPixelEditSurvivesSave(manager.get(), 0x92, rom_path);
}

// Plan, save and reopen a sheet that has to move: the preflight names the
// new address, the save relocates it there, and the reopened ROM decodes the
// edited pixels from that address.
void ExpectRelocatedSheetSurvivesSave(EditorManager* manager, uint16_t sheet_id,
                                      const std::filesystem::path& rom_path,
                                      uint32_t region_begin,
                                      uint32_t region_end) {
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(sheet_id);
  ASSERT_TRUE(sheet.is_active());
  const auto edited = WithNoisyBlock0(sheet.vector(), /*seed=*/0x5A5A);
  sheet.set_data(edited);
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, sheet_id);

  // Close the read handle before manager->SaveRom() replaces rom_path below:
  // on Windows an open handle without FILE_SHARE_DELETE blocks the atomic
  // move of the saved ROM into place.
  std::vector<uint8_t> disk_before;
  {
    std::ifstream before_in(rom_path, std::ios::binary);
    disk_before.assign((std::istreambuf_iterator<char>(before_in)),
                       std::istreambuf_iterator<char>());
  }
  auto plan = graphics->PlanGraphicsSave();
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->size(), 1u);
  const GraphicsSavePlanEntry entry = plan->front();
  ASSERT_TRUE(entry.refusal.empty()) << entry.refusal;
  EXPECT_EQ(entry.placement, zelda3::GfxSheetPlacement::kRelocated);
  EXPECT_GE(entry.new_pc, region_begin);
  EXPECT_LT(entry.new_pc, region_end);
  EXPECT_GT(entry.new_stored_size, 0u);
  {
    std::ifstream in(rom_path, std::ios::binary);
    const std::vector<uint8_t> disk((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    EXPECT_EQ(disk, disk_before) << "the plan must not write";
  }

  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto pc = zelda3::ReadGfxSheetPc(reopened, sheet_id);
  ASSERT_TRUE(pc.ok()) << pc.status();
  EXPECT_EQ(*pc, entry.new_pc);
  auto readback = zelda3::ReadGfxSheetData(reopened, sheet_id);
  ASSERT_TRUE(readback.ok()) << readback.status();
  EXPECT_EQ(gfx::SnesTo8bppSheet(*readback, /*bpp=*/3), edited);
}

TEST(GraphicsSaveStoplossTest, RelocatedSheetIsPlannedSavedAndReopened) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSheetId = 0x20;
  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX RELOCATE";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  const auto rom_path = MakeTempFilePath("yaze_graphics_relocate.sfc");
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
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* graphics = manager->GetCurrentEditorSet()->GetEditorAs<GraphicsEditor>(
      EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  // Register the fixture's free space, PC 0xE0000-0xF0000, in the manager's
  // project and in the session copy the save policy reads (SaveRom syncs
  // them, so a project file load sets both).
  constexpr char kManifest[] =
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json";
  ASSERT_OK(project->hack_manifest.LoadFromString(kManifest));
  ASSERT_NE(graphics->project(), nullptr);
  ASSERT_OK(graphics->project()->hack_manifest.LoadFromString(kManifest));
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
               gfx::kTilesheetDepth,
               gfx::SnesTo8bppSheet(fixture.sheets.at(kSheetId), /*bpp=*/3));

  ExpectRelocatedSheetSurvivesSave(manager.get(), kSheetId, rom_path, 0xE0000,
                                   0xF0000);
}

TEST(GraphicsSaveStoplossTest,
     ExpandedRomTableSavesExpandedAndUnclaimedRowsAndWarnsOnlyOnAsmOwned) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kVanillaSheet = 0x20;
  constexpr uint16_t kExpandedSheet = 0xF7;
  constexpr uint16_t kUnclaimedFreeSheet = 0xF9;
  constexpr uint16_t kAsmOwnedVanillaSheet = 0xB3;
  constexpr uint16_t kAsmOwnedExpandedSheet = 0xDF;
  auto fixture = test::BuildOracleGfxSheetTestRom();
  const auto oracle_tables = test::OracleGfxSheetTables();
  // Leave row $F9 unclaimed ($000000) in bank $23 before opening.
  fixture.bytes[oracle_tables.bank + kUnclaimedFreeSheet] = 0x00;
  fixture.bytes[oracle_tables.high + kUnclaimedFreeSheet] = 0x00;
  fixture.bytes[oracle_tables.low + kUnclaimedFreeSheet] = 0x00;
  const std::string title = "BANK23 SAVE";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;
  const auto rom_path = MakeTempFilePath("yaze_graphics_bank23_save.sfc");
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
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  constexpr char kManifest[] =
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json";
  ASSERT_OK(project->hack_manifest.LoadFromString(kManifest));

  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  ASSERT_NE(graphics->project(), nullptr);
  ASSERT_OK(graphics->project()->hack_manifest.LoadFromString(kManifest));
  ASSERT_TRUE(graphics->game_data()->gfx_sheet_table.expanded_from_rom_data);
  EXPECT_FALSE(graphics->game_data()->gfx_sheet_table.oracle_expanded);
  EXPECT_TRUE(
      graphics->game_data()->IsUnclaimedGraphicsSheet(kUnclaimedFreeSheet));

  auto& vanilla_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kVanillaSheet);
  ScopedGraphicsSheetRestore restore_vanilla(&vanilla_sheet);
  const auto vanilla_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kVanillaSheet), /*bpp=*/3),
      /*seed=*/0x1111);
  vanilla_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                       gfx::kTilesheetDepth, vanilla_edited);

  auto& expanded_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kExpandedSheet);
  ScopedGraphicsSheetRestore restore_expanded(&expanded_sheet);
  const auto expanded_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kExpandedSheet), /*bpp=*/3),
      /*seed=*/0x2222);
  expanded_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                        gfx::kTilesheetDepth, expanded_edited);

  auto& unclaimed_sheet =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kUnclaimedFreeSheet);
  ScopedGraphicsSheetRestore restore_unclaimed(&unclaimed_sheet);
  const auto unclaimed_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kExpandedSheet), /*bpp=*/3),
      /*seed=*/0x3333);
  unclaimed_sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                         gfx::kTilesheetDepth, unclaimed_edited);

  gfx::Arena::Get().set_gfx_sheets_owner(graphics->game_data());
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kVanillaSheet);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kExpandedSheet);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kUnclaimedFreeSheet);

  auto plan = graphics->PlanGraphicsSave();
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->size(), 3u);
  for (const auto& entry : *plan) {
    EXPECT_TRUE(entry.refusal.empty()) << entry.refusal;
    EXPECT_EQ(entry.placement, zelda3::GfxSheetPlacement::kRelocated);
  }

  const size_t toast_before_free = manager->toast_manager()->pending_count();
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());
  EXPECT_FALSE(
      graphics->game_data()->IsUnclaimedGraphicsSheet(kUnclaimedFreeSheet));
  for (size_t i = toast_before_free;
       i < manager->toast_manager()->pending_count(); ++i) {
    const Toast* toast = manager->toast_manager()->GetPendingToast(i);
    ASSERT_NE(toast, nullptr);
    EXPECT_NE(toast->type, ToastType::kError) << toast->message;
    EXPECT_NE(toast->type, ToastType::kWarning) << toast->message;
  }

  // Now edit two ASM-owned rows ($B3 and $DF): SaveRom must still succeed
  // and persist them, while emitting a non-blocking kWarning toast.
  auto& asm_vanilla =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kAsmOwnedVanillaSheet);
  ScopedGraphicsSheetRestore restore_asm_vanilla(&asm_vanilla);
  const auto asm_vanilla_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kAsmOwnedVanillaSheet), /*bpp=*/3),
      /*seed=*/0x4444);
  asm_vanilla.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                     gfx::kTilesheetDepth, asm_vanilla_edited);

  auto& asm_expanded =
      gfx::Arena::Get().mutable_gfx_sheets()->at(kAsmOwnedExpandedSheet);
  ScopedGraphicsSheetRestore restore_asm_expanded(&asm_expanded);
  const auto asm_expanded_edited = WithNoisyBlock0(
      gfx::SnesTo8bppSheet(fixture.sheets.at(kAsmOwnedExpandedSheet),
                           /*bpp=*/3),
      /*seed=*/0x5555);
  asm_expanded.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
                      gfx::kTilesheetDepth, asm_expanded_edited);

  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kAsmOwnedVanillaSheet);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics,
                                                        kAsmOwnedExpandedSheet);

  const size_t toast_before_asm = manager->toast_manager()->pending_count();
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(editor_set->HasPendingGraphicsChanges());
  bool saw_asm_warning_toast = false;
  for (size_t i = toast_before_asm;
       i < manager->toast_manager()->pending_count(); ++i) {
    const Toast* toast = manager->toast_manager()->GetPendingToast(i);
    if (toast && toast->type == ToastType::kWarning &&
        toast->message.find("0xB3") != std::string::npos &&
        toast->message.find("0xDF") != std::string::npos) {
      saw_asm_warning_toast = true;
    }
  }
  EXPECT_TRUE(saw_asm_warning_toast);

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  zelda3::GameData reopened_data;
  ASSERT_OK(zelda3::LoadGameData(reopened, reopened_data));
  EXPECT_TRUE(reopened_data.gfx_sheet_table.expanded_from_rom_data);

  auto vanilla_readback = zelda3::ReadGfxSheetData(reopened, kVanillaSheet);
  ASSERT_TRUE(vanilla_readback.ok()) << vanilla_readback.status();
  EXPECT_EQ(gfx::SnesTo8bppSheet(*vanilla_readback, /*bpp=*/3), vanilla_edited);

  auto expanded_tables = oracle_tables;
  expanded_tables.usable_rows = zelda3::kNumGfxSheets;
  expanded_tables.physical_rows = zelda3::kMaxGfxSheets;
  for (const auto& [sheet_id, expected_pixels] : {
           std::pair{kExpandedSheet, &expanded_edited},
           std::pair{kUnclaimedFreeSheet, &unclaimed_edited},
           std::pair{kAsmOwnedVanillaSheet, &asm_vanilla_edited},
           std::pair{kAsmOwnedExpandedSheet, &asm_expanded_edited},
       }) {
    auto readback =
        zelda3::ReadGfxSheetData(reopened, sheet_id, expanded_tables);
    ASSERT_TRUE(readback.ok()) << sheet_id << ": " << readback.status();
    EXPECT_EQ(gfx::SnesTo8bppSheet(*readback, /*bpp=*/3), *expected_pixels)
        << "sheet 0x" << std::hex << sheet_id;
  }
}

// A sheet that does not read back as edited stops the save: the ROM bytes
// in memory (including the relocation target) and the file on disk stay as
// they were, and the edit stays pending.
TEST(GraphicsSaveStoplossTest,
     VerificationMismatchRestoresTheRomAndWritesNothing) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  constexpr uint16_t kSheetId = 0x20;
  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX VERIFY FAIL";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables
  const auto rom_path = MakeTempFilePath("yaze_graphics_verify_fail.sfc");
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
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* editor_set = manager->GetCurrentEditorSet();
  auto* graphics =
      editor_set->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  constexpr char kManifest[] =
      R"json({"manifest_version": 3, "graphics_sheet_regions":
          {"allocation_regions": [{"start": "0x1C8000", "end": "0x1E8000"}]}})json";
  ASSERT_OK(project->hack_manifest.LoadFromString(kManifest));
  ASSERT_NE(graphics->project(), nullptr);
  ASSERT_OK(graphics->project()->hack_manifest.LoadFromString(kManifest));

  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(gfx::kTilesheetWidth, gfx::kTilesheetHeight,
               gfx::kTilesheetDepth,
               gfx::SnesTo8bppSheet(fixture.sheets.at(kSheetId), /*bpp=*/3));
  const auto edited = WithNoisyBlock0(sheet.vector(), /*seed=*/0xBEEF);
  sheet.set_data(edited);
  GraphicsEditorSaveStoplossTestPeer::FillStoreFromArena(graphics);
  GraphicsEditorSaveStoplossTestPeer::MarkSheetModified(graphics, kSheetId);

  Rom* const rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  const std::vector<uint8_t> memory_before = rom->vector();
  const bool dirty_before = rom->dirty();

  GraphicsEditorSaveStoplossTestPeer::ForceVerificationMismatch(graphics);
  // The editor restores the bytes itself, not only EditorManager's rollback.
  const absl::Status editor_failed = graphics->Save();
  ASSERT_FALSE(editor_failed.ok());
  EXPECT_NE(std::string(editor_failed.message()).find("nothing was written"),
            std::string::npos)
      << editor_failed;
  EXPECT_EQ(rom->vector(), memory_before);
  EXPECT_EQ(rom->dirty(), dirty_before);

  const absl::Status failed = manager->SaveRom();
  ASSERT_FALSE(failed.ok());
  EXPECT_NE(std::string(failed.message()).find("nothing was written"),
            std::string::npos)
      << failed;
  EXPECT_EQ(rom->vector(), memory_before);
  EXPECT_EQ(rom->dirty(), dirty_before);
  {
    std::ifstream in(rom_path, std::ios::binary);
    const std::vector<uint8_t> disk((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    EXPECT_EQ(disk, fixture.bytes);
  }
  EXPECT_TRUE(editor_set->HasPendingGraphicsChanges());
  EXPECT_EQ(sheet.vector(), edited);

  // With the real check back, the same edit saves.
  GraphicsEditorSaveStoplossTestPeer::RestoreVerification(graphics);
  ASSERT_OK(manager->SaveRom());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  auto readback = zelda3::ReadGfxSheetData(reopened, kSheetId);
  ASSERT_TRUE(readback.ok()) << readback.status();
  EXPECT_EQ(gfx::SnesTo8bppSheet(*readback, /*bpp=*/3), edited);
}

// The same on a scratch copy of the Oracle project (skipped unless
// YAZE_TEST_ORACLE_PROJECT_COPY names its .yaze file): sheet 0x92 grows and
// moves into the manifest's bank $23 region (PC 0x118000-0x120000).
TEST(GraphicsSaveStoplossTest, RelocatedSheetOnOracleProjectCopy) {
  const char* project_env = std::getenv("YAZE_TEST_ORACLE_PROJECT_COPY");
  if (project_env == nullptr || *project_env == '\0') {
    GTEST_SKIP() << "YAZE_TEST_ORACLE_PROJECT_COPY is not set";
  }
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->Initialize(renderer.get(), "");
  manager->SetAssetLoadMode(AssetLoadMode::kFull);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_OK(manager->OpenRomOrProject(project_env));
  core::FeatureFlags::get().kSaveGraphicsSheet = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  const std::filesystem::path rom_path =
      project->GetAbsolutePath(project->rom_filename);

  ExpectRelocatedSheetSurvivesSave(manager.get(), 0x92, rom_path, 0x118000,
                                   0x120000);
}

TEST(GfxGroupSaveTest, SpritesetEditSavesAndReopensOrBlocksWhenDisabled) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  auto fixture = test::BuildGfxSheetTestRom();
  const std::string title = "GFX GROUP SAVE";
  std::copy(title.begin(), title.end(), fixture.bytes.begin() + 0x7FC0);
  fixture.bytes[0x7FD9] = 0x01;  // US tables
  const auto rom_path = MakeTempFilePath("yaze_gfx_group_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  {
    std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(fixture.bytes.data()),
              static_cast<std::streamsize>(fixture.bytes.size()));
    ASSERT_TRUE(out.good());
  }

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  ASSERT_OK(manager->EnsureGameDataLoaded());
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_FALSE(session->HasPendingGfxGroupChanges());

  // Spriteset 0x0C slot 2 -> sprite value 0x55 (sheet 0xC8).
  constexpr int kSet = 0x0C;
  constexpr uint32_t kSlotPc = 0x5B57 + kSet * 4;
  session->game_data.spriteset_ids[kSet][2] = 0x55;
  EXPECT_TRUE(session->HasPendingGfxGroupChanges());
  EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));

  core::FeatureFlags::get().kSaveGfxGroups = false;
  auto blocked = manager->SaveRom();
  EXPECT_EQ(blocked.code(), absl::StatusCode::kFailedPrecondition) << blocked;
  EXPECT_NE(std::string(blocked.message()).find("Save Gfx Groups is disabled"),
            std::string::npos);
  EXPECT_EQ(ReadByteAt(rom_path, kSlotPc + 2), 0x00);
  EXPECT_TRUE(session->HasPendingGfxGroupChanges());

  core::FeatureFlags::get().kSaveGfxGroups = true;
  const auto before_preparation = session->rom.vector();
  const bool was_dirty = session->rom.dirty();
  {
    auto prepared =
        EditorManagerProjectSaveBindingTestPeer::PrepareRomSave(*manager);
    ASSERT_TRUE(prepared.ok()) << prepared.status();
    EXPECT_EQ((*prepared)->rom->vector()[kSlotPc + 2], 0x55);
    EXPECT_EQ(ReadByteAt(rom_path, kSlotPc + 2), 0x00);
    EXPECT_FALSE(session->HasPendingGfxGroupChanges());
  }
  // Abandoning the candidate restores ROM bytes and derived model dirtiness.
  EXPECT_EQ(session->rom.vector(), before_preparation);
  EXPECT_EQ(session->rom.dirty(), was_dirty);
  EXPECT_TRUE(session->HasPendingGfxGroupChanges());
  ASSERT_OK(manager->SaveRom());
  EXPECT_FALSE(session->HasPendingGfxGroupChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(rom_path.string()));
  for (int slot = 0; slot < 4; ++slot) {
    EXPECT_EQ(reopened.vector()[kSlotPc + slot],
              session->game_data.spriteset_ids[kSet][slot])
        << "slot " << slot;
  }
  EXPECT_EQ(reopened.vector()[kSlotPc + 2], 0x55);
}

TEST(GraphicsSaveStoplossTest, PixelUndoAndRedoRemarkTheSheetDirty) {
  constexpr uint16_t kSheetId = 0x20;
  constexpr size_t kBytes = zelda3::GraphicsSheetStore::kSheetBytes;
  std::vector<uint8_t> before_data(kBytes, 0x01);
  std::vector<uint8_t> after_data = before_data;
  after_data[3] = 0x05;
  after_data[200] = 0x06;

  auto data = std::make_unique<zelda3::GameData>();
  data->graphics_buffer.assign(223 * kBytes, 0);
  std::copy(after_data.begin(), after_data.end(),
            data->graphics_buffer.begin() + kSheetId * kBytes);
  data->sheet_store.MarkAllSheetsChanged();
  auto& sheet = gfx::Arena::Get().mutable_gfx_sheets()->at(kSheetId);
  ScopedGraphicsSheetRestore restore_sheet(&sheet);
  sheet.Create(128, 32, 8, after_data);
  const void* owner = gfx::Arena::Get().gfx_sheets_owner();
  gfx::Arena::Get().set_gfx_sheets_owner(data.get());
  GraphicsEditorState state;
  AttachSheetStore(state, data.get());

  GraphicsPixelEditAction action(
      &state, MakeSheetPixelDiff(kSheetId, before_data, after_data),
      "Edit pixels");

  ASSERT_FALSE(state.HasUnsavedChanges());
  ASSERT_OK(action.Undo());
  EXPECT_EQ(sheet.vector(), before_data);
  EXPECT_TRUE(state.HasUnsavedChanges());
  EXPECT_TRUE(state.modified_sheets.contains(kSheetId));

  state.ClearModifiedSheets();
  ASSERT_OK(action.Redo());
  EXPECT_EQ(sheet.vector(), after_data);
  EXPECT_TRUE(state.HasUnsavedChanges());
  EXPECT_TRUE(state.modified_sheets.contains(kSheetId));
  gfx::Arena::Get().set_gfx_sheets_owner(owner);
}

TEST(ScreenSaveStoplossTest,
     PendingQueryDoesNotMaterializeTheLazyScreenEditor) {
  EditorSet editor_set;

  EXPECT_EQ(editor_set.GetExistingEditor(EditorType::kScreen), nullptr);
  EXPECT_FALSE(editor_set.HasPendingScreenChanges());
  editor_set.InvalidateScreenRomBackedState();
  EXPECT_EQ(editor_set.GetExistingEditor(EditorType::kScreen), nullptr);
}

TEST(ScreenSaveStoplossTest,
     CleanFailedScreenLoadDoesNotBlockUnrelatedRomSave) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_path =
      MakeTempFilePath("yaze_clean_failed_screen_load_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteScreenModelTestRom(rom_path, "FAILED SCREEN LOAD SAVE");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  // Load GameData through a different editor, then make ScreenEditor::Load()
  // fail its palette precondition after it has reset its ROM-backed state.
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kPalette));
  auto* game_data = manager->GetCurrentGameData();
  ASSERT_NE(game_data, nullptr);
  game_data->palette_groups.dungeon_main.clear();

  const auto load_status =
      manager->EnsureEditorAssetsLoaded(EditorType::kScreen);
  EXPECT_EQ(load_status.code(), absl::StatusCode::kFailedPrecondition)
      << load_status;
  EXPECT_NE(std::string(load_status.message()).find("dungeon palette 3"),
            std::string::npos)
      << load_status;

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* screen = static_cast<ScreenEditor*>(
      editor_set->GetExistingEditor(EditorType::kScreen));
  ASSERT_NE(screen, nullptr);
  EXPECT_FALSE(screen->IsRomBackedStateValid());
  EXPECT_FALSE(screen->HasPendingScreenChanges());

  constexpr uint32_t kUnrelatedOffset = 0x1234;
  constexpr uint8_t kUnrelatedValue = 0x5A;
  ASSERT_OK(
      manager->GetCurrentRom()->WriteByte(kUnrelatedOffset, kUnrelatedValue));
  ASSERT_OK(manager->SaveRom());
  EXPECT_EQ(ReadByteAt(rom_path, kUnrelatedOffset), kUnrelatedValue);
}

TEST(ScreenSaveStoplossTest,
     RomReplacementRefreshesLoadedScreenInPlaceBeforeEnabledGlobalSave) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_screen_replace_save");
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  ScopedDirectoryCleanup cleanup{temp_dir};
  const auto rom_path = temp_dir / "game.sfc";
  const auto project_path = temp_dir / "game.yaze";
  WriteScreenModelTestRom(rom_path, "BEFORE SCREEN RELOAD");
  WriteTestProject(project_path, rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));

  DisableRomWritesForTest();
  core::FeatureFlags::get().kSaveDungeonMaps = true;
  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->feature_flags = core::FeatureFlags::get();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();
  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  session->feature_flags = core::FeatureFlags::get();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* screen = editor_set->GetEditorAs<ScreenEditor>(EditorType::kScreen);
  ASSERT_NE(screen, nullptr);
  ASSERT_TRUE(screen->IsRomBackedStateValid());
  ASSERT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonMapCount(*screen), 14u);
  ASSERT_FALSE(screen->HasPendingScreenChanges());
  auto* const sheet0_before =
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(screen).sheet0;

  constexpr uint8_t kReplacementFloorByte = 0x10;
  const auto screen_index = static_cast<size_t>(EditorType::kScreen);
  // Full loading preloads every visible editor. This synthetic ROM has no
  // valid overworld, so limit the preload to the Screen editor under test.
  AppConfig screen_only_config;
  screen_only_config.startup_editor = "screen";
  manager->SetStartupLoadHints(screen_only_config);
  for (const auto mode : {AssetLoadMode::kLazy, AssetLoadMode::kFull}) {
    SCOPED_TRACE(mode == AssetLoadMode::kLazy ? "lazy replacement"
                                              : "full replacement");
    manager->SetAssetLoadMode(mode);
    WriteScreenModelTestRom(rom_path, "AFTER SCREEN RELOAD");
    // This successful-save fixture uses the supported vanilla Tile16 layout.
    WriteByteAt(rom_path, zelda3::kDungeonMapExpCheck, 0xB9);
    WriteByteAt(rom_path, zelda3::kDungeonMapFloors, kReplacementFloorByte);
    for (int dungeon = 0; dungeon < zelda3::kNumDungeons; ++dungeon) {
      WriteWordAt(rom_path, zelda3::kDungeonMapBossRooms + (dungeon * 2),
                  0xFFFF);
    }
    ASSERT_OK(manager->ReloadProjectRom());

    EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kScreen), screen);
    EXPECT_TRUE(screen->IsRomBackedStateValid());
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonMapCount(*screen), 14u);
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonFloorCount(*screen, 0),
              1);
    EXPECT_EQ(
        ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(screen).sheet0,
        sheet0_before);
    EXPECT_TRUE(session->editor_initialized[screen_index]);
    EXPECT_TRUE(session->editor_assets_loaded[screen_index]);
  }

  // Exercise the visible panel after replacement, including the populated
  // first floor and guarded empty states for the other synthetic dungeons.
  ImGui::NewFrame();
  ImGui::Begin("ScreenReloadDrawSafety");
  ScreenEditorSaveStoplossTestPeer::DrawDungeonMapsEditor(screen);
  ImGui::End();
  ImGui::Render();

  EXPECT_TRUE(core::FeatureFlags::get().kSaveDungeonMaps);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0x5A));
  ASSERT_OK(manager->SaveRom());

  EXPECT_EQ(ReadByteAt(rom_path, zelda3::kDungeonMapFloors),
            kReplacementFloorByte);
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x5A);
}

TEST(ScreenSaveStoplossTest,
     FailedRomReplacementPreservesLoadedScreenAfterAssetFailure) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_screen_replace_rollback");
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  ScopedDirectoryCleanup cleanup{temp_dir};
  const auto rom_path = temp_dir / "game.sfc";
  const auto project_path = temp_dir / "game.yaze";
  WriteScreenModelTestRom(rom_path, "SCREEN ROLLBACK OLD");
  WriteTestProject(project_path, rom_path);
  ASSERT_OK(manager->OpenRomOrProject(project_path.string()));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kScreen));

  auto* session = manager->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->game_data_loaded);
  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* screen = editor_set->GetEditorAs<ScreenEditor>(EditorType::kScreen);
  ASSERT_NE(screen, nullptr);
  ASSERT_TRUE(screen->IsRomBackedStateValid());
  auto* const sheet0_before =
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(screen).sheet0;
  Rom* const rom_before = manager->GetCurrentRom();

  // This ROM passes the 512 KiB file gate but cannot load palettes. A failed
  // replacement must leave the loaded screen usable, including bitmap owners.
  WriteTooSmallForAssetsTestRom(rom_path);
  const auto reload_status = manager->ReloadProjectRom();
  EXPECT_EQ(reload_status.code(), absl::StatusCode::kOutOfRange)
      << reload_status;
  EXPECT_NE(absl::AsciiStrToLower(reload_status.message()).find("palette"),
            std::string::npos)
      << reload_status;

  EXPECT_EQ(manager->GetCurrentRom(), rom_before);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_NE(manager->GetCurrentRom()->title().find("SCREEN ROLLBACK OLD"),
            std::string::npos);
  EXPECT_EQ(editor_set->GetExistingEditor(EditorType::kScreen), screen);
  EXPECT_TRUE(screen->IsRomBackedStateValid());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonMapCount(*screen), 14u);
  EXPECT_EQ(
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(screen).sheet0,
      sheet0_before);
  const size_t screen_index = EditorTypeIndex(EditorType::kScreen);
  EXPECT_TRUE(session->editor_initialized[screen_index]);
  EXPECT_TRUE(session->editor_assets_loaded[screen_index]);
  core::FeatureFlags::get().kSaveDungeonMaps = false;
  EXPECT_TRUE(screen->Save().ok());

  ImGui::NewFrame();
  ImGui::Begin("ScreenRollbackDrawSafety");
  ScreenEditorSaveStoplossTestPeer::DrawDungeonMapsEditor(screen);
  ImGui::End();
  ImGui::Render();
}

TEST(ScreenSaveStoplossTest,
     EveryPendingDomainBlocksLifecycleForBothScopeStates) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;

  const auto rom_path = MakeTempFilePath("yaze_pending_screen_save.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteTestRom(rom_path, "PENDING SCREEN");

  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  DisableRomWritesForTest();

  auto* project = manager->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.expected_hash.clear();

  auto* editor_set = manager->GetCurrentEditorSet();
  ASSERT_NE(editor_set, nullptr);
  auto* screen = editor_set->GetEditorAs<ScreenEditor>(EditorType::kScreen);
  ASSERT_NE(screen, nullptr);

  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(rom->dirty());

  constexpr uint32_t kPcOffset = 0x1234;
  constexpr uint8_t kPendingRomByte = 0xA5;

  enum class PendingDomain {
    kDungeonMap,
    kDungeonMapTile16,
    kTitle,
    kOverworld,
    kOverworldPalette
  };
  for (const PendingDomain domain :
       {PendingDomain::kDungeonMap, PendingDomain::kDungeonMapTile16,
        PendingDomain::kTitle, PendingDomain::kOverworld,
        PendingDomain::kOverworldPalette}) {
    SCOPED_TRACE(static_cast<int>(domain));
    ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(screen);
    switch (domain) {
      case PendingDomain::kDungeonMap:
        ScreenEditorSaveStoplossTestPeer::MarkDungeonMapModified(screen);
        break;
      case PendingDomain::kDungeonMapTile16:
        ScreenEditorSaveStoplossTestPeer::MarkDungeonMapTile16Modified(screen);
        break;
      case PendingDomain::kTitle:
        ScreenEditorSaveStoplossTestPeer::MarkTitleScreenModified(screen);
        break;
      case PendingDomain::kOverworld:
        ScreenEditorSaveStoplossTestPeer::MarkOverworldMapModified(screen);
        break;
      case PendingDomain::kOverworldPalette:
        ScreenEditorSaveStoplossTestPeer::MarkOverworldMapPaletteModified(
            screen);
        break;
    }

    ASSERT_TRUE(editor_set->HasPendingScreenChanges());
    EXPECT_EQ(screen->HasPendingDungeonMapChanges(),
              domain == PendingDomain::kDungeonMap);
    EXPECT_EQ(screen->HasPendingDungeonMapTile16Changes(),
              domain == PendingDomain::kDungeonMapTile16);
    EXPECT_EQ(screen->HasPendingTitleScreenChanges(),
              domain == PendingDomain::kTitle);
    EXPECT_EQ(screen->HasPendingOverworldMapChanges(),
              domain == PendingDomain::kOverworld ||
                  domain == PendingDomain::kOverworldPalette);
    EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
        manager->GetCurrentSessionIndex()));

    manager->Quit();
    ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
    EXPECT_NE(manager->GetPendingUnsavedSessionActionPrompt().find(
                  "unapplied Screen Editor edits"),
              std::string::npos);
    manager->CancelPendingUnsavedSessionAction();

    const auto autosave_status = manager->AutosaveActiveSession();
    EXPECT_EQ(autosave_status.code(), absl::StatusCode::kFailedPrecondition)
        << autosave_status;
    const bool expects_rom_backed = domain == PendingDomain::kDungeonMap ||
                                    domain == PendingDomain::kDungeonMapTile16;
    EXPECT_NE(std::string(autosave_status.message())
                  .find(expects_rom_backed ? "ROM-backed state is invalid"
                                           : "unsupported domains"),
              std::string::npos);

    auto* session = manager->session_coordinator()->GetActiveRomSession();
    ASSERT_NE(session, nullptr);
    session->backup_restore_pending = true;
    const auto discard_status = manager->DiscardPendingRomBackupRestore();
    EXPECT_EQ(discard_status.code(), absl::StatusCode::kFailedPrecondition)
        << discard_status;
    EXPECT_NE(std::string(discard_status.message())
                  .find("pending graphics, screen, dungeon, or palette edits"),
              std::string::npos);
    EXPECT_TRUE(session->backup_restore_pending);
    session->backup_restore_pending = false;

    ASSERT_OK(rom->WriteByte(kPcOffset, kPendingRomByte));
    for (const bool screen_scope_enabled : {false, true}) {
      core::FeatureFlags::get().kSaveDungeonMaps = screen_scope_enabled;
      const auto save_status = manager->SaveRom();

      EXPECT_EQ(save_status.code(), absl::StatusCode::kFailedPrecondition)
          << save_status;
      const std::string save_message(save_status.message());
      if (domain == PendingDomain::kDungeonMap ||
          domain == PendingDomain::kDungeonMapTile16) {
        // This peer marks map/Tile16 pending without loading valid ROM-backed
        // Screen assets. Enabling map writes must not admit that model.
        EXPECT_NE(save_message.find("ROM-backed state"), std::string::npos);
      } else {
        EXPECT_NE(save_message.find("unsupported domains"), std::string::npos);
      }
      EXPECT_EQ(ReadByteAt(rom_path, kPcOffset), 0x00);
      ASSERT_TRUE(rom->ReadByte(kPcOffset).ok());
      EXPECT_EQ(*rom->ReadByte(kPcOffset), kPendingRomByte);
      EXPECT_TRUE(editor_set->HasPendingScreenChanges());
    }
  }
}

TEST(ScreenSaveStoplossTest, DirectEditorSaveFailsClosedForEveryDomain) {
  ScreenEditor editor;

  const std::array mark_pending = {
      &ScreenEditorSaveStoplossTestPeer::MarkDungeonMapModified,
      &ScreenEditorSaveStoplossTestPeer::MarkDungeonMapTile16Modified,
      &ScreenEditorSaveStoplossTestPeer::MarkTitleScreenModified,
      &ScreenEditorSaveStoplossTestPeer::MarkOverworldMapModified,
      &ScreenEditorSaveStoplossTestPeer::MarkOverworldMapPaletteModified,
  };
  for (const auto mark : mark_pending) {
    ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&editor);
    mark(&editor);
    const auto status = editor.Save();
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  }
}

class ScreenMapSaveAdmissionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = MakeTempFilePath("yaze_screen_map_save_admission");
    ASSERT_TRUE(std::filesystem::create_directories(root_));
    source_ = root_ / "source.sfc";
    const auto project_path = root_ / "source.yaze";
    WriteAdmissibleScreenMapTestRom(source_, "MAP SAVE ADMISSION");
    WriteTestProject(project_path, source_);
    manager_ = std::make_unique<EditorManager>();
    InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager_->user_settings().prefs().backup_before_save = false;
    ASSERT_OK(manager_->OpenRomOrProject(project_path.string()));
    DisableRomWritesForTest();
    core::FeatureFlags::get().kSaveDungeonMaps = true;
    auto* project = manager_->GetCurrentProject();
    ASSERT_NE(project, nullptr);
    project->workspace_settings.backup_on_save = false;
    project->rom_metadata.expected_hash.clear();
    project->feature_flags = core::FeatureFlags::get();
    auto* session = manager_->session_coordinator()->GetActiveRomSession();
    ASSERT_NE(session, nullptr);
    session->feature_flags = core::FeatureFlags::get();
    ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kScreen));
    screen_ = manager_->GetCurrentEditorSet()->GetScreenEditor();
    ASSERT_NE(screen_, nullptr);
    ASSERT_TRUE(screen_->IsRomBackedStateValid());
    ASSERT_EQ(ScreenEditorSaveStoplossTestPeer::DungeonMapCount(*screen_), 14u);
    ASSERT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(screen_),
              0x01);
  }

  void TearDown() override {
    manager_.reset();
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  void EditFirstRoom() {
    ScreenEditorSaveStoplossTestPeer::EditLoadedFirstMapRoom(screen_, 0x02);
    ASSERT_TRUE(screen_->HasPendingDungeonMapChanges());
    ASSERT_TRUE(screen_->CanUndo());
  }

  FeatureFlagsGuard flags_;
  ScopedImGuiContext imgui_;
  gfx::NullRenderer renderer_;
  std::unique_ptr<EditorManager> manager_;
  std::filesystem::path root_;
  std::filesystem::path source_;
  ScreenEditor* screen_ = nullptr;
};

TEST_F(ScreenMapSaveAdmissionTest,
       MapOnlySaveAsReopensAndUndoAfterCommitCanBeSavedAgain) {
  EditFirstRoom();
  const auto source_hash = util::ComputeFileSha1Hex(source_.string());
  const auto destination = root_ / "saved.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_EQ(util::ComputeFileSha1Hex(source_.string()), source_hash);
  EXPECT_EQ(ReadByteAt(destination, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());
  ASSERT_TRUE(screen_->CanUndo());
  ASSERT_OK(screen_->Undo());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(screen_),
            0x01);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  ASSERT_OK(screen_->Redo());
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(screen_),
            0x02);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());

  manager_.reset();
  auto reopened = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*reopened, &renderer_);
  reopened->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(reopened->OpenRomOrProject(destination.string()));
  ASSERT_OK(reopened->EnsureEditorAssetsLoaded(EditorType::kScreen));
  auto* fresh_screen = reopened->GetCurrentEditorSet()->GetScreenEditor();
  ASSERT_NE(fresh_screen, nullptr);
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(fresh_screen),
            0x02);
}

TEST_F(ScreenMapSaveAdmissionTest,
       DirectSaveKeepsMapPendingUntilCoordinatedFileCommit) {
  EditFirstRoom();
  ASSERT_OK(screen_->Save());
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x01);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
}

TEST_F(ScreenMapSaveAdmissionTest,
       FailedFileCommitPreservesMapModelHistoryAndPendingForRetry) {
  EditFirstRoom();
  const auto memory_before = manager_->GetCurrentRom()->vector();
  {
    test::ScopedRomStagingFailure fault;
    const auto failed = manager_->SaveRom();
    EXPECT_FALSE(failed.ok());
    EXPECT_NE(failed.message().find("staging failure injected for testing"),
              absl::string_view::npos)
        << failed;
  }
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x01);
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), memory_before);
  EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LoadedFirstMapRoom(screen_),
            0x02);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());
}

TEST_F(ScreenMapSaveAdmissionTest,
       DisabledMixedAndUnfinishedMapEditsAreRefusedBeforeWriting) {
  EditFirstRoom();
  core::FeatureFlags::get().kSaveDungeonMaps = false;
  const auto disabled = manager_->SaveRom();
  EXPECT_EQ(disabled.code(), absl::StatusCode::kFailedPrecondition) << disabled;
  EXPECT_NE(disabled.message().find("disabled"), absl::string_view::npos);
  core::FeatureFlags::get().kSaveDungeonMaps = true;

  // Mixed map + Tile16 edits now save under the same Save Dungeon Maps scope.
  ScreenEditorSaveStoplossTestPeer::MarkDungeonMapTile16Modified(screen_);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_FALSE(screen_->HasPendingDungeonMapChanges());
  EXPECT_FALSE(screen_->HasPendingDungeonMapTile16Changes());

  // An unfinished in-progress edit still refuses before writing.
  ScreenEditorSaveStoplossTestPeer::EditLoadedFirstMapRoom(screen_, 0x03);
  ScreenEditorSaveStoplossTestPeer::StartUnfinishedDungeonMapEdit(screen_);
  const auto unfinished = manager_->SaveRom();
  EXPECT_EQ(unfinished.code(), absl::StatusCode::kFailedPrecondition)
      << unfinished;
  EXPECT_NE(unfinished.message().find("Finish the current"),
            absl::string_view::npos);
  ScreenEditorSaveStoplossTestPeer::CancelUnfinishedDungeonMapEdit(screen_);
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x02);
  EXPECT_TRUE(screen_->CanUndo());
}

TEST_F(ScreenMapSaveAdmissionTest,
       ChangedRomRefusesAndManagerRestoresGameDataOwner) {
  EditFirstRoom();
  auto* original_rom = manager_->GetCurrentRom();
  auto* original_data = manager_->GetCurrentGameData();
  const auto memory_before = original_rom->vector();
  const auto source_hash = util::ComputeFileSha1Hex(source_.string());
  Rom other_rom;
  ASSERT_OK(other_rom.LoadFromFile(source_.string()));
  screen_->set_rom(&other_rom);
  const auto wrong_rom = manager_->SaveRom();
  EXPECT_EQ(wrong_rom.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(wrong_rom.message().find("current ROM session"),
            absl::string_view::npos);
  screen_->set_rom(original_rom);
  zelda3::GameData other_data;
  screen_->SetGameData(&other_data);
  const auto wrong_data = screen_->Save();
  EXPECT_EQ(wrong_data.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(wrong_data.message().find("current ROM session"),
            absl::string_view::npos);
  EXPECT_EQ(original_rom->vector(), memory_before);
  EXPECT_EQ(util::ComputeFileSha1Hex(source_.string()), source_hash);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
  // Project-save preparation rebinds the active session's dependencies before
  // Screen Editor preflight, repairing the stale GameData pointer above.
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(screen_->game_data(), original_data);
  EXPECT_FALSE(screen_->HasPendingScreenChanges());
}

TEST_F(ScreenMapSaveAdmissionTest,
       ManifestConflictBlocksMapSaveWithAndWithoutBackingFile) {
  EditFirstRoom();
  auto* project = manager_->GetCurrentProject();
  ASSERT_NE(project, nullptr);
  ASSERT_OK(project->hack_manifest.LoadFromString(R"json({
    "manifest_version": 3,
    "protected_regions": {"regions": [
      {"start": "0x0AF039", "end": "0x0AF03A", "module": "Map hook"}
    ]}
  })json"));
  const auto blocked = manager_->SaveRom();
  EXPECT_EQ(blocked.code(), absl::StatusCode::kCancelled) << blocked;
  EXPECT_FALSE(manager_->pending_write_conflicts().empty());
  EXPECT_EQ(ReadByteAt(source_, zelda3::kDungeonMapDataStart), 0x01);
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());

  // With the original ROM file absent, diffing cannot identify changed
  // bytes. The preflight map plan must still protect the same ASM-owned cell.
  manager_->ClearPendingWriteConflicts();
  ASSERT_TRUE(std::filesystem::remove(source_));
  const auto destination = root_ / "blocked-without-source.sfc";
  const auto fallback_blocked = manager_->SaveRomAs(destination.string());
  EXPECT_EQ(fallback_blocked.code(), absl::StatusCode::kCancelled)
      << fallback_blocked;
  EXPECT_FALSE(manager_->pending_write_conflicts().empty());
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_TRUE(screen_->HasPendingDungeonMapChanges());
  EXPECT_TRUE(screen_->CanUndo());
}

TEST(ScreenSaveStoplossTest,
     InvalidStateSaveAndEmptyDungeonDrawMethodsFailClosed) {
  ScopedImGuiContext imgui;
  ScreenEditor editor;

  const auto save_status = editor.Save();
  EXPECT_EQ(save_status.code(), absl::StatusCode::kFailedPrecondition)
      << save_status;
  EXPECT_NE(std::string(save_status.message()).find("ROM-backed state"),
            std::string::npos);

  ImGui::NewFrame();
  ImGui::Begin("EmptyDungeonMapDrawSafety");
  ScreenEditorSaveStoplossTestPeer::DrawEmptyDungeonMapMethods(&editor);
  ImGui::End();
  ImGui::Render();
}

TEST(ScreenSaveStoplossTest,
     DirectTitleAndPauseMapSavesFailWithoutClearingPendingDomains) {
  ScreenEditor editor;

  ScreenEditorSaveStoplossTestPeer::MarkTitleScreenModified(&editor);
  const auto title_status =
      ScreenEditorSaveStoplossTestPeer::SaveTitleScreenToRom(&editor);
  EXPECT_EQ(title_status.code(), absl::StatusCode::kFailedPrecondition)
      << title_status;
  EXPECT_TRUE(editor.HasPendingTitleScreenChanges());

  ScreenEditorSaveStoplossTestPeer::MarkOverworldMapModified(&editor);
  ScreenEditorSaveStoplossTestPeer::MarkOverworldMapPaletteModified(&editor);
  const auto map_status =
      ScreenEditorSaveStoplossTestPeer::SaveOverworldMapToRom(&editor);
  EXPECT_EQ(map_status.code(), absl::StatusCode::kFailedPrecondition)
      << map_status;
  EXPECT_TRUE(
      ScreenEditorSaveStoplossTestPeer::HasPendingOverworldMapTileChanges(
          editor));
  EXPECT_TRUE(
      ScreenEditorSaveStoplossTestPeer::HasPendingOverworldMapPaletteChanges(
          editor));
  EXPECT_TRUE(editor.HasPendingOverworldMapChanges());
}

TEST(ScreenSaveStoplossTest, MutationUndoAndRedoRemarkEachDomainPending) {
  ScreenEditor dungeon_map_editor;
  ScreenEditorSaveStoplossTestPeer::CommitDungeonMapEdit(&dungeon_map_editor);
  ASSERT_TRUE(dungeon_map_editor.HasPendingDungeonMapChanges());

  ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&dungeon_map_editor);
  ASSERT_OK(dungeon_map_editor.Undo());
  EXPECT_TRUE(dungeon_map_editor.HasPendingDungeonMapChanges());

  ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&dungeon_map_editor);
  ASSERT_OK(dungeon_map_editor.Redo());
  EXPECT_TRUE(dungeon_map_editor.HasPendingDungeonMapChanges());

  ScreenEditor tile16_editor;
  ScreenEditorSaveStoplossTestPeer::CommitDungeonMapTile16Edit(&tile16_editor);
  ASSERT_TRUE(tile16_editor.HasPendingDungeonMapTile16Changes());

  ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&tile16_editor);
  ASSERT_OK(tile16_editor.Undo());
  EXPECT_TRUE(tile16_editor.HasPendingDungeonMapTile16Changes());

  ScreenEditorSaveStoplossTestPeer::ClearPendingChanges(&tile16_editor);
  ASSERT_OK(tile16_editor.Redo());
  EXPECT_TRUE(tile16_editor.HasPendingDungeonMapTile16Changes());
}

TEST(ScreenSaveStoplossTest, ReloadResetClearsRomBackedStateAndHistory) {
  ScopedTextureQueueClear texture_queue;
  ::testing::NiceMock<yaze::test::MockRenderer> renderer;
  ScreenEditor editor;
  ScreenEditorSaveStoplossTestPeer::PrimeRomBackedState(&editor);
  ASSERT_TRUE(ScreenEditorSaveStoplossTestPeer::HasReloadResidue(editor));
  const auto owners_before =
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(&editor);
  ScreenEditorSaveStoplossTestPeer::QueueBitmapOwners(owners_before);

  ScreenEditorSaveStoplossTestPeer::ResetRomBackedStateForLoad(&editor);

  EXPECT_FALSE(ScreenEditorSaveStoplossTestPeer::HasReloadResidue(editor));
  const auto owners_after =
      ScreenEditorSaveStoplossTestPeer::CaptureBitmapOwners(&editor);
  ScreenEditorSaveStoplossTestPeer::ExpectSameBitmapOwners(owners_before,
                                                           owners_after);

  // Process the actual queue after reset. Under ASan this catches any future
  // reset that frees a Bitmap owner still referenced by Arena.
  while (gfx::Arena::Get().HasPendingTextures()) {
    gfx::Arena::Get().ProcessTextureQueue(&renderer);
  }
}

TEST(ScreenSaveStoplossTest,
     RepeatedScreenModelCreateDoesNotAccumulatePaletteState) {
  ScopedImGuiContext imgui;
  ScopedTextureQueueClear texture_queue;

  const auto rom_path = MakeTempFilePath("yaze_screen_model_reload.sfc");
  ScopedFileCleanup cleanup{rom_path};
  WriteScreenModelTestRom(rom_path);

  Rom rom;
  ASSERT_OK(rom.LoadFromFile(rom_path.string()));
  zelda3::GameData game_data(&rom);
  PopulateTitleScreenTestGameData(&game_data);
  ScreenEditor editor(&rom);

  for (int load = 0; load < 2; ++load) {
    if (load != 0) {
      ScreenEditorSaveStoplossTestPeer::ResetRomBackedStateForLoad(&editor);
    }
    ASSERT_OK(ScreenEditorSaveStoplossTestPeer::CreateTitleScreenModel(
        &editor, &rom, &game_data));
    ASSERT_OK(ScreenEditorSaveStoplossTestPeer::CreateOverworldMapModel(&editor,
                                                                        &rom));
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::TitleScreenPaletteSize(editor),
              64u);
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::LightWorldPaletteSize(editor),
              128u);
    EXPECT_EQ(ScreenEditorSaveStoplossTestPeer::DarkWorldPaletteSize(editor),
              128u);
  }
}

// --- File > Close ROM / Revert to Saved -----------------------------------

TEST(EditorManagerFileLifecycleTest, CloseRomClosesTheOnlyCleanSession) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_close_rom_clean");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "close.sfc";
  WriteTestRom(rom_path, "CLOSE ROM");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  ASSERT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_TRUE(manager->CanCloseRom());

  manager->CloseRom();

  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 0u);
  EXPECT_EQ(manager->GetCurrentRom(), nullptr);
  EXPECT_FALSE(manager->CanCloseRom());
  EXPECT_FALSE(manager->CanRevertRom());
}

TEST(EditorManagerFileLifecycleTest, CloseRomAsksBeforeDiscardingEdits) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_close_rom_dirty");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "close_dirty.sfc";
  WriteTestRom(rom_path, "CLOSE DIRTY");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));
  ASSERT_TRUE(rom->dirty());

  manager->CloseRom();

  // The confirmation is pending; nothing is closed yet.
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager->GetPendingUnsavedSessionActionContinueLabel(),
            "Close Without Saving");
  EXPECT_EQ(manager->GetPendingUnsavedSessionActionSaveLabel(),
            "Save Work & Close ROM");

  manager->CancelPendingUnsavedSessionAction();
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);

  manager->CloseRom();
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(manager->GetActiveSessionCount(), 0u);
  EXPECT_EQ(manager->GetCurrentRom(), nullptr);
  // Discarding never touches the file on disk.
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);
}

TEST(EditorManagerFileLifecycleTest,
     RevertRomToSavedDiscardsEditsAfterConfirm) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_revert_rom_dirty");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "revert.sfc";
  WriteTestRom(rom_path, "REVERT DIRTY");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));
  ASSERT_TRUE(manager->CanRevertRom());
  Rom* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));

  ASSERT_OK(manager->RevertRomToSaved());
  ASSERT_TRUE(manager->HasPendingUnsavedSessionAction());
  // Saving then reloading would be a no-op, so no save button is offered.
  EXPECT_EQ(manager->GetPendingUnsavedSessionActionSaveLabel(), "");
  EXPECT_EQ(manager->GetPendingUnsavedSessionActionContinueLabel(),
            "Discard Edits & Revert");
  // Still the edited bytes while the prompt is up.
  ASSERT_TRUE(manager->GetCurrentRom()->ReadByte(0x1234).ok());
  EXPECT_EQ(*manager->GetCurrentRom()->ReadByte(0x1234), 0xA5);

  manager->ConfirmPendingUnsavedSessionActionDiscardAndContinue();

  Rom* reverted = manager->GetCurrentRom();
  ASSERT_NE(reverted, nullptr);
  EXPECT_EQ(manager->GetActiveSessionCount(), 1u);
  ASSERT_TRUE(reverted->ReadByte(0x1234).ok());
  EXPECT_EQ(*reverted->ReadByte(0x1234), 0x00);
  EXPECT_FALSE(reverted->dirty());
  EXPECT_EQ(ReadByteAt(rom_path, 0x1234), 0x00);
}

TEST(EditorManagerFileLifecycleTest, RevertCleanRomPicksUpDiskChanges) {
  FeatureFlagsGuard guard;
  ScopedImGuiContext imgui;

  auto renderer = std::make_unique<gfx::NullRenderer>();
  auto manager = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  const auto temp_dir = MakeTempFilePath("yaze_revert_rom_clean");
  ScopedDirectoryCleanup cleanup{temp_dir};
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  const auto rom_path = temp_dir / "revert_clean.sfc";
  WriteTestRom(rom_path, "REVERT CLEAN");
  ASSERT_OK(manager->OpenRomOrProject(rom_path.string()));

  // Another tool (assembler, emulator) rewrote the file on disk.
  WriteByteAt(rom_path, 0x2000, 0x5A);

  // No unsaved work: revert runs immediately without a prompt.
  ASSERT_OK(manager->RevertRomToSaved());
  EXPECT_FALSE(manager->HasPendingUnsavedSessionAction());
  Rom* reverted = manager->GetCurrentRom();
  ASSERT_NE(reverted, nullptr);
  ASSERT_TRUE(reverted->ReadByte(0x2000).ok());
  EXPECT_EQ(*reverted->ReadByte(0x2000), 0x5A);
  EXPECT_FALSE(reverted->dirty());
}

}  // namespace
}  // namespace yaze::editor
