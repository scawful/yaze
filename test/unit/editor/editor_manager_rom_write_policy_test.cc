#include "unit/editor/editor_manager_rom_write_policy_test_support.h"

namespace yaze::editor {
namespace {

using namespace rom_write_policy_test_support;

#if defined(YAZE_WITH_JSON)
TEST_F(CoordinatedSourceSaveTest, FirstCleanSaveBindsUneditedProjectOnce) {
  producer_file_ = cleanup_.path / "producer.json";
  Write(producer_file_, "{}");
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  ASSERT_FALSE(std::filesystem::exists(receipt_));
  const auto original_rom = ReadText(source_);
  ASSERT_OK(manager_->SaveCurrentSession(/*allow_dialogs=*/false));
  const auto committed = ReadText(receipt_);
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
  EXPECT_EQ(ReadText(source_), original_rom);
  ASSERT_OK(manager_->SaveCurrentSession(/*allow_dialogs=*/false));
  EXPECT_EQ(ReadText(receipt_), committed);

  Write(source_, original_rom + "external change");
  EXPECT_FALSE(manager_->SaveCurrentSession(/*allow_dialogs=*/false).ok());
  EXPECT_EQ(ReadText(receipt_), committed);
  EXPECT_EQ(ReadText(source_), original_rom + "external change");
}

TEST_F(CoordinatedSourceSaveTest,
       NormalSavePublishesOneMixedGenerationAndUndo) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(false, true));
  const auto disk_before = ReadText(source_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  session->game_data.spriteset_ids[0x0C][2] = 0x55;
  core::FeatureFlags::get().kSaveGfxGroups = true;
  ASSERT_TRUE(session->HasPendingGfxGroupChanges());
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(session->HasPendingGfxGroupChanges());
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  auto expected = disk_before;
  expected[0x200 + 0x200] = 0x5A;
  expected[0x200 + 0x5B57 + 0x0C * 4 + 2] = 0x55;
  EXPECT_EQ(ReadText(source_), expected);  // Includes exact copier header.
  auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xFE).pixels[0], 7);
  EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash,
            util::ComputeRomHash(manager_->GetCurrentRom()->data(),
                                 manager_->GetCurrentRom()->size()));
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_EQ(receipt.at("generation"), 1u);
  ExpectArtifact(receipt, "rom", source_);
  ExpectArtifact(receipt, "project", manager_->GetCurrentProject()->filepath);
  const auto context = core::GetNativeSaveContext(
      source_.string(), manager_->GetCurrentProject()->filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  EXPECT_EQ(ReadReceipt(context->path).at("state"), "committed");
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
  ASSERT_OK(graphics_->Undo());
  EXPECT_EQ(graphics_->game_data()->sheet_store.Sheet(0xFE)[0], 2);
  ASSERT_OK(graphics_->Redo());
  EXPECT_EQ(graphics_->game_data()->sheet_store.Sheet(0xFE)[0], 7);
}

// With GfxSheetSource selected, SaveRomInternal dispatches to SaveProject().
// The lease "Save Anyway" must cover that project save and stay single-use.
TEST_F(CoordinatedSourceSaveTest,
       LeaseSaveAnywayCompletesSourceSelectedProjectSaveOnce) {
#if defined(_WIN32)
  GTEST_SKIP() << "ProjectEditorLock is unimplemented on Windows by design "
                  "(project_editor_lock.cc returns UNIMPLEMENTED)";
#endif
  editor_lock_file_ = ".rom-editor.lock";
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  ASSERT_TRUE(core::GfxSheetSource::Selected(*manager_->GetCurrentProject()));
  const auto lock_path = cleanup_.path / ".rom-editor.lock";
  ASSERT_TRUE(std::filesystem::exists(lock_path));
  Write(core::ProjectEditorLock::LeaseSidecarPath(lock_path),
        "{\"token\":\"lease-source-1\",\"owner\":\"agent-harness\","
        "\"pid\":4242,\"ttl_seconds\":60,"
        "\"granted_at\":\"2026-11-27T00:00:00+00:00\","
        "\"expires_at\":\"2099-01-01T12:34:56+00:00\","
        "\"expires_epoch_ms\":4102490096000}");

  const auto disk_before = ReadText(source_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  const absl::Status paused = manager_->SaveRom();
  EXPECT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  EXPECT_EQ(ReadText(source_), disk_before);

  const Toast* action_toast = nullptr;
  for (size_t i = 0; i < manager_->toast_manager()->pending_count(); ++i) {
    const Toast* candidate = manager_->toast_manager()->GetPendingToast(i);
    if (candidate != nullptr && candidate->action_label == "Save Anyway" &&
        candidate->on_action) {
      action_toast = candidate;
    }
  }
  ASSERT_NE(action_toast, nullptr);
  action_toast->on_action();

  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  auto expected = disk_before;
  expected[0x200] = 0x5A;
  EXPECT_EQ(ReadText(source_), expected);
  auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xFE).pixels[0], 7);
  EXPECT_TRUE(core::ProjectEditorLock::ReadActiveLease(lock_path).has_value());

  // The bypass was consumed: the still-active lease blocks the next save.
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x201, 0x5B));
  const absl::Status blocked = manager_->SaveRom();
  EXPECT_EQ(blocked.code(), absl::StatusCode::kCancelled) << blocked;
  EXPECT_EQ(ReadText(source_), expected);
}

// Ordinary File > Save (SaveCurrentSession -> SaveProject) must offer the same
// single-use "Save Anyway" as SaveRom, and a non-interactive save must refuse.
TEST_F(CoordinatedSourceSaveTest,
       OrdinarySaveOffersSaveAnywayOnActiveLeaseAndRefusesWithoutDialogs) {
#if defined(_WIN32)
  GTEST_SKIP() << "ProjectEditorLock is unimplemented on Windows by design "
                  "(project_editor_lock.cc returns UNIMPLEMENTED)";
#endif
  editor_lock_file_ = ".rom-editor.lock";
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  ASSERT_TRUE(core::GfxSheetSource::Selected(*manager_->GetCurrentProject()));
  const auto lock_path = cleanup_.path / ".rom-editor.lock";
  ASSERT_TRUE(std::filesystem::exists(lock_path));
  Write(core::ProjectEditorLock::LeaseSidecarPath(lock_path),
        "{\"token\":\"lease-source-2\",\"owner\":\"agent-harness\","
        "\"pid\":4242,\"ttl_seconds\":60,"
        "\"granted_at\":\"2026-11-27T00:00:00+00:00\","
        "\"expires_at\":\"2099-01-01T12:34:56+00:00\","
        "\"expires_epoch_ms\":4102490096000}");

  const auto disk_before = ReadText(source_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  const auto find_action_toast = [&]() -> const Toast* {
    const Toast* found = nullptr;
    for (size_t i = 0; i < manager_->toast_manager()->pending_count(); ++i) {
      const Toast* candidate = manager_->toast_manager()->GetPendingToast(i);
      if (candidate != nullptr && candidate->action_label == "Save Anyway" &&
          candidate->on_action) {
        found = candidate;
      }
    }
    return found;
  };

  // Non-interactive: raw refusal, no dialog, nothing written.
  const absl::Status refused = manager_->SaveCurrentSession(false);
  EXPECT_FALSE(refused.ok());
  EXPECT_FALSE(absl::IsCancelled(refused)) << refused;
  EXPECT_EQ(find_action_toast(), nullptr);
  EXPECT_EQ(ReadText(source_), disk_before);

  // Interactive: Cancelled with a Save Anyway toast; disk untouched.
  const absl::Status paused = manager_->SaveCurrentSession(true);
  EXPECT_EQ(paused.code(), absl::StatusCode::kCancelled) << paused;
  EXPECT_EQ(ReadText(source_), disk_before);
  const Toast* action_toast = find_action_toast();
  ASSERT_NE(action_toast, nullptr);
  EXPECT_EQ(action_toast->type, ToastType::kWarning);
  EXPECT_NE(action_toast->message.find("agent-harness"), std::string::npos);

  // Save Anyway retries the save and succeeds once.
  action_toast->on_action();
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  auto expected = disk_before;
  expected[0x200] = 0x5A;
  EXPECT_EQ(ReadText(source_), expected);
  EXPECT_TRUE(core::ProjectEditorLock::ReadActiveLease(lock_path).has_value());

  // The bypass was consumed: the still-active lease blocks the next save.
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x201, 0x5B));
  const absl::Status blocked = manager_->SaveCurrentSession(true);
  EXPECT_EQ(blocked.code(), absl::StatusCode::kCancelled) << blocked;
  EXPECT_EQ(ReadText(source_), expected);
}

TEST_F(CoordinatedSourceSaveTest,
       NormalSaveReceiptSurvivesColdReopenWithHashAdoption) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/false, /*headered=*/true,
                                      /*adopt_hash_on_open=*/true));
  const std::filesystem::path project_path =
      manager_->GetCurrentProject()->filepath;
  const auto before = ReadText(source_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  ASSERT_OK(manager_->SaveCurrentSession());

  const auto saved_rom = ReadText(source_);
  const auto saved_descriptor = ReadText(project_path);
  const auto saved_receipt = ReadText(receipt_);
  ASSERT_NE(saved_rom, before);
  EXPECT_EQ(saved_rom.substr(0, 0x200), before.substr(0, 0x200));
  const auto* rom = manager_->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash,
            util::ComputeSha1Hex(rom->data(), rom->size()));

  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager_->OpenRomOrProject(project_path.string()));
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  EXPECT_EQ(manager_->GetCurrentRom()->vector()[0x200], 0x5A);
  EXPECT_EQ(ReadText(source_), saved_rom);
  EXPECT_EQ(ReadText(project_path), saved_descriptor);
  EXPECT_EQ(ReadText(receipt_), saved_receipt);
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_TRUE(receipt.at("bindings_complete"));
  ExpectArtifact(receipt, "project", project_path);
  ExpectArtifact(receipt, "rom", source_);
}

TEST_F(CoordinatedSourceSaveTest, NativeTerrainAndSourcePixelsPublishTogether) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  auto* rom = manager_->GetCurrentRom();
  const auto baseline = rom->vector();
  const auto layout = rom->InspectLyraLayout();
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(layout));
  const auto tile16 =
      std::find_if(layout.entries.begin(), layout.entries.end(),
                   [](const auto& row) { return row.id == 400; });
  ASSERT_NE(tile16, layout.entries.end());
  auto terrain = baseline;
  terrain[tile16->pc_address] = 1;
  ASSERT_OK(rom->CommitNativeTerrainImage(baseline, std::move(terrain)));
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(rom->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(source_.string()));
  EXPECT_EQ(reopened.vector()[tile16->pc_address], 1);
  EXPECT_TRUE(
      rom::IsNativeSpecialOverworldLayout(reopened.InspectLyraLayout()));
  auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xFE).pixels[0], 7);
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
  // The ROM's graphics payload and every legacy pointer row remain exact.
  EXPECT_TRUE(std::equal(baseline.begin() + 0x80000, baseline.begin() + 0xE0000,
                         reopened.vector().begin() + 0x80000));
  const zelda3::GfxSheetPointerTables tables;
  for (auto at : {tables.bank, tables.high, tables.low})
    EXPECT_TRUE(std::equal(baseline.begin() + at,
                           baseline.begin() + at + zelda3::kGfxSheetCount,
                           reopened.vector().begin() + at));
}

// Vanilla sheet IDs below $DF cannot be bound in a graphics source. A
// source-bound project saves their edits into the ROM in place, never moving
// the stream or its pointer row.
TEST_F(CoordinatedSourceSaveTest, SharedRomSheetSavesInPlaceAndReopens) {
  ASSERT_NO_FATAL_FAILURE(
      ExpectSharedSheetSavesInPlace(/*native=*/false, /*source_edit=*/true));
}

TEST_F(CoordinatedSourceSaveTest, SharedRomSheetAloneSavesInPlace) {
  ASSERT_NO_FATAL_FAILURE(
      ExpectSharedSheetSavesInPlace(/*native=*/true, /*source_edit=*/false));
}

TEST_F(CoordinatedSourceSaveTest, NativeSharedRomSheetSavesInPlaceAndReopens) {
  ASSERT_NO_FATAL_FAILURE(
      ExpectSharedSheetSavesInPlace(/*native=*/true, /*source_edit=*/true));
}

TEST_F(CoordinatedSourceSaveTest, SharedRomSheetGrowthIsRefused) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  const auto before = ReadText(source_);
  const auto spec = ReadText(spec_);
  constexpr uint16_t kShared = 0x07;
  // Noise in every pixel cannot compress into the original stream.
  std::vector<uint8_t> noise(4096);
  uint32_t state = 0x12345678u;
  for (auto& px : noise) {
    state = state * 1664525u + 1013904223u;
    px = static_cast<uint8_t>(state >> 29);
  }
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintSheet(graphics_, kShared,
                                                           noise));
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
  const auto status = manager_->SaveCurrentSession();
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()),
              ::testing::HasSubstr("no graphics free space is registered"));
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_TRUE(graphics_->HasPendingRomGraphicsChanges());
  EXPECT_TRUE(graphics_->HasPendingSourceChanges());
  EXPECT_EQ(graphics_->game_data()->sheet_store.Sheet(kShared)[1], noise[1]);
}

TEST_F(CoordinatedSourceSaveTest,
       SharedRomSheetGrowsAndRelocatesSyncingBank23AndPreservingDfPlus) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  auto project = *manager_->GetCurrentProject();
  auto bytes = manager_->GetCurrentRom()->vector();
  graphics_ = nullptr;
  manager_.reset();

  // Turn the native fixture ROM into an unpatched Bank $23 project ROM
  // (rows 0..$DE mirrored from Bank $00, no JSL at $00:E772/$00:E78F), with
  // extended sheet $EC inside graphics_sheet_regions.allocation_regions.
  const zelda3::GfxSheetPointerTables vanilla;
  const uint32_t bank23 = SnesToPc(0x23FD00);
  const uint32_t high23 = SnesToPc(0x23FE00);
  const uint32_t low23 = SnesToPc(0x23FF00);
  for (uint16_t row = 0; row < zelda3::kGfxSheetCount; ++row) {
    bytes[bank23 + row] = bytes[vanilla.bank + row];
    bytes[high23 + row] = bytes[vanilla.high + row];
    bytes[low23 + row] = bytes[vanilla.low + row];
  }
  const auto ec_data =
      test::MakeTestSheetContents(0x2EC, zelda3::kGfxSheet3bppBytes);
  int ec_size = 0;
  auto ec_encoded = gfx::HyruleMagicCompress(
      ec_data.data(), static_cast<int>(ec_data.size()), &ec_size, /*flag=*/0);
  ec_encoded.resize(ec_size);
  constexpr uint32_t kEcPc = 0x118000;
  std::copy(ec_encoded.begin(), ec_encoded.end(), bytes.begin() + kEcPc);
  test::SetTestSheetPointer(bytes, 0xEC, kEcPc, /*fast_rom=*/true,
                            {bank23, high23, low23});
  Write(source_, std::string(bytes.begin(), bytes.end()));

  // Include Core/gfx_sheet_table.asm reservation over Bank $23 tables so
  // PrepareRomSave also exercises verified Bank $00 <-> Bank $23 stripping.
  std::filesystem::create_directories(cleanup_.path / "Roms");
  Write(cleanup_.path / "Roms/hack_manifest.json", R"json({
  "manifest_version": 3,
  "protected_regions": {
    "regions": [
      {
        "start": "0x23FC00",
        "end": "0x248000",
        "size": 1024,
        "hook_count": 0,
        "module": "Core/gfx_sheet_table.asm reservation"
      }
    ]
  },
  "owned_banks": {
    "banks": [
      {"bank": "0x23", "bank_start": "0x238000", "bank_end": "0x23FFFF",
       "ownership": "shared"}
    ]
  },
  "graphics_sheet_regions": {
    "allocation_regions": [
      {"start": "0x238000", "end": "0x23C000"}
    ]
  }
})json");
  project.hack_manifest_file = "Roms/hack_manifest.json";
  project.rom_metadata.expected_hash =
      util::ComputeRomHash(bytes.data(), bytes.size());
  ASSERT_OK(project.Save());

  manager_ = std::make_unique<EditorManager>();
  InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager_->user_settings().prefs().backup_before_save = false;
  ASSERT_OK(manager_->OpenRomOrProject(project.filepath));
  DisableRomWritesForTest();
  ASSERT_OK(manager_->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  graphics_ = manager_->GetCurrentEditorSet()->GetGraphicsEditor();
  ASSERT_NE(graphics_, nullptr);
  ASSERT_TRUE(graphics_->game_data()->gfx_sheet_table.expanded_from_rom_data);
  core::FeatureFlags::get().kSaveGraphicsSheet = true;

  constexpr uint16_t kShared = 0x07;
  constexpr uint16_t kUnaffected = 0x20;
  const auto unaffected_before =
      zelda3::ReadGfxSheetData(*manager_->GetCurrentRom(), kUnaffected);
  ASSERT_TRUE(unaffected_before.ok()) << unaffected_before.status();

  std::vector<uint8_t> noise(4096);
  uint32_t state = 0x12345678u;
  for (auto& px : noise) {
    state = state * 1664525u + 1013904223u;
    px = static_cast<uint8_t>(state >> 29);
  }
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintSheet(graphics_, kShared,
                                                           noise));
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
  ASSERT_OK(manager_->SaveCurrentSession());

  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  EXPECT_FALSE(graphics_->HasPendingRomGraphicsChanges());

  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(source_.string()));
  EXPECT_TRUE(
      rom::IsNativeSpecialOverworldLayout(reopened.InspectLyraLayout()));

  // Relocated stream stays inside allocation_regions past $EC and syncs both
  // Bank $00 and Bank $23 pointer rows identically.
  auto extent0 = zelda3::ReadGfxSheetExtent(reopened, kShared, vanilla);
  ASSERT_TRUE(extent0.ok()) << extent0.status();
  auto extent23 =
      zelda3::ReadGfxSheetExtent(reopened, kShared, {bank23, high23, low23});
  ASSERT_TRUE(extent23.ok()) << extent23.status();
  EXPECT_EQ(extent0->pc, extent23->pc);
  EXPECT_GE(extent0->pc, kEcPc + static_cast<uint32_t>(ec_size));
  EXPECT_LT(extent0->pc + extent0->stored_size, 0x11C000u);
  for (uint16_t row = 0; row < zelda3::kGfxSheetCount; ++row) {
    EXPECT_EQ(reopened.data()[bank23 + row],
              reopened.data()[vanilla.bank + row]);
    EXPECT_EQ(reopened.data()[high23 + row],
              reopened.data()[vanilla.high + row]);
    EXPECT_EQ(reopened.data()[low23 + row], reopened.data()[vanilla.low + row]);
  }

  // Cold GameData::LoadGraphics sees the relocated sheet, preserved $EC, and
  // untouched sheet 0x20.
  auto reloaded = std::make_unique<zelda3::GameData>();
  ASSERT_TRUE(zelda3::LoadGraphics(reopened, *reloaded).ok());
  EXPECT_TRUE(reloaded->gfx_sheet_table.expanded_from_rom_data);
  EXPECT_EQ(*zelda3::ReadGfxSheetData(reopened, kShared, vanilla),
            gfx::IndexedToSnesSheet(noise, /*bpp=*/3));
  EXPECT_EQ(*zelda3::ReadGfxSheetData(reopened, kUnaffected, vanilla),
            *unaffected_before);
  const auto ec_span = reloaded->sheet_store.Sheet(0xEC);
  EXPECT_EQ(std::vector<uint8_t>(ec_span.begin(), ec_span.end()),
            gfx::SnesTo8bppSheet(ec_data, /*bpp=*/3));

  auto source = core::GfxSheetSource::Load(*manager_->GetCurrentProject());
  ASSERT_TRUE(source.ok()) << source.status();
  EXPECT_EQ(source->sheets().at(0xFE).pixels[0], 7);
}

TEST_F(CoordinatedSourceSaveTest, ExternalRomConflictRetainsEveryDraft) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto spec = ReadText(spec_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  auto external = ReadText(source_);
  external[0x300] = 0x33;
  Write(source_, external);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_EQ(ReadText(source_), external);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  ExpectDraft();
}

TEST_F(CoordinatedSourceSaveTest,
       PublicationLockPathFailureRollsBackCandidate) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  const auto before = ReadText(source_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto spec = ReadText(spec_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  session->game_data.spriteset_ids[0x0C][2] = 0x55;
  core::FeatureFlags::get().kSaveGfxGroups = true;
  const auto pending_rom = session->rom.vector();
  std::filesystem::create_symlink(
      source_,
      spec_.parent_path() / core::kSourceArtifactPublicationLockBasename);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  ExpectDraft();
  EXPECT_EQ(session->rom.vector(), pending_rom);
  EXPECT_TRUE(session->HasPendingGfxGroupChanges());
}

TEST_F(CoordinatedSourceSaveTest, ScratchDraftRefusesBeforeAnyWrite) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  const auto before = ReadText(source_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto spec = ReadText(spec_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::CaptureScratch(graphics_));
  // Capture and Undo normally publish immediately. An external library edit
  // makes Undo's CAS flush fail, leaving the actual recoverable pending draft.
  const auto scratch_path = cleanup_.path / "appdata/GraphicsScratch.json";
  const auto external_scratch = ReadText(scratch_path) + " ";
  Write(scratch_path, external_scratch);
  EXPECT_FALSE(graphics_->Undo().ok());
  ASSERT_TRUE(graphics_->HasPendingScratchChanges());
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_TRUE(graphics_->HasPendingScratchChanges());
  EXPECT_EQ(ReadText(scratch_path), external_scratch);
  ExpectDraft();
}

TEST_F(CoordinatedSourceSaveTest, NativeMovedPotRetriesAndReopens) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(true, false, false, /*filled_pot=*/true));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  core::FeatureFlags::get().dungeon.kSavePotItems = true;
  auto& room = dungeon->rooms()[0x97];
  room.LoadPotItems();
  ASSERT_EQ(room.GetPotItems().size(), 1u);
  room.GetPotItems().front().position = 0x0F34;
  room.MarkPotItemsDirty();

  // Source-backed projects publish the ROM and descriptor together. Conflict
  // with the loaded disk baseline after the candidate has been serialized.
  const auto before = ReadText(source_);
  auto external = before;
  external[0x300] ^= 1;
  Write(source_, external);
  ASSERT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_TRUE(room.pot_items_dirty());
  EXPECT_TRUE(ReadText(source_) == external);
  Write(source_, before);

  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(room.pot_items_dirty());
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(source_.string()));
  zelda3::Room saved(0x97, &reopened);
  saved.LoadPotItems();
  ASSERT_EQ(saved.GetPotItems().size(), 1u);
  EXPECT_EQ(saved.GetPotItems().front().position, 0x0F34);
  EXPECT_EQ(saved.GetPotItems().front().item, 0x09);
  auto expected = before;
  expected[0x2E0526] = 0x34;
  expected[0x2E0527] = 0x0F;
  EXPECT_TRUE(ReadText(source_) == expected);
}

TEST_F(CoordinatedSourceSaveTest, NativeTorchRetriesAndReopens) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  core::FeatureFlags::get().dungeon.kSaveTorches = true;
  auto& room = dungeon->rooms()[0x99];
  room.LoadTorches();
  zelda3::RoomObject torch(0x150, 10, 20, 0, 1);
  torch.set_options(zelda3::ObjectOption::Torch);
  torch.set_torch_reserved_bit(1);
  torch.lit_ = true;
  room.AddTileObject(torch);
  const auto before = ReadText(source_);
  auto external = before;
  external[0x300] ^= 1;
  Write(source_, external);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_TRUE(room.torches_dirty());
  EXPECT_TRUE(ReadText(source_) == external);

  Write(source_, before);
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(room.torches_dirty());
  auto expected = before;
  expected[zelda3::kTorchesLengthPointer] = 6;
  const unsigned char record[] = {0x99, 0, 0x14, 0xEA, 0xFF, 0xFF};
  std::copy(std::begin(record), std::end(record),
            expected.begin() + zelda3::kTorchData);
  EXPECT_TRUE(ReadText(source_) == expected);
  Rom reopened;
  ASSERT_OK(reopened.LoadFromFile(source_.string()));
  zelda3::Room saved(0x99, &reopened);
  saved.LoadTorches();
  const auto& objects = saved.GetTileObjects();
  ASSERT_EQ(objects.size(), 1u);
  EXPECT_EQ(objects[0].x(), 10);
  EXPECT_EQ(objects[0].y(), 20);
  EXPECT_EQ(objects[0].GetLayerValue(), 1);
  EXPECT_TRUE(objects[0].lit_);
  EXPECT_EQ(objects[0].torch_reserved_bit(), 1);
}

TEST_F(CoordinatedSourceSaveTest, UnsupportedNativeDungeonDraftIsNotDropped) {
  ASSERT_NO_FATAL_FAILURE(OpenSources(/*native=*/true));
  const auto before = ReadText(source_);
  const auto spec = ReadText(spec_);
  ASSERT_OK(GraphicsEditorSaveStoplossTestPeer::PaintPixel(graphics_, 7, 0xFE));
  auto* dungeon = manager_->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
      EditorType::kDungeon);
  ASSERT_NE(dungeon, nullptr);
  dungeon->rooms()[0].MarkBlocksDirty();
  const auto status = manager_->SaveCurrentSession();
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), ::testing::HasSubstr("blocks"));
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_TRUE(dungeon->rooms()[0].blocks_dirty());
  EXPECT_TRUE(graphics_->HasPendingSourceChanges());
}

TEST_F(CoordinatedSourceSaveTest, ReceiptFailureRetriesCompletionOnly) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  ASSERT_NO_FATAL_FAILURE(Edit());
  ASSERT_TRUE(std::filesystem::create_directory(receipt_));
  const auto status = manager_->SaveCurrentSession();
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()),
              ::testing::HasSubstr("receipt is unavailable"));
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  EXPECT_TRUE(session->native_save_completion_pending);
  EXPECT_FALSE(session->rom.dirty());
  EXPECT_FALSE(graphics_->HasPendingSourceChanges());
  const auto rom = ReadText(source_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto spec = ReadText(spec_);
  ASSERT_TRUE(std::filesystem::remove(receipt_));
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(session->native_save_completion_pending);
  EXPECT_EQ(ReadText(source_), rom);
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
}

TEST_F(CoordinatedSourceSaveTest, RawProjectDraftRefusesBeforeAnyWrite) {
  ASSERT_NO_FATAL_FAILURE(OpenSources());
  const auto before = ReadText(source_);
  const auto spec = ReadText(spec_);
  ASSERT_NO_FATAL_FAILURE(Edit());
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  session->project_file_editor_state.initialized = true;
  session->project_file_editor_state.modified = true;
  manager_->project_file_editor()->RestoreState(
      session->project_file_editor_state, manager_->GetCurrentProject());
  EXPECT_FALSE(manager_->SaveProject().ok());
  EXPECT_EQ(ReadText(source_), before);
  EXPECT_EQ(ReadText(spec_), spec);
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  ExpectDraft();
}

TEST_F(NativeSaveReceiptIntegrationTest,
       PreparationDoesNotPublishOrAdvanceNativeSaveGeneration) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto disk_rom = ReadText(source_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  const auto receipt = ReadText(receipt_);
  const auto context = ReadText(context_);
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto pending_rom = manager_->GetCurrentRom()->vector();
  {
    auto prepared =
        EditorManagerProjectSaveBindingTestPeer::PrepareRomSave(*manager_);
    ASSERT_TRUE(prepared.ok()) << prepared.status();
    EXPECT_EQ((*prepared)->rom->vector(), pending_rom);
    auto artifacts = RomFileManager::PrepareSaveArtifacts((*prepared)->rom,
                                                          source_, disk_rom);
    ASSERT_TRUE(artifacts.ok()) << artifacts.status();
    ASSERT_EQ(artifacts->updates.size(), 1u);
    EXPECT_NE(artifacts->updates[0].after, disk_rom);
    EXPECT_EQ(ReadText(source_), disk_rom);
    EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
    EXPECT_EQ(ReadText(receipt_), receipt);
    EXPECT_EQ(ReadText(context_), context);
  }
  EXPECT_EQ(manager_->GetCurrentRom()->vector(), pending_rom);
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  EXPECT_EQ(ReadText(receipt_), receipt);
  ASSERT_OK(manager_->SaveRom());
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 2u);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       NativeCommitsAdvanceGenerationEvenWhenRomBytesAreIdentical) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  ASSERT_FALSE(std::filesystem::exists(receipt_));
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->SaveCurrentSession());
  ASSERT_TRUE(std::filesystem::exists(receipt_));
  const auto first = ReadReceipt(receipt_);
  if (const auto* evidence = std::getenv("YAZE_NATIVE_SAVE_RECEIPT_EVIDENCE")) {
    const auto directory = std::filesystem::path(evidence);
    ASSERT_TRUE(std::filesystem::is_directory(directory));
    ASSERT_TRUE(std::filesystem::copy_file(
        receipt_, directory / "first.native-save.json",
        std::filesystem::copy_options::overwrite_existing));
    ASSERT_TRUE(std::filesystem::copy_file(
        manager_->GetCurrentProject()->filepath, directory / "first.yaze",
        std::filesystem::copy_options::overwrite_existing));
  }
  EXPECT_EQ(first.at("kind"), "yaze.native_save.v1");
  EXPECT_EQ(first.at("generation"), 1u);
  EXPECT_EQ(first.at("operation"), "save");
  EXPECT_TRUE(first.at("bindings_complete")) << first.dump(2);
  EXPECT_TRUE(first.at("binding_errors").empty()) << first.dump(2);
  ASSERT_FALSE(first.at("operation_id").get<std::string>().empty());
  ExpectArtifact(first, "rom", source_);
  ExpectArtifact(first, "project", manager_->GetCurrentProject()->filepath);
  ExpectProducer(first);
  const auto saved_bytes = ReadText(source_);

  // An explicit native ROM save commits again even without dirty bytes.
  ASSERT_OK(manager_->SaveRom());
  const auto second = ReadReceipt(receipt_);
  EXPECT_EQ(ReadText(source_), saved_bytes);
  EXPECT_EQ(second.at("generation"), 2u);
  EXPECT_EQ(second.at("operation"), "save");
  EXPECT_NE(second.at("operation_id"), first.at("operation_id"));
  EXPECT_EQ(second.at("artifacts"), first.at("artifacts"));
  EXPECT_EQ(second.at("receipt_path"), ReceiptPathText(receipt_));
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RawRomSaveAsBindsDestinationAndLeavesSourceUnchanged) {
  const auto original = ReadText(source_);
  const auto context = core::GetNativeSaveContext(source_.string(), "");
  ASSERT_TRUE(context.ok()) << context.status();
  const auto destination = cleanup_.path / "saved-copy.sfc";
  const auto receipt = destination.string() + ".native-save.json";
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  ASSERT_TRUE(std::filesystem::exists(receipt));
  const auto saved = ReadReceipt(receipt);
  EXPECT_EQ(saved.at("generation"), 1u);
  EXPECT_EQ(saved.at("operation"), "save_as");
  EXPECT_EQ(saved.at("receipt_path"), ReceiptPathText(receipt));
  ASSERT_EQ(saved.at("artifacts").size(), 2u);
  ExpectArtifact(saved, "rom", destination);
  ExpectProducer(saved);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), destination.string());
  const auto active_context = ReadReceipt(context->path);
  EXPECT_EQ(active_context.at("editing_source_path"), ReceiptPathText(source_));
  EXPECT_EQ(active_context.at("rom_path"), ReceiptPathText(destination));
  EXPECT_EQ(active_context.at("state"), "committed");
  EXPECT_EQ(active_context.at("native_commit").at("receipt_path"),
            ReceiptPathText(receipt));
  EXPECT_EQ(ReadText(source_), original);
  EXPECT_FALSE(std::filesystem::exists(source_.string() + ".native-save.json"));
}

TEST_F(NativeSaveReceiptIntegrationTest,
       PendingCancelledAndFailedSavesPreserveCommittedReceipt) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  ASSERT_OK(manager_->SaveRom());
  const auto committed_receipt = ReadText(receipt_);
  const auto committed_rom = ReadText(source_);
  ASSERT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
  ASSERT_TRUE(ReadReceipt(receipt_).at("bindings_complete"));
  const auto context = core::GetNativeSaveContext(
      source_.string(), manager_->GetCurrentProject()->filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  const auto committed_context = ReadText(context->path);
  auto* project = manager_->GetCurrentProject();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";
  // The configured editing source is exempt; an unbound reference must warn.
  project->rom_filename.clear();
  ASSERT_TRUE(manager_->IsRomHashMismatch());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));

  EXPECT_TRUE(absl::IsCancelled(manager_->SaveRom()));
  EXPECT_TRUE(manager_->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadText(receipt_), committed_receipt);
  EXPECT_EQ(ReadText(context->path), committed_context);
  manager_->CancelRomWriteConfirm();
  EXPECT_FALSE(manager_->IsRomWriteConfirmPending());
  EXPECT_EQ(ReadText(receipt_), committed_receipt);
  EXPECT_EQ(ReadText(source_), committed_rom);
  EXPECT_EQ(ReadText(context->path), committed_context);

  ASSERT_TRUE(absl::IsCancelled(manager_->SaveRom()));
  manager_->ConfirmRomWrite();
  {
    test::ScopedRomStagingFailure failure;
    EXPECT_FALSE(manager_->ResumePendingRomSave().ok());
  }
  EXPECT_EQ(ReadText(receipt_), committed_receipt);
  EXPECT_EQ(ReadText(source_), committed_rom);
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  const auto retired = ReadReceipt(context->path);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
}

// A project Save rewrites build inputs (the descriptor, and any terrain or
// other drafts), so it is a native Save and publishes a receipt. It binds the
// clean ROM as it is on disk and never rewrites it.
TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectOnlySaveIssuesNativeReceiptWithoutWritingRom) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto original_rom = ReadText(source_);
  const auto rom_time = std::filesystem::last_write_time(source_);
  manager_->GetCurrentProject()->name = "Project-only saved name";
  manager_->MarkCurrentProjectDirty();
  ASSERT_FALSE(manager_->GetCurrentRom()->dirty());
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  EXPECT_EQ(ReadText(source_), original_rom);
  EXPECT_EQ(std::filesystem::last_write_time(source_), rom_time);
  EXPECT_FALSE(std::filesystem::exists(source_.string() + ".native-save.json"));
  ASSERT_TRUE(std::filesystem::exists(receipt_));
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_EQ(receipt.at("generation"), 1u);
  EXPECT_EQ(receipt.at("operation"), "save");
  EXPECT_TRUE(receipt.at("bindings_complete")) << receipt.dump(2);
  ExpectArtifact(receipt, "rom", source_);
  ExpectArtifact(receipt, "project", manager_->GetCurrentProject()->filepath);
  ExpectProducer(receipt);
  const auto context = core::GetNativeSaveContext(
      source_.string(), manager_->GetCurrentProject()->filepath);
  ASSERT_TRUE(context.ok()) << context.status();
  EXPECT_EQ(ReadReceipt(context->path).at("state"), "committed");
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(manager_->GetCurrentProject()->filepath));
  EXPECT_EQ(reopened.name, "Project-only saved name");
  // Nothing new to persist: Save does not invent another generation.
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 1u);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveRetriesFailedCompletionWithoutNewEdits) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto original_rom = ReadText(source_);
  // A directory at the receipt path makes publication fail after the project
  // bytes are already persisted.
  ASSERT_TRUE(std::filesystem::create_directory(receipt_));
  manager_->GetCurrentProject()->name = "Saved before completion";
  manager_->MarkCurrentProjectDirty();
  const auto failed = manager_->SaveCurrentSession();
  ASSERT_FALSE(failed.ok());
  EXPECT_NE(failed.message().find("Project saved"), std::string::npos)
      << failed;
  EXPECT_NE(failed.message().find("Save again to retry"), std::string::npos)
      << failed;
  EXPECT_EQ(failed.message().find("ROM saved"), std::string::npos) << failed;
  EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(manager_->GetCurrentProject()->filepath));
  EXPECT_EQ(reopened.name, "Saved before completion");

  std::filesystem::remove(receipt_);
  const auto descriptor = ReadText(manager_->GetCurrentProject()->filepath);
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadText(manager_->GetCurrentProject()->filepath), descriptor);
  EXPECT_EQ(ReadText(source_), original_rom);
  ASSERT_TRUE(std::filesystem::is_regular_file(receipt_));
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_EQ(receipt.at("generation"), 1u);
  ExpectArtifact(receipt, "project", manager_->GetCurrentProject()->filepath);
  ExpectArtifact(receipt, "rom", source_);
}

// A copied project carries the original's receipt. Saving the copy must refuse
// before its descriptor, the ROM or the save context change.
TEST_F(NativeSaveReceiptIntegrationTest,
       CopiedProjectSaveRefusesForeignReceiptBeforeWriting) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  auto* project = manager_->GetCurrentProject();
  const auto original = project->filepath;
  const auto copy = cleanup_.path / "copy" / "project.yaze";
  const auto copy_receipt = copy.string() + ".native-save.json";
  ASSERT_TRUE(std::filesystem::create_directory(copy.parent_path()));
  ASSERT_TRUE(std::filesystem::copy_file(original, copy));
  ASSERT_TRUE(std::filesystem::copy_file(receipt_, copy_receipt));
  const auto descriptor = ReadText(copy);
  const auto receipt = ReadText(receipt_);
  const auto rom = ReadText(source_);
  const auto context = ReadText(context_);
  project->filepath = copy.string();

  const auto expect_refused_unchanged = [&](const absl::Status& refused) {
    ASSERT_TRUE(absl::IsFailedPrecondition(refused)) << refused;
    EXPECT_NE(refused.message().find(ReceiptPathText(receipt_)),
              std::string::npos)
        << refused;
    EXPECT_NE(refused.message().find("Nothing was saved"), std::string::npos)
        << refused;
    EXPECT_EQ(ReadText(copy), descriptor);
    EXPECT_EQ(ReadText(copy_receipt), receipt);
    EXPECT_EQ(ReadText(receipt_), receipt);
    EXPECT_EQ(ReadText(source_), rom);
    EXPECT_EQ(ReadText(context_), context);
  };
  project->name = "Edited in the copy";
  manager_->MarkCurrentProjectDirty();
  expect_refused_unchanged(manager_->SaveCurrentSession());
  EXPECT_TRUE(manager_->IsCurrentProjectDirty());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  expect_refused_unchanged(manager_->SaveRom());
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());

  project->filepath = original;
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 2u);
  EXPECT_NE(ReadText(source_), rom);
  project::YazeProject reopened;
  ASSERT_OK(reopened.Open(original));
  EXPECT_EQ(reopened.name, "Edited in the copy");
}

TEST_F(NativeSaveReceiptIntegrationTest,
       MalformedReceiptIsStillRefusedAndLeftUnchanged) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  std::ofstream(receipt_, std::ios::binary) << "not a receipt";
  manager_->GetCurrentProject()->name = "Saved beside a malformed receipt";
  manager_->MarkCurrentProjectDirty();
  const auto refused = manager_->SaveCurrentSession();
  ASSERT_FALSE(refused.ok());
  EXPECT_NE(refused.message().find("Invalid prior native save receipt"),
            std::string::npos)
      << refused;
  EXPECT_EQ(ReadText(receipt_), "not a receipt");
}

// A project-only receipt binds the ROM only as this session loaded or last
// wrote it, copier header included; another writer's bytes are never blessed.
TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectOnlySaveRefusesRomChangedOnDiskByAnotherWriter) {
  const auto body = ReadText(source_);
  const std::string header(512, '\x11');
  const auto headered = cleanup_.path / "headered.sfc";
  std::ofstream(headered, std::ios::binary) << header << body;
  ASSERT_OK(manager_->OpenRomOrProject(headered.string()));
  DisableRomWritesForTest();
  ASSERT_TRUE(manager_->GetCurrentRom()->has_copier_header());
  source_ = headered;
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto loaded = ReadText(headered);
  auto external = loaded;
  external[7] = '\x22';
  std::ofstream(headered, std::ios::binary | std::ios::trunc) << external;

  manager_->GetCurrentProject()->name = "Saved over an external ROM edit";
  manager_->MarkCurrentProjectDirty();
  ASSERT_FALSE(manager_->GetCurrentRom()->dirty());
  const auto refused = manager_->SaveCurrentSession();
  ASSERT_FALSE(refused.ok());
  EXPECT_NE(refused.message().find("changed on disk"), std::string::npos)
      << refused;
  EXPECT_NE(refused.message().find("Revert to Saved"), std::string::npos)
      << refused;
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_EQ(ReadText(headered), external);
  EXPECT_FALSE(manager_->SaveCurrentSession().ok());
  EXPECT_FALSE(std::filesystem::exists(receipt_));
  EXPECT_EQ(ReadText(headered), external);

  // Restoring the bytes yaze loaded lets the pending completion publish.
  std::ofstream(headered, std::ios::binary | std::ios::trunc) << loaded;
  ASSERT_OK(manager_->SaveCurrentSession());
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_TRUE(receipt.at("bindings_complete")) << receipt.dump(2);
  ExpectArtifact(receipt, "rom", headered);
  ExpectArtifact(receipt, "project", manager_->GetCurrentProject()->filepath);
}

// Unsaved ROM edits stay a draft: a project-only Save binds the file as last
// loaded and neither writes nor discards the in-memory edits.
TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectOnlySaveKeepsUnsavedRomDraftAndBindsLoadedFile) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto original_rom = ReadText(source_);
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  manager_->GetCurrentProject()->name = "Project saved beside a ROM draft";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveProject());
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  EXPECT_EQ(ReadText(source_), original_rom);
  const auto receipt = ReadReceipt(receipt_);
  EXPECT_TRUE(receipt.at("bindings_complete")) << receipt.dump(2);
  ExpectArtifact(receipt, "rom", source_);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAsRetriesFailedReceiptWithoutNewEdits) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto old_receipt = ReadText(receipt_);
  const auto destination = cleanup_.path / "relocated.yaze";
  const auto new_receipt =
      std::filesystem::path(destination.string() + ".native-save.json");
  ASSERT_TRUE(std::filesystem::create_directory(new_receipt));
  const auto failed = manager_->SaveProjectAs(destination.string());
  ASSERT_FALSE(failed.ok());
  EXPECT_NE(failed.message().find("Project saved"), std::string::npos)
      << failed;
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, destination.string());
  EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  const auto retired = ReadReceipt(context_);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
  EXPECT_EQ(ReadText(receipt_), old_receipt);

  std::filesystem::remove(new_receipt);
  const auto descriptor = ReadText(destination);
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadText(destination), descriptor);
  const auto receipt = ReadReceipt(new_receipt);
  EXPECT_EQ(receipt.at("operation"), "save_as");
  EXPECT_EQ(receipt.at("generation"), 1u);
  ExpectArtifact(receipt, "project", destination);
  ExpectArtifact(receipt, "rom", source_);
  EXPECT_EQ(ReadReceipt(context_).at("state"), "committed");
}

// Autosave shares Save's boundary: with ROM work pending, the ROM write
// publishes the single receipt; a failed project-only completion is retried
// by the next autosave without new edits.
TEST_F(NativeSaveReceiptIntegrationTest,
       AutosaveDefersProjectReceiptToRomSaveAndRetriesCleanDraft) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Autosaved with the ROM";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->AutosaveActiveSession());
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
  EXPECT_EQ(static_cast<uint8_t>(ReadText(source_)[0x1234]), 0xA5);
  const auto first = ReadReceipt(receipt_);
  EXPECT_EQ(first.at("generation"), 1u);
  EXPECT_EQ(first.at("operation"), "save");
  ExpectArtifact(first, "rom", source_);
  ExpectArtifact(first, "project", manager_->GetCurrentProject()->filepath);

  std::filesystem::remove(receipt_);
  ASSERT_TRUE(std::filesystem::create_directory(receipt_));
  manager_->GetCurrentProject()->name = "Autosaved before completion";
  manager_->MarkCurrentProjectDirty();
  EXPECT_FALSE(manager_->AutosaveActiveSession().ok());
  EXPECT_FALSE(manager_->IsCurrentProjectDirty());
  std::filesystem::remove(receipt_);
  ASSERT_OK(manager_->AutosaveActiveSession());
  const auto retried = ReadReceipt(receipt_);
  ExpectArtifact(retried, "project", manager_->GetCurrentProject()->filepath);
  ExpectArtifact(retried, "rom", source_);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       NativeReceiptExcludesLivePlanningButKeepsAliasedBuildRoles) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto plan = cleanup_.path / "live.plan.json";
  const auto labels = cleanup_.path / "labels.json";
  std::ofstream(plan) << "{\"schema\":\"yaze.plan/1\"}";
  std::ofstream(labels) << "{}";
  auto* project = manager_->GetCurrentProject();
  project->planning.file = plan.string();
  project->labels_filename = labels.string();
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveCurrentSession());
  const auto first = ReadReceipt(receipt_);
  for (const auto& artifact : first.at("artifacts")) {
    EXPECT_NE(artifact.at("role"), "dependency.planning") << first.dump(2);
  }
  ExpectArtifact(first, "dependency.labels_filename", labels);

  // A file that is also a build input stays bound under that role.
  project->planning.file = labels.string();
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveCurrentSession());
  const auto second = ReadReceipt(receipt_);
  EXPECT_EQ(second.at("generation"), 2u);
  ExpectArtifact(second, "dependency.labels_filename", labels);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       NativeReceiptExcludesBuildOutputsInsideOutputFolder) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto out_dir = cleanup_.path / "build_out";
  std::filesystem::create_directories(out_dir);
  const auto sym = out_dir / "oos168x.sym";
  const auto manifest = out_dir / "hack_manifest.json";
  const auto labels = cleanup_.path / "labels.json";
  {
    std::ofstream(sym) << "sym_v1\n";
    std::ofstream(manifest) << "{\"version\":1}\n";
    std::ofstream(labels) << "{}\n";
  }

  auto* project = manager_->GetCurrentProject();
  project->output_folder = out_dir.string();
  project->symbols_filename = sym.string();
  project->hack_manifest_file = manifest.string();
  project->labels_filename = labels.string();
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->SaveCurrentSession());

  const auto receipt = ReadReceipt(receipt_);
  ExpectArtifact(receipt, "dependency.labels_filename", labels);
  for (const auto& artifact : receipt.at("artifacts")) {
    const auto role = artifact.at("role").get<std::string>();
    EXPECT_NE(role, "dependency.symbols_filename") << receipt.dump(2);
    EXPECT_NE(role, "dependency.hack_manifest_file") << receipt.dump(2);
  }

  // Simulating a project build refreshing .sym and hack_manifest.json inside
  // output_folder must not invalidate the committed native save receipt.
  {
    std::ofstream(sym) << "sym_v2_refreshed_by_build\n";
    std::ofstream(manifest) << "{\"version\":2,\"built\":true}\n";
  }
  const auto verified = core::ReadVerifiedCommittedNativeSaveIdentity(
      source_.string(), project->filepath, source_.string());
  EXPECT_TRUE(verified.ok()) << verified.status();
}

TEST_F(NativeSaveReceiptIntegrationTest,
       HeaderedRomReceiptsBindCompleteNativeSaveAndSaveAsBytes) {
  auto body = ReadText(source_);
  ASSERT_EQ(body.size(), 512u * 1024u);
  std::string header(512, '\x5A');
  header.front() = 'S';
  header.back() = 'H';
  const auto headered_source = cleanup_.path / "headered.sfc";
  {
    std::ofstream output(headered_source, std::ios::binary);
    ASSERT_TRUE(output.is_open());
    output << header << body;
    ASSERT_TRUE(output.good());
  }
  ASSERT_OK(manager_->OpenRomOrProject(headered_source.string()));
  DisableRomWritesForTest();
  auto* rom = manager_->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  ASSERT_TRUE(rom->has_copier_header());
  EXPECT_EQ(
      std::string(rom->copier_header().begin(), rom->copier_header().end()),
      header);
  ASSERT_EQ(rom->size(), body.size());

  ASSERT_OK(rom->WriteByte(0x1234, 0xA5));
  body[0x1234] = static_cast<char>(0xA5);
  const auto expected_source = header + body;
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadText(headered_source), expected_source);
  const auto source_receipt =
      ReadReceipt(headered_source.string() + ".native-save.json");
  EXPECT_EQ(source_receipt.at("operation"), "save");
  ExpectArtifact(source_receipt, "rom", headered_source);
  EXPECT_NE(core::ComputeSourceArtifactSha256(expected_source),
            core::ComputeSourceArtifactSha256(body));

  ASSERT_OK(rom->WriteByte(0x1235, 0xB6));
  body[0x1235] = static_cast<char>(0xB6);
  const auto destination = cleanup_.path / "headered-copy.sfc";
  ASSERT_OK(manager_->SaveRomAs(destination.string()));
  EXPECT_EQ(ReadText(destination), header + body);
  EXPECT_EQ(ReadText(headered_source), expected_source);
  const auto destination_receipt =
      ReadReceipt(destination.string() + ".native-save.json");
  EXPECT_EQ(destination_receipt.at("operation"), "save_as");
  ExpectArtifact(destination_receipt, "rom", destination);
  ASSERT_TRUE(rom->has_copier_header());
  EXPECT_EQ(
      std::string(rom->copier_header().begin(), rom->copier_header().end()),
      header);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAsCommitsNewOwnerWithoutChangingPriorReceiptOrSources) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  ASSERT_OK(manager_->SaveRom());
  const auto committed = ReadReceipt(receipt_);
  ASSERT_TRUE(committed.at("bindings_complete")) << committed.dump(2);
  ASSERT_TRUE(committed.at("binding_errors").empty()) << committed.dump(2);
  ASSERT_EQ(committed.at("generation"), 1u);
  const auto old_project = manager_->GetCurrentProject()->filepath;
  const auto context =
      core::GetNativeSaveContext(source_.string(), old_project);
  ASSERT_TRUE(context.ok()) << context.status();
  const auto context_path = context->path;
  const auto project_bytes = ReadText(old_project);
  const auto receipt_bytes = ReadText(receipt_);
  const auto rom_bytes = ReadText(source_);
  const auto active_context = ReadReceipt(context_path);
  ASSERT_EQ(active_context.at("state"), "committed");
  ASSERT_EQ(active_context.at("native_commit").at("receipt_path"),
            ReceiptPathText(receipt_));
  ASSERT_EQ(active_context.at("native_commit").at("generation"), 1u);

  const auto destination = cleanup_.path / "copy" / "Saved.yaze";
  ASSERT_TRUE(std::filesystem::create_directory(destination.parent_path()));
  ASSERT_OK(manager_->SaveProjectAs(destination.string()));
  // The old owner is retired and Save As completes the new owner's receipt.
  const auto new_receipt_path = destination.string() + ".native-save.json";
  const auto new_receipt = ReadReceipt(new_receipt_path);
  EXPECT_EQ(new_receipt.at("operation"), "save_as");
  EXPECT_EQ(new_receipt.at("generation"), 1u);
  EXPECT_TRUE(new_receipt.at("bindings_complete")) << new_receipt.dump(2);
  ExpectArtifact(new_receipt, "project", destination);
  ExpectArtifact(new_receipt, "rom", source_);
  ExpectProducer(new_receipt);
  const auto rebound = ReadReceipt(context_path);
  EXPECT_EQ(rebound.at("kind"), "yaze.native_save_context.v1");
  EXPECT_EQ(rebound.size(), 7u);
  EXPECT_EQ(rebound.at("editing_source_path"), ReceiptPathText(source_));
  EXPECT_EQ(rebound.at("producer"), active_context.at("producer"));
  EXPECT_EQ(rebound.at("state"), "committed");
  EXPECT_EQ(rebound.at("project_path"), ReceiptPathText(destination));
  EXPECT_EQ(rebound.at("rom_path"), ReceiptPathText(source_));
  EXPECT_EQ(rebound.at("native_commit").at("receipt_path"),
            ReceiptPathText(new_receipt_path));
  EXPECT_EQ(ReadText(old_project), project_bytes);
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
  EXPECT_EQ(ReadText(source_), rom_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ContextFailureRefusesSameByteNativeCommit) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto rom_bytes = ReadText(source_);
  const auto alias = cleanup_.path / "original-rom-link.sfc";
  std::filesystem::create_hard_link(source_, alias);
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    const auto saved = manager_->SaveRom();
    EXPECT_FALSE(saved.ok()) << saved;
    EXPECT_TRUE(std::filesystem::equivalent(source_, alias));
    EXPECT_EQ(ReadText(source_), rom_bytes);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
  }
  ASSERT_OK(manager_->SaveRom());
  EXPECT_FALSE(std::filesystem::equivalent(source_, alias));
  EXPECT_EQ(ReadReceipt(receipt_).at("generation"), 2u);
  EXPECT_EQ(ReadReceipt(context_).at("state"), "committed");
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ReceiptFailureAfterSameByteCommitKeepsTransferRetired) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto receipt_bytes = ReadText(receipt_);
  const auto committed = ReadReceipt(receipt_);
  const auto rom_bytes = ReadText(source_);
  const auto alias = cleanup_.path / "original-rom-link.sfc";
  std::filesystem::create_hard_link(source_, alias);
  {
    ScopedPublicationLockFailure failure(receipt_.parent_path());
    ASSERT_OK(failure.Install());
    const auto saved = manager_->SaveRom();
    EXPECT_FALSE(saved.ok()) << saved;
    EXPECT_FALSE(std::filesystem::equivalent(source_, alias));
    EXPECT_EQ(ReadText(source_), rom_bytes);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    const auto retired = ReadReceipt(context_);
    ASSERT_EQ(retired.at("state"), "rebound") << retired.dump(2);
    EXPECT_TRUE(retired.at("native_commit").is_null());
  }
  ASSERT_OK(manager_->SaveRom());
  const auto recovered = ReadReceipt(receipt_);
  EXPECT_EQ(recovered.at("generation"), 2u);
  EXPECT_NE(recovered.at("operation_id"), committed.at("operation_id"));
  const auto current = ReadReceipt(context_);
  EXPECT_EQ(current.at("state"), "committed");
  EXPECT_EQ(current.at("native_commit").at("generation"), 2u);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAsFailurePreservesCommittedOwner) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto project = manager_->GetCurrentProject()->filepath;
  const auto project_bytes = ReadText(project);
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto rom_bytes = ReadText(source_);
  const auto destination = cleanup_.path / "copy.yaze";
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    EXPECT_FALSE(manager_->SaveProjectAs(destination.string()).ok());
    EXPECT_EQ(manager_->GetCurrentProject()->filepath, project);
    EXPECT_FALSE(std::filesystem::exists(destination));
    EXPECT_EQ(ReadText(project), project_bytes);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
    EXPECT_EQ(ReadText(source_), rom_bytes);
  }
  ASSERT_OK(manager_->SaveProjectAs(destination.string()));
  EXPECT_EQ(manager_->GetCurrentProject()->filepath, destination.string());
  const auto rebound = ReadReceipt(context_);
  EXPECT_EQ(rebound.at("state"), "committed");
  EXPECT_EQ(rebound.at("project_path"), ReceiptPathText(destination));
  EXPECT_EQ(ReadText(project), project_bytes);
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
  EXPECT_EQ(ReadText(source_), rom_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       SwitchFailurePreservesActiveSessionAndPendingSave) {
  const auto second = cleanup_.path / "second.sfc";
  WriteTestRom(second, "SECOND RECEIPT ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  manager_->SwitchToSession(0);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto session_id = manager_->GetCurrentSessionId();
  auto* const rom = manager_->GetCurrentRom();
  auto* const second_rom =
      &static_cast<RomSession*>(manager_->session_coordinator()->GetSession(1))
           ->rom;
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto rom_bytes = ReadText(source_);
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    manager_->SwitchToSession(1);
    ASSERT_EQ(manager_->GetCurrentSessionId(), session_id);
    manager_->session_coordinator()->SetActiveSessionIndex(1);
    ASSERT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(manager_->GetCurrentRom(), rom);
    EXPECT_FALSE(manager_->SetCurrentRom(second_rom).ok());
    ASSERT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(manager_->GetCurrentRom(), rom);

    auto* project = manager_->GetCurrentProject();
    project->rom_filename.clear();
    project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
    project->rom_metadata.expected_hash = "deadbeef";
    ASSERT_TRUE(manager_->IsRomHashMismatch());
    ASSERT_OK(rom->WriteByte(0x1234, 0xA5));
    ASSERT_TRUE(absl::IsCancelled(manager_->SaveRom()));
    manager_->session_coordinator()->SwitchToSession(1);
    ASSERT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_TRUE(manager_->IsRomWriteConfirmPending());
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
    EXPECT_EQ(ReadText(source_), rom_bytes);
    manager_->CancelRomWriteConfirm();
    EXPECT_FALSE(manager_->IsRomWriteConfirmPending());
  }
  manager_->session_coordinator()->SetActiveSessionIndex(1);
  EXPECT_NE(manager_->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), second.string());
  const auto retired = ReadReceipt(context_);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
  EXPECT_EQ(ReadText(source_), rom_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest, CloseFailurePreservesWorkspace) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto session_id = manager_->GetCurrentSessionId();
  auto* const rom = manager_->GetCurrentRom();
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto rom_bytes = ReadText(source_);
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    manager_->CloseRom();
    ASSERT_EQ(manager_->GetActiveSessionCount(), 1u);
    EXPECT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(manager_->GetCurrentRom(), rom);
    manager_->session_coordinator()->ClearAllSessions();
    ASSERT_EQ(manager_->GetActiveSessionCount(), 1u);
    EXPECT_FALSE(manager_->session_coordinator()
                     ->DiscardProvisionalSession(session_id)
                     .ok());
    EXPECT_EQ(manager_->GetCurrentRom(), rom);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
    EXPECT_EQ(ReadText(source_), rom_bytes);
  }
  manager_->CloseRom();
  EXPECT_EQ(manager_->GetActiveSessionCount(), 0u);
  EXPECT_EQ(manager_->GetCurrentRom(), nullptr);
  const auto retired = ReadReceipt(context_);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
  EXPECT_EQ(ReadText(source_), rom_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       SessionCreationFailureDoesNotInsertOrActivate) {
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto session_id = manager_->GetCurrentSessionId();
  auto* const rom = manager_->GetCurrentRom();
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  const auto second = cleanup_.path / "second.sfc";
  WriteTestRom(second, "SECOND RECEIPT ROM");
  Rom candidate;
  ASSERT_OK(candidate.LoadFromFile(second.string()));
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    const auto created = manager_->session_coordinator()->CreateSessionFromRom(
        std::move(candidate), second.string());
    EXPECT_FALSE(created.ok());
    ASSERT_EQ(manager_->GetActiveSessionCount(), 1u);
    EXPECT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(manager_->GetCurrentRom(), rom);
    EXPECT_TRUE(candidate.is_loaded());
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
  }
  const auto created = manager_->session_coordinator()->CreateSessionFromRom(
      std::move(candidate), second.string());
  ASSERT_TRUE(created.ok()) << created.status();
  EXPECT_EQ(manager_->GetActiveSessionCount(), 2u);
  EXPECT_NE(manager_->GetCurrentSessionId(), session_id);
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), second.string());
  const auto retired = ReadReceipt(context_);
  EXPECT_EQ(retired.at("state"), "rebound");
  EXPECT_TRUE(retired.at("native_commit").is_null());
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       SaveAndContinueRefusalDoesNotSaveTheWrongProject) {
  const auto second = cleanup_.path / "second.sfc";
  const auto target_project = cleanup_.path / "target.yaze";
  WriteTestRom(second, "SECOND RECEIPT ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  DisableRomWritesForTest();
  auto* project = manager_->GetCurrentProject();
  project->name = "Saved target";
  project->metadata.project_id = "native_receipt_target";
  project->filepath = target_project.string();
  project->rom_filename = second.string();
  project->feature_flags = core::FeatureFlags::get();
  ASSERT_OK(project->Save());
  const auto target_bytes = ReadText(target_project);
  project->name = "Unsaved target";
  manager_->MarkCurrentProjectDirty();
  manager_->session_coordinator()->SetActiveSessionIndex(0);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  const auto active_id = manager_->GetCurrentSessionId();
  const auto active_project = manager_->GetCurrentProject()->filepath;
  const auto active_bytes = ReadText(active_project);
  const auto receipt_bytes = ReadText(receipt_);
  const auto context_bytes = ReadText(context_);
  manager_->GetCurrentProject()->name = "Unsaved active project";
  manager_->MarkCurrentProjectDirty();
  manager_->RemoveSession(1);
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  {
    ScopedPublicationLockFailure failure(context_.parent_path());
    ASSERT_OK(failure.Install());
    manager_->ConfirmPendingUnsavedSessionActionSaveAndContinue();
    EXPECT_EQ(manager_->GetCurrentSessionId(), active_id);
    EXPECT_EQ(manager_->GetActiveSessionCount(), 2u);
    EXPECT_TRUE(manager_->IsCurrentProjectDirty());
    EXPECT_EQ(ReadText(active_project), active_bytes);
    EXPECT_EQ(ReadText(target_project), target_bytes);
    EXPECT_EQ(ReadText(receipt_), receipt_bytes);
    EXPECT_EQ(ReadText(context_), context_bytes);
  }
  manager_->RemoveSession(1);
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionSaveAndContinue();
  EXPECT_EQ(manager_->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager_->GetCurrentSessionId(), active_id);
  EXPECT_TRUE(manager_->IsCurrentProjectDirty());
  EXPECT_EQ(ReadText(active_project), active_bytes);
  project::YazeProject saved_target;
  ASSERT_OK(saved_target.Open(target_project.string()));
  EXPECT_EQ(saved_target.name, "Unsaved target");
  EXPECT_EQ(ReadText(receipt_), receipt_bytes);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RevertActivationRefusalDoesNotRevertTheWrongRom) {
  const auto second = cleanup_.path / "second.sfc";
  WriteTestRom(second, "SECOND RECEIPT ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  manager_->SwitchToSession(0);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 0u);
  DisableRomWritesForTest();
  ASSERT_NO_FATAL_FAILURE(CommitBaseline());
  auto* const target_rom = manager_->GetCurrentRom();
  ASSERT_OK(target_rom->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->RevertRomToSaved());
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->session_coordinator()->SetActiveSessionIndex(1);
  ASSERT_EQ(manager_->GetCurrentSessionIndex(), 1u);
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  DisableRomWritesForTest();
  const auto other_project = cleanup_.path / "other.yaze";
  auto* project = manager_->GetCurrentProject();
  project->name = "Other active project";
  project->metadata.project_id = "native_receipt_other";
  project->filepath = other_project.string();
  project->rom_filename = second.string();
  project->feature_flags = core::FeatureFlags::get();
  project->workspace_settings.backup_on_save = false;
  project->rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  ASSERT_OK(project->Save());
  ASSERT_OK(manager_->SaveRom());
  const auto other_receipt = other_project.string() + ".native-save.json";
  const auto receipt_bytes = ReadText(other_receipt);
  const auto other_context =
      core::GetNativeSaveContext(second.string(), other_project.string());
  ASSERT_TRUE(other_context.ok()) << other_context.status();
  const auto context_bytes = ReadText(other_context->path);
  const auto active_id = manager_->GetCurrentSessionId();
  auto* const active_rom = manager_->GetCurrentRom();
  ASSERT_OK(active_rom->WriteByte(0x1234, 0xB6));
  const auto active_bytes = active_rom->vector();
  const auto target_bytes = target_rom->vector();
  const auto disk_bytes = ReadText(second);
  {
    ScopedPublicationLockFailure failure(other_context->path.parent_path());
    ASSERT_OK(failure.Install());
    manager_->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
    EXPECT_EQ(manager_->GetCurrentSessionId(), active_id);
    EXPECT_EQ(manager_->GetCurrentRom(), active_rom);
    EXPECT_EQ(active_rom->vector(), active_bytes);
    EXPECT_TRUE(active_rom->dirty());
    EXPECT_EQ(target_rom->vector(), target_bytes);
    EXPECT_EQ(ReadText(second), disk_bytes);
    EXPECT_EQ(ReadText(other_receipt), receipt_bytes);
    EXPECT_EQ(ReadText(other_context->path), context_bytes);
  }
  manager_->session_coordinator()->SetActiveSessionIndex(0);
  ASSERT_EQ(manager_->GetCurrentRom(), target_rom);
  ASSERT_OK(manager_->RevertRomToSaved());
  ASSERT_TRUE(manager_->HasPendingUnsavedSessionAction());
  manager_->ConfirmPendingUnsavedSessionActionDiscardAndContinue();
  EXPECT_EQ(target_rom->ReadByte(0x1234).value(), 0u);
  EXPECT_FALSE(target_rom->dirty());
  EXPECT_EQ(active_rom->vector(), active_bytes);
  EXPECT_TRUE(active_rom->dirty());
  EXPECT_EQ(ReadText(second), disk_bytes);
  EXPECT_EQ(ReadText(other_receipt), receipt_bytes);
}
#endif  // YAZE_WITH_JSON

class RomLifecycleRebindPolicyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = MakeTempFilePath("yaze_rebind_policy");
    std::filesystem::create_directories(root_ / "Roms");
    std::filesystem::create_directories(root_ / "Other");
    development_ = root_ / "Roms" / "dev.sfc";
    alternate_ = root_ / "Other" / "dev.sfc";
    output_ = root_ / "Roms" / "devx.sfc";
    for (const auto& path : {development_, alternate_, output_}) {
      WriteTestRom(path);
    }
    ASSERT_OK(rom_.LoadFromFile(development_.string()));
    project_.name = "Rebind Policy";
    project_.filepath = (root_ / "project.yaze").string();
    project_.rom_filename = development_.string();
    project_.build_target = output_.string();
    project_.rom_metadata.expected_hash = "unchanged expectation";
    lifecycle_.SetProjectContext(&project_);
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  void LoadManifest() {
    ASSERT_OK(project_.hack_manifest.LoadFromString(R"json({
      "manifest_version": 2,
      "hack_name": "Rebind Policy",
      "build_pipeline": {
        "dev_rom": "Roms/dev.sfc",
        "patched_rom": "Roms/devx.sfc"
      }
    })json"));
  }

  std::filesystem::path root_, development_, alternate_, output_;
  project::YazeProject project_;
  Rom rom_;
  RomLifecycleManager lifecycle_;
};

TEST_F(RomLifecycleRebindPolicyTest, ReadOnlyBlocksEditableSourceAndSaveAs) {
  project_.rom_metadata.write_policy = project::RomWritePolicy::kReadOnly;
  for (bool with_manifest : {false, true}) {
    if (with_manifest)
      LoadManifest();
    // A configured editable source is normally exempt from hash checks.
    for (const std::string expected :
         {std::string(), std::string("deadbeef")}) {
      project_.rom_metadata.expected_hash = expected;
      lifecycle_.ConfirmRomWrite();
      EXPECT_EQ(lifecycle_.CheckRomWritePolicy(&rom_).code(),
                absl::StatusCode::kPermissionDenied);
      EXPECT_EQ(
          lifecycle_.CheckRomWritePolicy(&rom_, alternate_.string()).code(),
          absl::StatusCode::kPermissionDenied);
      EXPECT_EQ(lifecycle_.CheckRomWritePolicy(&rom_, output_.string()).code(),
                absl::StatusCode::kPermissionDenied);
    }
  }
}

TEST_F(RomLifecycleRebindPolicyTest, NoFixedManifestRetainsGenericRebind) {
  rom_.set_filename(alternate_.string());
  for (const auto policy :
       {project::RomWritePolicy::kBlock, project::RomWritePolicy::kWarn,
        project::RomWritePolicy::kAllow}) {
    project_.rom_metadata.write_policy = policy;
    EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
  }
  ASSERT_OK(project_.hack_manifest.LoadFromString(
      R"json({"manifest_version":2,"hack_name":"No fixed development ROM"})json"));
  project_.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
}

TEST_F(RomLifecycleRebindPolicyTest,
       CheckOracleRomSafetyPreSaveAutoReloadsHackManifest) {
  const auto manifest_path = root_ / "Roms" / "hack_manifest.json";
  project_.hack_manifest_file = "Roms/hack_manifest.json";
  ASSERT_FALSE(project_.hack_manifest.loaded());

  // Still missing on disk -> pre-save stays blocked.
  EXPECT_EQ(lifecycle_.CheckOracleRomSafetyPreSave(&rom_).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(project_.hack_manifest.loaded());

  // Once the configured manifest appears on disk, Save auto-reloads it
  // without requiring a manual project reload or restart.
  {
    std::ofstream out(manifest_path);
    ASSERT_TRUE(out.is_open());
    out << R"json({
      "manifest_version": 2,
      "hack_name": "Auto Reload Check",
      "build_pipeline": {
        "dev_rom": "Roms/dev.sfc",
        "patched_rom": "Roms/devx.sfc"
      }
    })json";
  }

  EXPECT_TRUE(lifecycle_.CheckOracleRomSafetyPreSave(&rom_).ok());
  EXPECT_TRUE(project_.hack_manifest.loaded());
}

TEST(RomLifecycleProjectSaveOrchestrationTest,
     CaptureRequiresSessionCoordinator) {
  RomLifecycleManager lifecycle;
  project::YazeProject project;
  EXPECT_FALSE(lifecycle
                   .CaptureProjectEditingSaveBinding(
                       1, /*session_has_pending_rom_work=*/false, project)
                   .ok());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       SaveProjectWorkBeforeRomSaveDefersDuringDescriptorWrite) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Defer during descriptor";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(*manager_,
                                                              session_id, true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  bool defer_visible_during_descriptor = false;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        defer_visible_during_descriptor =
            lifecycle.ShouldDeferProjectNativeCompletion();
        return save_descriptor(bound);
      };

  ASSERT_OK(lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks));
  EXPECT_TRUE(defer_visible_during_descriptor);
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RejectsNestedSaveProjectWorkBeforeRomSaveWithoutClearingDefer) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Nested guard";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(*manager_,
                                                              session_id, true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  bool outer_defer_during_nested = false;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        outer_defer_during_nested =
            lifecycle.ShouldDeferProjectNativeCompletion();
        const auto nested =
            lifecycle.SaveProjectWorkBeforeRomSave(bound, true, callbacks);
        EXPECT_FALSE(nested.ok());
        EXPECT_NE(nested.message().find("already in progress"),
                  std::string::npos)
            << nested;
        EXPECT_TRUE(lifecycle.ShouldDeferProjectNativeCompletion());
        return save_descriptor(bound);
      };

  ASSERT_OK(lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks));
  EXPECT_TRUE(outer_defer_during_nested);
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAbortsWhenSessionChangesDuringCapture) {
  const auto second = cleanup_.path / "second_session.sfc";
  WriteTestRom(second, "SECOND SESSION ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  const size_t other_session_index = manager_->GetCurrentSessionIndex();

  manager_->SwitchToSession(0);
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto descriptor_before =
      ReadText(manager_->GetCurrentProject()->filepath);
  manager_->GetCurrentProject()->name = "Session switch guard";
  manager_->MarkCurrentProjectDirty();

  const size_t bound_session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, bound_session_id, false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto capture = callbacks.capture_editing_state;
  const auto save_descriptor = callbacks.save_project_descriptor;
  bool descriptor_called = false;
  size_t active_id_inside_capture = bound_session_id;
  callbacks.capture_editing_state =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        manager_->session_coordinator()->SwitchToSession(other_session_index);
        active_id_inside_capture = manager_->GetCurrentSessionId();
        return capture(bound);
      };
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        descriptor_called = true;
        return save_descriptor(bound);
      };

  const auto status =
      lifecycle.SaveActiveProjectEditingWork(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(active_id_inside_capture, bound_session_id);
  EXPECT_FALSE(descriptor_called);
  EXPECT_EQ(ReadText(binding.project_snapshot.filepath), descriptor_before);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveFailsWhenOriginSessionRemovedDuringCapture) {
  const auto second = cleanup_.path / "second_session_close.sfc";
  WriteTestRom(second, "SECOND CLOSE ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  const size_t other_session_index = manager_->GetCurrentSessionIndex();

  manager_->SwitchToSession(0);
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Origin removed guard";
  manager_->MarkCurrentProjectDirty();
  const size_t bound_session_id = manager_->GetCurrentSessionId();
  const size_t origin_session_index = 0;

  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, bound_session_id, false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto capture = callbacks.capture_editing_state;
  const auto save_descriptor = callbacks.save_project_descriptor;
  bool descriptor_called = false;
  size_t active_id_after_close = bound_session_id;
  callbacks.capture_editing_state =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        manager_->session_coordinator()->SwitchToSession(other_session_index);
        manager_->session_coordinator()->CloseSessionAllowingEmpty(
            origin_session_index);
        active_id_after_close = manager_->GetCurrentSessionId();
        EXPECT_EQ(manager_->session_coordinator()->GetTotalSessionCount(), 1u);
        EXPECT_NE(active_id_after_close, bound_session_id);
        return capture(bound);
      };
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        descriptor_called = true;
        return save_descriptor(bound);
      };

  const auto status =
      lifecycle.SaveActiveProjectEditingWork(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(active_id_after_close, bound_session_id);
  EXPECT_FALSE(descriptor_called);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveRefusesWhenLiveProjectIdentityChanges) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto descriptor_before =
      ReadText(manager_->GetCurrentProject()->filepath);
  manager_->GetCurrentProject()->name = "Identity guard";
  manager_->MarkCurrentProjectDirty();
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, session_id, false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        manager_->GetCurrentProject()->filepath =
            (cleanup_.path / "other_project.yaze").string();
        return save_descriptor(bound);
      };

  const auto status =
      lifecycle.SaveActiveProjectEditingWork(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.message().find("Project identity changed"),
            std::string::npos)
      << status;
  EXPECT_EQ(ReadText(binding.project_snapshot.filepath), descriptor_before);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       ProjectSaveAbortsAfterDescriptorCallbackSwitchesSession) {
  const auto second = cleanup_.path / "second_session_desc.sfc";
  WriteTestRom(second, "SECOND DESC ROM");
  ASSERT_OK(manager_->OpenRomOrProject(second.string()));
  const size_t other_session_index = manager_->GetCurrentSessionIndex();

  manager_->SwitchToSession(0);
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto descriptor_before =
      ReadText(manager_->GetCurrentProject()->filepath);
  manager_->GetCurrentProject()->name = "Descriptor switch guard";
  manager_->MarkCurrentProjectDirty();
  const size_t bound_session_id = manager_->GetCurrentSessionId();

  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, bound_session_id, false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto capture = callbacks.capture_editing_state;
  callbacks.capture_editing_state =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound)
      -> absl::Status {
    RETURN_IF_ERROR(capture(bound));
    auto* session = manager_->session_coordinator()->GetActiveRomSession();
    // Make a distinct raw-file save eligible after the descriptor step.
    session->project_file_editor_state.initialized = true;
    session->project_file_editor_state.modified = true;
    return absl::OkStatus();
  };
  bool raw_called = false;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        manager_->session_coordinator()->SwitchToSession(other_session_index);
        EXPECT_NE(manager_->GetCurrentSessionId(), bound.session_id);
        return absl::OkStatus();
      };
  callbacks.save_raw_project_file =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        raw_called = true;
        return absl::OkStatus();
      };

  const auto status =
      lifecycle.SaveActiveProjectEditingWork(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_FALSE(raw_called);
  EXPECT_EQ(ReadText(binding.project_snapshot.filepath), descriptor_before);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RejectsNestedSaveActiveProjectEditingWorkDuringCombinedSave) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Nested active guard";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(*manager_,
                                                              session_id, true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound) {
        const auto nested =
            lifecycle.SaveActiveProjectEditingWork(bound, true, callbacks);
        EXPECT_FALSE(nested.ok());
        EXPECT_TRUE(lifecycle.ShouldDeferProjectNativeCompletion());
        return save_descriptor(bound);
      };

  ASSERT_OK(lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks));
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       CombinedProjectSaveRestoresDeferralAfterDescriptorFailure) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  manager_->GetCurrentProject()->name = "Defer cleanup on failure";
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const size_t session_id = manager_->GetCurrentSessionId();
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(*manager_,
                                                              session_id, true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;

  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto save_descriptor = callbacks.save_project_descriptor;
  callbacks.save_project_descriptor =
      [](const RomLifecycleManager::ProjectEditingSaveBinding&) {
        return absl::InternalError("descriptor failed");
      };

  const auto status =
      lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks);
  EXPECT_FALSE(status.ok());
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
  callbacks.save_project_descriptor = save_descriptor;
  ASSERT_OK(lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks));
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RawRomSaveCurrentSessionAllowsEmptyProjectPaths) {
  ASSERT_TRUE(manager_->GetCurrentProject()->filepath.empty());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->SaveCurrentSession());
  EXPECT_EQ(ReadByteAt(source_, 0x1234), 0xA5);
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       DirtyRomBaselineChangeStopsBeforeProjectWrite) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  const auto descriptor_before =
      ReadText(manager_->GetCurrentProject()->filepath);
  manager_->MarkCurrentProjectDirty();
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, manager_->GetCurrentSessionId(), true);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;
  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  auto callbacks =
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_);
  const auto capture = callbacks.capture_editing_state;
  bool descriptor_called = false;
  callbacks.capture_editing_state =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding& bound)
      -> absl::Status {
    RETURN_IF_ERROR(capture(bound));
    auto* session = manager_->session_coordinator()->GetActiveRomSession();
    EXPECT_TRUE(session->rom.dirty());
    EXPECT_TRUE(session->rom_baseline.has_value());
    session->rom_baseline->hashes.sha1 = "replacement-baseline";
    return absl::OkStatus();
  };
  callbacks.save_project_descriptor =
      [&](const RomLifecycleManager::ProjectEditingSaveBinding&) {
        descriptor_called = true;
        return absl::OkStatus();
      };
  const auto status =
      lifecycle.SaveProjectWorkBeforeRomSave(binding, true, callbacks);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_FALSE(descriptor_called);
  EXPECT_TRUE(manager_->GetCurrentRom()->dirty());
  EXPECT_TRUE(manager_->IsCurrentProjectDirty());
  EXPECT_FALSE(lifecycle.ShouldDeferProjectNativeCompletion());
  EXPECT_EQ(ReadText(binding.project_snapshot.filepath), descriptor_before);
}

TEST_F(NativeSaveReceiptIntegrationTest,
       UnloadedSessionProjectEditingPhaseDoesNotRequireRom) {
  manager_->CreateNewSession();
  ASSERT_NE(manager_->GetCurrentRom(), nullptr);
  ASSERT_FALSE(manager_->GetCurrentRom()->is_loaded());
  const auto binding_result =
      EditorManagerProjectSaveBindingTestPeer::CaptureBinding(
          *manager_, manager_->GetCurrentSessionId(), false);
  ASSERT_OK(binding_result.status());
  const auto& binding = *binding_result;
  auto& lifecycle =
      EditorManagerProjectSaveBindingTestPeer::Lifecycle(*manager_);
  ASSERT_OK(lifecycle.SaveActiveProjectEditingWork(
      binding, false,
      EditorManagerProjectSaveBindingTestPeer::MakeCallbacks(*manager_)));
  EXPECT_FALSE(manager_->GetCurrentRom()->is_loaded());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       AdoptRomHashClearsEditableIdentityMismatchInSha1Format) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  auto* project = manager_->GetCurrentProject();
  project->rom_metadata.expected_hash = std::string(40, 'a');
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  session->project_context = *project;
  // The bound editing source is exempt from the warning, yet graphics layout
  // resolution still refuses it.
  ASSERT_FALSE(manager_->IsRomHashMismatch());
  ASSERT_TRUE(manager_->IsRomIdentityMismatch());
  const auto refused =
      core::ResolveGfxSheetLayout(session->rom, *session->project_context);
  ASSERT_FALSE(refused.ok());
  ASSERT_TRUE(
      absl::StrContains(refused.status().message(), "expected ROM identity"))
      << refused.status();

  ASSERT_OK(manager_->AdoptCurrentRomHashForProject());

  const std::string adopted = project->rom_metadata.expected_hash;
  EXPECT_EQ(adopted.size(), 40u);
  EXPECT_NE(adopted, std::string(40, 'a'));
  EXPECT_FALSE(manager_->IsRomIdentityMismatch());
  EXPECT_EQ(session->project_context->rom_metadata.expected_hash, adopted);
  EXPECT_NE(ReadText(project->filepath).find(adopted), std::string::npos);
  // The identity gate passes; later layout checks may still reject the
  // synthetic test ROM for unrelated reasons.
  const auto layout =
      core::ResolveGfxSheetLayout(session->rom, *session->project_context);
  EXPECT_FALSE(!layout.ok() && absl::StrContains(layout.status().message(),
                                                 "expected ROM identity"))
      << layout.status();
}

TEST_F(NativeSaveReceiptIntegrationTest, AdoptRomHashKeepsCrc32Format) {
  ASSERT_NO_FATAL_FAILURE(BindProject());
  auto* project = manager_->GetCurrentProject();
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(manager_->IsRomIdentityMismatch());

  ASSERT_OK(manager_->AdoptCurrentRomHashForProject());

  EXPECT_EQ(project->rom_metadata.expected_hash.size(), 8u);
  EXPECT_FALSE(manager_->IsRomIdentityMismatch());
  EXPECT_FALSE(manager_->IsRomHashMismatch());
}

TEST_F(NativeSaveReceiptIntegrationTest,
       RawRomAutosaveAllowsEmptyProjectPaths) {
  ASSERT_TRUE(manager_->GetCurrentProject()->filepath.empty());
  ASSERT_OK(manager_->GetCurrentRom()->WriteByte(0x1234, 0xA5));
  ASSERT_OK(manager_->AutosaveActiveSession());
  EXPECT_EQ(ReadByteAt(source_, 0x1234), 0xA5);
  EXPECT_FALSE(manager_->GetCurrentRom()->dirty());
}

TEST_F(RomLifecycleRebindPolicyTest, GuardedManifestRequiresExactBackingFile) {
  LoadManifest();
  for (const auto policy :
       {project::RomWritePolicy::kBlock, project::RomWritePolicy::kWarn}) {
    project_.rom_metadata.write_policy = policy;
    rom_.set_filename(development_.string());
    EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
    // Same basename and byte-identical content are not the same backing file.
    rom_.set_filename(alternate_.string());
    const auto status = lifecycle_.CheckRomRebindPolicy(&rom_);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_NE(status.message().find("Project source binding"),
              absl::string_view::npos);
    EXPECT_NE(status.message().find(development_.string()),
              absl::string_view::npos);
    EXPECT_NE(status.message().find(alternate_.string()),
              absl::string_view::npos);
    EXPECT_FALSE(lifecycle_.IsRomWriteConfirmPending());
    EXPECT_EQ(project_.rom_filename, development_.string());
    EXPECT_EQ(project_.rom_metadata.expected_hash, "unchanged expectation");
  }
}

TEST_F(RomLifecycleRebindPolicyTest, GuardedManifestAcceptsEquivalentAliases) {
  LoadManifest();
  project_.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  rom_.set_filename((root_ / "Roms" / "." / "dev.sfc").string());
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());

  const auto hard_alias = root_ / "hard-alias.sfc";
  std::filesystem::create_hard_link(development_, hard_alias);
  rom_.set_filename(hard_alias.string());
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
#ifndef _WIN32
  const auto symlink_alias = root_ / "symlink-alias.sfc";
  std::filesystem::create_symlink(development_, symlink_alias);
  rom_.set_filename(symlink_alias.string());
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
#endif
}

#ifndef _WIN32
TEST_F(RomLifecycleRebindPolicyTest,
       ManifestSymlinkKeepsCanonicalBindingWritable) {
  const auto manifest_alias = root_ / "Roms" / "manifest-dev-alias.sfc";
  std::filesystem::create_symlink(development_, manifest_alias);
  ASSERT_OK(project_.hack_manifest.LoadFromString(R"json({
    "manifest_version": 2,
    "hack_name": "Rebind Policy",
    "build_pipeline": {
      "dev_rom": "Roms/manifest-dev-alias.sfc",
      "patched_rom": "Roms/devx.sfc"
    }
  })json"));
  // Swap binds the accepted alias to the canonical development-ROM path.
  rom_.set_filename(std::filesystem::canonical(manifest_alias).string());
  project_.rom_filename = rom_.filename();
  RomSession session(std::move(rom_));
  ASSERT_TRUE(session.rom_baseline.has_value());
  lifecycle_.ActivateRomIdentity(&session);
  ASSERT_FALSE(lifecycle_.current_rom_hash().empty());
  const std::string expected_hash =
      lifecycle_.current_rom_hash() == "00000000" ? "ffffffff" : "00000000";
  project_.rom_metadata.expected_hash = expected_hash;
  ASSERT_EQ(session.rom_baseline->hashes.Match(expected_hash),
            util::RomHashMatch::kMismatch);

  for (const auto policy :
       {project::RomWritePolicy::kBlock, project::RomWritePolicy::kWarn}) {
    project_.rom_metadata.write_policy = policy;
    EXPECT_OK(lifecycle_.CheckRomRebindPolicy(&session.rom));
    EXPECT_OK(lifecycle_.CheckRomWritePolicy(&session.rom));
    EXPECT_FALSE(lifecycle_.IsRomHashMismatch());
    EXPECT_FALSE(lifecycle_.IsRomWriteConfirmPending());
  }
  EXPECT_EQ(project_.rom_metadata.expected_hash, expected_hash);
  EXPECT_EQ(project_.hack_manifest.build_pipeline().dev_rom,
            "Roms/manifest-dev-alias.sfc");
}
#endif

TEST_F(RomLifecycleRebindPolicyTest,
       OutputProtectionAndAllowPolicyAreUnchanged) {
  LoadManifest();
  rom_.set_filename(output_.string());
  for (const auto policy :
       {project::RomWritePolicy::kBlock, project::RomWritePolicy::kWarn}) {
    project_.rom_metadata.write_policy = policy;
    const auto status = lifecycle_.CheckRomRebindPolicy(&rom_);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_NE(status.message().find("build output"), absl::string_view::npos);
  }
  project_.rom_metadata.write_policy = project::RomWritePolicy::kAllow;
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
  rom_.set_filename(alternate_.string());
  EXPECT_TRUE(lifecycle_.CheckRomRebindPolicy(&rom_).ok());
  EXPECT_EQ(project_.rom_metadata.expected_hash, "unchanged expectation");
}

TEST_F(RomLifecycleRebindPolicyTest,
       DraftBundleNamedRomDoesNotFalseMatchForeignBuildOutput) {
  const auto source_bundle = root_ / "Source.yazeproj";
  const auto draft_bundle = root_ / "Draft.yazeproj";
  std::filesystem::create_directories(source_bundle);
  std::filesystem::create_directories(draft_bundle);
  const auto source_rom = source_bundle / "rom";
  const auto draft_rom = draft_bundle / "rom";
  WriteTestRom(source_rom);
  WriteTestRom(draft_rom);

  Rom loaded_draft_rom;
  ASSERT_OK(loaded_draft_rom.LoadFromFile(draft_rom.string()));

  project::YazeProject draft_project;
  draft_project.name = "Draft Proposal";
  draft_project.filepath = (draft_bundle / "project.yaze").string();
  draft_project.rom_filename = "rom";
  draft_project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_OK(draft_project.hack_manifest.LoadFromString(absl::StrFormat(
      R"json({
    "manifest_version": 2,
    "hack_name": "Draft Proposal",
    "build_pipeline": {
      "dev_rom": "%s",
      "patched_rom": "%s"
    }
  })json",
      source_rom.generic_string(), source_rom.generic_string())));

  RomSession draft_session(std::move(loaded_draft_rom));
  draft_project.rom_metadata.expected_hash =
      draft_session.rom_baseline->hashes.crc32;
  RomLifecycleManager draft_lifecycle;
  draft_lifecycle.SetProjectContext(&draft_project);
  draft_lifecycle.ActivateRomIdentity(&draft_session);

  EXPECT_OK(draft_lifecycle.CheckRomOpenPolicy(&draft_session.rom));
  EXPECT_OK(draft_lifecycle.CheckRomWritePolicy(&draft_session.rom));
}

TEST_F(RomLifecycleRebindPolicyTest,
       SelfContradictoryManifestDevEqualsPatchedDoesNotBlockDevRom) {
  project_.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project_.build_target.clear();
  ASSERT_OK(project_.hack_manifest.LoadFromString(R"json({
    "manifest_version": 2,
    "hack_name": "Self Contradictory Pipeline",
    "build_pipeline": {
      "dev_rom": "Roms/dev.sfc",
      "patched_rom": "Roms/dev.sfc"
    }
  })json"));

  RomSession dev_session(std::move(rom_));
  project_.rom_metadata.expected_hash = dev_session.rom_baseline->hashes.crc32;
  lifecycle_.ActivateRomIdentity(&dev_session);

  EXPECT_OK(lifecycle_.CheckRomOpenPolicy(&dev_session.rom));
  EXPECT_OK(lifecycle_.CheckRomWritePolicy(&dev_session.rom));
}

}  // namespace
}  // namespace yaze::editor
