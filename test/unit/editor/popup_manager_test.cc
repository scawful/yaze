#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/menu/status_bar.h"
#include "util/build_identity.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include "app/editor/shell/coordinator/recent_projects_model.h"
#include "nlohmann/json.hpp"
#include "util/platform_paths.h"

#include "app/editor/editor_manager.h"
#include "app/editor/shell/windows/settings_panel.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/theme_manager.h"
#include "core/features.h"
#include "editor_test_support.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "unique_temp_path.h"
#include "util/rom_hash.h"

namespace yaze::editor {
namespace {

struct ScopedImGuiContext {
  ImGuiContext* ctx = nullptr;
  ScopedImGuiContext() {
    ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 720);
    io.DeltaTime = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.ConfigMacOSXBehaviors = false;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }
  ~ScopedImGuiContext() { ImGui::DestroyContext(ctx); }
};

void RunFrames(PopupManager& popups, int frames) {
  for (int i = 0; i < frames; ++i) {
    ImGui::NewFrame();
    popups.DrawPopups();
    ImGui::Render();
  }
}

// Save As starts a save that needs confirmation, and the confirmation popup is
// shown from inside the Save As popup. Both stay visible in the manager. If
// each frame reopens both modals, they close each other, stay hidden while
// auto-sizing, and the open modal blocks all input: the app looks frozen.
TEST(PopupManagerTest, PopupShownFromAnotherPopupStaysOpen) {
  ScopedImGuiContext imgui;
  PopupManager popups(nullptr);
  int confirm_appearances = 0;
  int save_as_appearances = 0;
  popups.RegisterPopup("Save As", PopupType::kFileOperation, [&] {
    if (ImGui::IsWindowAppearing()) {
      ++save_as_appearances;
    }
    if (!popups.IsVisible("Confirm")) {
      popups.Show("Confirm");
    }
  });
  popups.RegisterPopup("Confirm", PopupType::kConfirmation, [&] {
    if (ImGui::IsWindowAppearing()) {
      ++confirm_appearances;
    }
  });

  popups.Show("Save As");
  RunFrames(popups, 12);
  EXPECT_EQ(confirm_appearances, 1)
      << "the confirmation popup is reopened every frame";
  EXPECT_EQ(save_as_appearances, 1);
  EXPECT_TRUE(popups.IsVisible("Save As"));
  EXPECT_TRUE(popups.IsVisible("Confirm"));
}

// Closing the top popup returns to the one underneath.
TEST(PopupManagerTest, HidingTopPopupRedrawsTheOneBelow) {
  ScopedImGuiContext imgui;
  PopupManager popups(nullptr);
  int lower_draws = 0;
  popups.RegisterPopup("Lower", PopupType::kFileOperation,
                       [&] { ++lower_draws; });
  popups.RegisterPopup("Upper", PopupType::kConfirmation, [] {});

  popups.Show("Lower");
  RunFrames(popups, 3);
  popups.Show("Upper");
  RunFrames(popups, 3);
  popups.Hide("Upper");
  const int lower_before = lower_draws;
  RunFrames(popups, 4);
  EXPECT_GT(lower_draws, lower_before);
}

// These tests drive the production popup with ImGui input events. NullRenderer
// has no platform window, and every save targets a disposable fixture folder.
class SaveAsPopupTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = test::UniqueTempPath("yaze_save_as_popup");
    std::filesystem::create_directories(root_);
    manager_ = std::make_unique<EditorManager>();
    test::InitializeWithIsolatedSettings(*manager_, &renderer_);
    manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager_->user_settings().prefs().backup_before_save = false;
    Open("oos168.sfc");
  }

  void TearDown() override {
    manager_.reset();
    core::FeatureFlags::get() = original_flags_;
    gui::WidgetIdRegistry::Instance().Clear();
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  void Open(const char* name) {
    source_ = root_ / name;
    std::vector<uint8_t> bytes(512 * 1024, 0);
    const std::string title = "THE LEGEND OF ZELDA";
    std::copy(title.begin(), title.end(), bytes.begin() + 0x7FC0);
    {
      std::ofstream out(source_, std::ios::binary);
      out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    ASSERT_TRUE(manager_->OpenRomOrProject(source_.string()).ok());
    // Exercise the actual manager save and disk commit without asking a
    // synthetic ROM to serialize unloaded dungeon/graphics assets.
    auto& flags = core::FeatureFlags::get();
    flags.kSaveDungeonMaps = false;
    flags.kSaveGraphicsSheet = false;
    flags.kSaveMessages = false;
    flags.kSaveAllPalettes = false;
    flags.kSaveGfxGroups = false;
    flags.dungeon.kSaveObjects = false;
    flags.dungeon.kSaveSprites = false;
    flags.dungeon.kSaveRoomHeaders = false;
    flags.dungeon.kSaveTorches = false;
    flags.dungeon.kSavePits = false;
    flags.dungeon.kSaveBlocks = false;
    flags.dungeon.kSaveCollision = false;
    flags.dungeon.kSaveWaterFillZones = false;
    flags.dungeon.kSaveChests = false;
    flags.dungeon.kSavePotItems = false;
    flags.dungeon.kSaveEntrances = false;
    flags.dungeon.kSavePalettes = false;
    flags.overworld.kSaveOverworldMaps = false;
    flags.overworld.kSaveOverworldEntrances = false;
    flags.overworld.kSaveOverworldExits = false;
    flags.overworld.kSaveOverworldItems = false;
    flags.overworld.kSaveOverworldProperties = false;
    flags.overworld.kSaveOverworldSprites = false;
    manager_->user_settings().prefs().backup_before_save = false;
    auto* project = manager_->GetCurrentProject();
    project->workspace_settings.backup_on_save = false;
    project->rom_metadata.expected_hash.clear();
  }

  void Frame(std::function<void(ImGuiIO&)> events = {}) {
    if (events)
      events(ImGui::GetIO());
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    if (draw_settings_) {
      ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(1200, 700), ImGuiCond_Always);
      ImGui::Begin("Settings test", nullptr, ImGuiWindowFlags_NoSavedSettings);
      manager_->GetCurrentEditorSet()->GetSettingsPanel()->Draw();
      ImGui::End();
    } else {
      manager_->popup_manager()->DrawPopups();
    }
    ImGui::Render();
  }

  void Show() {
    manager_->popup_manager()->Show(PopupID::kSaveAs);
    Frame();
    Frame();
    Frame();
  }

  void Click(const char* path) {
    const auto widget = gui::WidgetIdRegistry::Instance().GetWidgetInfo(path);
    ASSERT_TRUE(widget.has_value()) << path;
    ASSERT_TRUE(widget->bounds.valid);
    const auto b = widget->bounds;
    Frame([&](ImGuiIO& io) {
      io.AddMousePosEvent((b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2);
    });
    Frame([](ImGuiIO& io) { io.AddMouseButtonEvent(0, true); });
    Frame([](ImGuiIO& io) { io.AddMouseButtonEvent(0, false); });
  }

  void Filename(const char* value) {
    Click("SaveAs/input:Filename");
    Frame([](ImGuiIO& io) {
      io.AddKeyEvent(ImGuiMod_Ctrl, true);
      io.AddKeyEvent(ImGuiKey_A, true);
    });
    Frame([](ImGuiIO& io) {
      io.AddKeyEvent(ImGuiKey_A, false);
      io.AddKeyEvent(ImGuiMod_Ctrl, false);
    });
    Frame([&](ImGuiIO& io) { io.AddInputCharactersUTF8(value); });
  }

  void ExpectSaved(const std::filesystem::path& path, uint8_t expected = 0) {
    ASSERT_TRUE(std::filesystem::exists(path)) << path;
    EXPECT_EQ(manager_->GetCurrentRom()->filename(), path.string());
    EXPECT_FALSE(manager_->popup_manager()->IsVisible(PopupID::kSaveAs));
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
    ASSERT_TRUE(reopened.ReadByte(0x1234).ok());
    EXPECT_EQ(*reopened.ReadByte(0x1234), expected);
  }

  bool draw_settings_ = false;
  ScopedImGuiContext imgui_;
  core::FeatureFlags::Flags original_flags_ = core::FeatureFlags::get();
  gfx::NullRenderer renderer_;
  std::unique_ptr<EditorManager> manager_;
  std::filesystem::path root_;
  std::filesystem::path source_;
};

TEST_F(SaveAsPopupTest, SuggestsAvailableSiblingAndReadsBackSavedBytes) {
  std::ofstream(root_ / "oos168-copy.sfc").put('a');
  std::ofstream(root_ / "oos168-copy-2.sfc").put('b');
  ASSERT_TRUE(manager_->GetCurrentRom()->WriteByte(0x1234, 0x5A).ok());
  Show();
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "oos168-copy-3.sfc", 0x5A);
  Rom source;
  ASSERT_TRUE(source.LoadFromFile(source_.string()).ok());
  EXPECT_EQ(*source.ReadByte(0x1234), 0);
  EXPECT_EQ(std::filesystem::file_size(root_ / "oos168-copy.sfc"), 1u);
}

TEST_F(SaveAsPopupTest, FilenameWithoutExtensionUsesSourceFolder) {
  Show();
  Filename("overworld-save");
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "overworld-save.sfc");
}

TEST_F(SaveAsPopupTest, RecognizesUppercaseExtension) {
  Show();
  Filename("dungeon-save.SMC");
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "dungeon-save.SMC");
}

TEST_F(SaveAsPopupTest, ExtensionMustBeTheSuffix) {
  Show();
  Filename("dungeon.sfc.copy");
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "dungeon.sfc.copy.sfc");
}

TEST_F(SaveAsPopupTest, CancelResetsEditedFilename) {
  Show();
  Filename("cancelled");
  Click("SaveAs/button:Cancel");
  EXPECT_FALSE(manager_->popup_manager()->IsVisible(PopupID::kSaveAs));
  Show();
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "oos168-copy.sfc");
  EXPECT_FALSE(std::filesystem::exists(root_ / "cancelled.sfc"));
}

TEST_F(SaveAsPopupTest, NewSourceDoesNotReusePreviousFilename) {
  Show();
  Filename("stale");
  Click("SaveAs/button:Cancel");
  Open("second.SMC");
  Show();
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "second-copy.SMC");
}

TEST_F(SaveAsPopupTest, RejectsPathInFilenameWithoutSaving) {
  Show();
  Filename("../outside");
  Click("SaveAs/button:Save");
  EXPECT_TRUE(manager_->popup_manager()->IsVisible(PopupID::kSaveAs));
  EXPECT_EQ(manager_->GetCurrentRom()->filename(), source_.string());
  Filename("valid");
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "valid.sfc");
}

TEST_F(SaveAsPopupTest, ConfirmationPreservesTypedDestination) {
  auto* project = manager_->GetCurrentProject();
  project->name = "Save confirmation fixture";
  project->filepath = (root_ / "fixture.yaze").string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kWarn;
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(manager_->GetCurrentRom()->WriteByte(0x1234, 0x42).ok());
  Show();
  Filename("confirmed");
  Click("SaveAs/button:Save");
  EXPECT_TRUE(manager_->IsRomWriteConfirmPending());
  EXPECT_FALSE(std::filesystem::exists(root_ / "confirmed.sfc"));
  Frame();
  Frame();
  Click("RomWriteConfirm/button:Save anyway");
  ExpectSaved(root_ / "confirmed.sfc", 0x42);
}

TEST_F(SaveAsPopupTest, LegacyRecentCrcCacheRescansAndPreservesAnnotations) {
  const auto config = util::PlatformPaths::GetConfigDirectory();
  ASSERT_TRUE(config.ok());
  const auto cache_path = *config / "recent_files_cache.json";
  const auto mtime =
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::filesystem::last_write_time(source_).time_since_epoch())
          .count();
  auto* rom = manager_->GetCurrentRom();
  const auto identity =
      util::ComputeRomIdentityHashes(rom->data(), rom->size());
  nlohmann::json cache = {{"version", 1},
                          {"entries",
                           {{source_.string(),
                             {{"size", rom->size()},
                              {"mtime", mtime},
                              {"crc32", identity.legacy_crc32},
                              {"pinned", true},
                              {"display_name_override", "Keep name"},
                              {"notes", "Keep notes"}}}}}};
  std::ofstream(cache_path) << cache.dump();
  RecentProjectsModel model;
  model.AddRecent(source_.string());
  model.Refresh(true);
  auto find_entry = [&]() -> const RecentProject* {
    for (const auto& e : model.entries())
      if (e.filepath == source_.string())
        return &e;
    return nullptr;
  };
  ASSERT_NE(find_entry(), nullptr);
  EXPECT_NE(find_entry()->crc32, identity.legacy_crc32);
  for (int attempt = 0; attempt < 100 && find_entry()->crc32.empty();
       ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    model.Refresh();
  }
  std::string uppercase = identity.crc32;
  std::transform(uppercase.begin(), uppercase.end(), uppercase.begin(),
                 ::toupper);
  EXPECT_EQ(find_entry()->crc32, uppercase);
  EXPECT_TRUE(find_entry()->pinned);
  EXPECT_EQ(find_entry()->display_name_override, "Keep name");
  EXPECT_EQ(find_entry()->notes, "Keep notes");
  std::ifstream file(cache_path);
  const auto saved = nlohmann::json::parse(file);
  EXPECT_EQ(saved.at("crc32_algorithm"), "ieee");
  RecentProjectsModel reopened;
  reopened.Refresh(true);
  bool matched = false;
  for (const auto& e : reopened.entries()) {
    if (e.filepath == source_.string())
      matched = e.crc32 == uppercase && e.pinned;
  }
  EXPECT_TRUE(matched);
}

TEST_F(SaveAsPopupTest,
       LegacyProjectOpenPreservesFileAndHashPolicyRejectsForeignRom) {
  auto* rom = manager_->GetCurrentRom();
  const auto identity =
      util::ComputeRomIdentityHashes(rom->data(), rom->size());
  const auto project_path = root_ / "legacy.yaze";
  auto* project = manager_->GetCurrentProject();
  project->name = "Legacy checksum project";
  project->filepath = project_path.string();
  project->rom_filename = source_.string();
  project->rom_metadata.expected_hash = identity.legacy_crc32;
  project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_TRUE(project->Save().ok());
  const auto project_hash = util::ComputeFileSha1Hex(project_path.string());
  // Opening the active project activates its existing session. Preserve its
  // unsaved buffers and identity before exercising a genuine fresh legacy open.
  const auto active_session_id = manager_->GetCurrentSessionId();
  const auto source_hash_before_reopen =
      util::ComputeFileSha1Hex(source_.string());
  ASSERT_TRUE(rom->WriteByte(0x120, 0xA5).ok());
  const auto pending_bytes = rom->vector();
  project->name = "Unsaved legacy project";
  manager_->MarkCurrentProjectDirty();
  const auto duplicate = manager_->OpenRomOrProject(project_path.string());
  ASSERT_TRUE(duplicate.ok()) << duplicate;
  EXPECT_EQ(manager_->GetActiveSessionCount(), 1u);
  EXPECT_EQ(manager_->GetCurrentSessionId(), active_session_id);
  EXPECT_EQ(manager_->GetCurrentRom(), rom);
  EXPECT_EQ(manager_->GetCurrentProject(), project);
  EXPECT_EQ(rom->vector(), pending_bytes);
  EXPECT_TRUE(rom->dirty());
  EXPECT_TRUE(manager_->IsCurrentProjectDirty());
  EXPECT_EQ(project->name, "Unsaved legacy project");
  EXPECT_FALSE(manager_->HasPendingUnsavedSessionAction());
  EXPECT_EQ(util::ComputeFileSha1Hex(source_.string()),
            source_hash_before_reopen);
  EXPECT_EQ(util::ComputeFileSha1Hex(project_path.string()), project_hash);
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  const auto opened = manager_->OpenRomOrProject(project_path.string());
  ASSERT_TRUE(opened.ok()) << opened;
  EXPECT_EQ(util::ComputeFileSha1Hex(project_path.string()), project_hash);
  project = manager_->GetCurrentProject();
  rom = manager_->GetCurrentRom();
  EXPECT_EQ(project->rom_metadata.expected_hash, identity.legacy_crc32);
  EXPECT_EQ(manager_->GetCurrentRomHash(), identity.crc32);
  // The existing editable-target policy bypasses expected_hash. Use a distinct
  // configured target in memory to exercise the actual hash-policy branch.
  project->rom_filename = (root_ / "configured-other.sfc").string();
  for (const auto& expected :
       {identity.crc32, identity.legacy_crc32, identity.sha1}) {
    project->rom_metadata.expected_hash = expected;
    EXPECT_FALSE(manager_->IsRomHashMismatch()) << expected;
  }
  auto foreign = rom->vector();
  foreign[0] ^= 1;
  const auto foreign_identity =
      util::ComputeRomIdentityHashes(foreign.data(), foreign.size());
  const auto destination = root_ / "preserve.sfc";
  std::ofstream(destination, std::ios::binary) << "PRESERVE";
  const auto source_hash = util::ComputeFileSha1Hex(source_.string());
  const auto destination_hash = util::ComputeFileSha1Hex(destination.string());
  ASSERT_TRUE(rom->WriteByte(0x1234, 0x72).ok());
  const auto bytes = rom->vector();
  const auto session_id = manager_->GetCurrentSessionId();
  for (const auto& expected :
       {foreign_identity.crc32, foreign_identity.legacy_crc32,
        foreign_identity.sha1}) {
    project->rom_metadata.expected_hash = expected;
    EXPECT_TRUE(manager_->IsRomHashMismatch());
    EXPECT_EQ(manager_->SaveRomAs(destination.string()).code(),
              absl::StatusCode::kPermissionDenied);
    EXPECT_EQ(manager_->SaveRom().code(), absl::StatusCode::kPermissionDenied);
    EXPECT_EQ(rom->vector(), bytes);
    EXPECT_TRUE(rom->dirty());
    EXPECT_EQ(manager_->GetCurrentSessionId(), session_id);
    EXPECT_EQ(rom->filename(), source_.string());
    EXPECT_EQ(util::ComputeFileSha1Hex(source_.string()), source_hash);
    EXPECT_EQ(util::ComputeFileSha1Hex(destination.string()), destination_hash);
    EXPECT_EQ(util::ComputeFileSha1Hex(project_path.string()), project_hash);
  }
}

TEST_F(SaveAsPopupTest,
       LegacyHashUpgradesOnlyByExplicitSettingsActionAndReopens) {
  auto* project = manager_->GetCurrentProject();
  project->name = "Explicit CRC update";
  project->filepath = (root_ / "identity.yaze").string();
  // Keep this an identity-policy test, not the editable-target exemption.
  project->rom_filename = (root_ / "configured-other.sfc").string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  auto* rom = manager_->GetCurrentRom();
  const auto identity =
      util::ComputeRomIdentityHashes(rom->data(), rom->size());
  project->rom_metadata.expected_hash = identity.legacy_crc32;
  ASSERT_TRUE(project->Save().ok());
  ASSERT_FALSE(manager_->IsRomHashMismatch());
  ASSERT_TRUE(rom->WriteByte(0x1234, 0x54).ok());
  const auto source_hash = util::ComputeFileSha1Hex(source_.string());
  Show();
  Filename("legacy-saved");
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "legacy-saved.sfc", 0x54);
  EXPECT_EQ(util::ComputeFileSha1Hex(source_.string()), source_hash);
  const auto standard = util::ComputeRomHash(rom->data(), rom->size());
  EXPECT_EQ(manager_->GetCurrentRomHash(), standard);
  EXPECT_EQ(project->rom_metadata.expected_hash, identity.legacy_crc32);
  EXPECT_TRUE(manager_->IsRomHashMismatch());
  draw_settings_ = true;
  Frame();
  Frame();
  Click("Settings/tab:Project");
  Frame();
  Click("Settings/button:Use Current ROM Hash");
  EXPECT_EQ(project->rom_metadata.expected_hash, standard);
  project->rom_filename = (root_ / "legacy-saved.sfc").string();
  ASSERT_TRUE(project->Save().ok());
  const auto saved_project_hash = util::ComputeFileSha1Hex(project->filepath);
  const auto saved_project = project->filepath;
  manager_.reset();
  manager_ = std::make_unique<EditorManager>();
  test::InitializeWithIsolatedSettings(*manager_, &renderer_);
  manager_->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_TRUE(manager_->OpenRomOrProject(saved_project).ok());
  EXPECT_EQ(manager_->GetCurrentRomHash(), standard);
  EXPECT_EQ(manager_->GetCurrentProject()->rom_metadata.expected_hash,
            standard);
  EXPECT_EQ(util::ComputeFileSha1Hex(saved_project), saved_project_hash);
}

TEST_F(SaveAsPopupTest, SettingsHashUsesSaveIdentityAndSurvivesProjectCapture) {
  auto* project = manager_->GetCurrentProject();
  project->name = "Settings identity fixture";
  project->filepath = (root_ / "fixture.yaze").string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  project->rom_metadata.expected_hash = "deadbeef";
  ASSERT_TRUE(project->Save().ok());
  const auto identity_hash = manager_->GetCurrentRomHash();
  ASSERT_FALSE(identity_hash.empty());
  ASSERT_TRUE(manager_->GetCurrentRom()->WriteByte(0x1234, 0x72).ok());
  ASSERT_NE(identity_hash,
            util::ComputeRomHash(manager_->GetCurrentRom()->data(),
                                 manager_->GetCurrentRom()->size()));
  ASSERT_TRUE(manager_->IsRomHashMismatch());

  draw_settings_ = true;
  Frame();
  Frame();
  Click("Settings/tab:Project");
  Frame();
  Click("Settings/button:Use Current ROM Hash");
  Frame();
  EXPECT_EQ(project->rom_metadata.expected_hash, identity_hash);
  EXPECT_FALSE(manager_->IsRomHashMismatch());
  project::YazeProject on_disk;
  ASSERT_TRUE(on_disk.Open((root_ / "fixture.yaze").string()).ok());
  EXPECT_EQ(on_disk.rom_metadata.expected_hash, identity_hash);

  draw_settings_ = false;
  Show();
  Filename("settings-confirmed");
  Click("SaveAs/button:Save");
  ExpectSaved(root_ / "settings-confirmed.sfc", 0x72);
  EXPECT_EQ(project->rom_metadata.expected_hash, identity_hash);
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_EQ(session->project_context->rom_metadata.expected_hash,
            identity_hash);
}

TEST_F(SaveAsPopupTest, SettingsHashUsesAdoptPathAndKeepsSha1Format) {
  auto* project = manager_->GetCurrentProject();
  project->name = "Settings adopt fixture";
  project->filepath = (root_ / "adopt.yaze").string();
  // A configured target other than the loaded ROM, so the editable-target
  // exemption does not hide the identity check.
  project->rom_filename = (root_ / "configured-other.sfc").string();
  project->rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  auto* rom = manager_->GetCurrentRom();
  const auto identity =
      util::ComputeRomIdentityHashes(rom->data(), rom->size());
  auto foreign = rom->vector();
  foreign[0] ^= 1;
  const auto foreign_sha1 =
      util::ComputeRomIdentityHashes(foreign.data(), foreign.size()).sha1;
  ASSERT_EQ(foreign_sha1.size(), 40u);
  project->rom_metadata.expected_hash = foreign_sha1;
  ASSERT_TRUE(project->Save().ok());
  ASSERT_TRUE(manager_->IsRomIdentityMismatch());

  draw_settings_ = true;
  Frame();
  Frame();
  Click("Settings/tab:Project");
  Frame();
  Click("Settings/button:Use Current ROM Hash");
  Frame();
  // Same result as ROM Information > Adopt Current ROM Hash: SHA-1 stays
  // SHA-1, and the session's project copy (read by graphics layout) follows.
  EXPECT_EQ(project->rom_metadata.expected_hash, identity.sha1);
  EXPECT_FALSE(manager_->IsRomIdentityMismatch());
  project::YazeProject on_disk;
  ASSERT_TRUE(on_disk.Open((root_ / "adopt.yaze").string()).ok());
  EXPECT_EQ(on_disk.rom_metadata.expected_hash, identity.sha1);
  auto* session = manager_->session_coordinator()->GetActiveRomSession();
  ASSERT_NE(session, nullptr);
  ASSERT_TRUE(session->project_context.has_value());
  EXPECT_EQ(session->project_context->rom_metadata.expected_hash,
            identity.sha1);
}

TEST_F(SaveAsPopupTest, PopupsScaleWithoutButtonCutoffAcrossScaleMatrix) {
  auto& mgr = gui::ThemeManager::Get();
  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyTheme(gui::kCharcoalThemeName);
  ImGui::GetIO().DisplaySize = ImVec2(1440.0f, 900.0f);

  constexpr float kScales[] = {0.9f, 1.0f, 1.25f, 1.5f};
  for (float scale : kScales) {
    ImGui::GetStyle().FontScaleMain = scale;
    mgr.UpdateTransition();

    for (const char* popup_id :
         {PopupID::kDisplaySettings, PopupID::kFeatureFlags,
          PopupID::kDataIntegrity, PopupID::kSaveAs}) {
      manager_->popup_manager()->Show(popup_id);
      Frame();
      Frame();
      const ImGuiWindow* win = ImGui::FindWindowByName(popup_id);
      ASSERT_NE(win, nullptr) << popup_id << " at scale " << scale;
      EXPECT_LE(win->Size.x, ImGui::GetIO().DisplaySize.x + 1.0f)
          << popup_id << " at scale " << scale;
      EXPECT_LE(win->Size.y, ImGui::GetIO().DisplaySize.y + 1.0f)
          << popup_id << " at scale " << scale;
      EXPECT_LE(win->DC.CursorMaxPos.x, win->Pos.x + win->Size.x + 2.0f)
          << popup_id << " horizontal overflow at scale " << scale;
      EXPECT_LE(win->DC.CursorMaxPos.y, win->Pos.y + win->Size.y + 2.0f)
          << popup_id << " vertical/footer cutoff at scale " << scale;
      manager_->popup_manager()->Hide(popup_id);
      Frame();
    }
  }

  ImGui::GetStyle().FontScaleMain = 1.0f;
  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyClassicYazeTheme(gui::DensityPreset::kNormal);
}

TEST_F(SaveAsPopupTest, MainMenuAndScaleShortcutsStayCoherentAcrossScales) {
  auto& mgr = gui::ThemeManager::Get();
  mgr.SetInterfaceScale(1.0f);
  ImGui::GetStyle().FontScaleMain = 1.0f;
  mgr.ApplyTheme(gui::kCharcoalThemeName);
  ImGui::GetIO().DisplaySize = ImVec2(1440.0f, 900.0f);

  // Populate menu_builder_ using the production DrawMainMenuBar() path first.
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
  ImGui::Begin("MenuSeedHost", nullptr,
               ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoDecoration);
  manager_->DrawMainMenuBar();
  ImGui::End();
  ImGui::Render();

  constexpr float kScales[] = {0.9f, 1.0f, 1.25f, 1.5f};
  for (size_t idx = 0; idx < std::size(kScales); ++idx) {
    const float scale = kScales[idx];
    ImGui::GetStyle().FontScaleMain = scale;
    mgr.UpdateTransition();

    const std::string host_name = "MenuParityHost_" + std::to_string(idx);
    auto draw_scaled_host = [&](std::function<void(ImGuiIO&)> events = {}) {
      if (events) {
        events(ImGui::GetIO());
      }
      gui::WidgetIdRegistry::Instance().Clear();
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
      ImGui::Begin(host_name.c_str(), nullptr,
                   ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoDecoration);
      if (ImGui::BeginMenuBar()) {
        manager_->menu_builder().Draw();
        ImGui::EndMenuBar();
      }
      ImGui::End();
      ImGui::Render();
    };

    draw_scaled_host(
        [](ImGuiIO& io) { io.AddMousePosEvent(-1000.0f, -1000.0f); });
    const ImGuiWindow* host = ImGui::FindWindowByName(host_name.c_str());
    ASSERT_NE(host, nullptr);
    const ImRect mb = host->MenuBarRect();
    const float offset_x = std::max(ImGui::GetStyle().WindowPadding.x,
                                    ImGui::GetStyle().ItemSpacing.x);
    const float click_x =
        mb.Min.x + offset_x + ImGui::CalcTextSize("File").x * 0.5f;
    const float click_y = (mb.Min.y + mb.Max.y) * 0.5f;

    draw_scaled_host(
        [&](ImGuiIO& io) { io.AddMousePosEvent(click_x, click_y); });
    draw_scaled_host([](ImGuiIO& io) { io.AddMouseButtonEvent(0, true); });
    draw_scaled_host([](ImGuiIO& io) { io.AddMouseButtonEvent(0, false); });
    draw_scaled_host();

    const ImGuiWindow* file_popup = nullptr;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
      if (w->Active && std::string(w->Name).rfind("File###Menu", 0) == 0) {
        file_popup = w;
        break;
      }
    }
    ASSERT_NE(file_popup, nullptr) << "File menu failed to open at " << scale;
    EXPECT_TRUE(file_popup->Active);
    EXPECT_LE(file_popup->DC.CursorMaxPos.x,
              file_popup->Pos.x + file_popup->Size.x + 2.0f)
        << "File menu horizontal overflow at " << scale;
    EXPECT_TRUE(gui::WidgetIdRegistry::Instance()
                    .GetWidgetInfo("menuitem:Save Project")
                    .has_value());
    EXPECT_TRUE(gui::WidgetIdRegistry::Instance()
                    .GetWidgetInfo("menuitem:Project Management...")
                    .has_value());

    // Close the popup cleanly by clicking outside it before the next scale.
    draw_scaled_host(
        [](ImGuiIO& io) { io.AddMousePosEvent(-1000.0f, -1000.0f); });
    draw_scaled_host([](ImGuiIO& io) { io.AddMouseButtonEvent(0, true); });
    draw_scaled_host([](ImGuiIO& io) { io.AddMouseButtonEvent(0, false); });
    draw_scaled_host();
  }

  // Triggering font scale shortcut coherently updates style padding via
  // ThemeManager::UpdateTransition().
  ImGui::GetStyle().FontScaleMain = 1.0f;
  mgr.UpdateTransition();
  const float base_pad_x = ImGui::GetStyle().FramePadding.x;
  manager_->shortcut_manager()->ExecuteShortcut("ui.font_scale_increase");
  mgr.UpdateTransition();
  EXPECT_GT(ImGui::GetStyle().FontScaleMain, 1.0f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FramePadding.x,
                  base_pad_x * ImGui::GetStyle().FontScaleMain);

  manager_->shortcut_manager()->ExecuteShortcut("ui.font_scale_reset");
  mgr.UpdateTransition();
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FontScaleMain, 1.0f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FramePadding.x, base_pad_x);

  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyClassicYazeTheme(gui::DensityPreset::kNormal);
}

TEST(PopupManagerTest, AboutAndWhatsNewSurfaceBuildIdentityWithoutStale051) {
  ScopedImGuiContext imgui;
  PopupManager popups(nullptr);
  popups.Initialize();

  popups.Show(PopupID::kAbout);
  popups.Show(PopupID::kWhatsNew);
  RunFrames(popups, 3);

  EXPECT_TRUE(popups.IsVisible(PopupID::kAbout));
  EXPECT_TRUE(popups.IsVisible(PopupID::kWhatsNew));

  const util::BuildIdentity build = util::ResolveBuildIdentity();
  const util::BuildChangelog changelog = util::ReadBuildChangelog();
  EXPECT_FALSE(build.git_sha.empty());
  EXPECT_FALSE(build.channel.empty());
  EXPECT_FALSE(build.built_at.empty());
  EXPECT_EQ(changelog.text.find("0.5.1"), std::string::npos);
}

TEST(StatusBarBuildIdentityTest, ChipRegistersWidgetAndOpensThisBuildPopover) {
  ScopedImGuiContext imgui;
  gui::ThemeManager::Get().ApplyClassicYazeTheme(gui::DensityPreset::kNormal);

  const std::string temp_tag = std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count());
  const auto temp_dir =
      std::filesystem::temp_directory_path() / ("yaze_statusbar_" + temp_tag);
  std::filesystem::create_directories(temp_dir);
  {
    std::ofstream info(temp_dir / "BUILD_INFO.txt", std::ios::binary);
    info << "commit=123456789abcdef\n"
         << "channel=beta-channel\n"
         << "built_at=2026-11-27T05:00:00Z\n";
  }
  {
    std::ofstream changes(temp_dir / "CHANGES.txt", std::ios::binary);
    changes << "gateway auto-reload and proposal-open\n";
  }

  StatusBar status_bar;
  status_bar.SetEnabled(true);

  util::BuildIdentityOptions opts;
  opts.executable_path = temp_dir / "yaze";
  opts.build_info_path = temp_dir / "BUILD_INFO.txt";
  opts.changes_path = temp_dir / "CHANGES.txt";
  opts.env_channel = "beta-channel";
  status_bar.SetBuildIdentityOptions(std::move(opts));

  const auto& id = status_bar.resolved_build_identity();
  EXPECT_NE(id.FormatChip().find("beta-channel"), std::string::npos);
  EXPECT_NE(id.FormatSummary().find(id.version + "+g"), std::string::npos);

  status_bar.OpenThisBuildPopover();
  for (int i = 0; i < 3; ++i) {
    gui::WidgetIdRegistry::Instance().BeginFrame();
    ImGui::NewFrame();
    status_bar.Draw();
    ImGui::Render();
    gui::WidgetIdRegistry::Instance().EndFrame();
  }

  EXPECT_TRUE(status_bar.IsThisBuildPopoverOpen());
  EXPECT_NE(gui::WidgetIdRegistry::Instance().GetWidgetId(
                "StatusBar/Button:BuildIdentity"),
            0u);

  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
}

}  // namespace
}  // namespace yaze::editor
