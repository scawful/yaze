#include "app/editor/session_restore.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "app/application.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/theme_manager.h"
#include "core/features.h"
#include "core/project.h"
#include "editor_test_support.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"
#include "test_utils/scoped_env.h"
#include "testing.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "unit/zelda3/overworld_allocation_test_rom.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

using test::ScopedEnvVar;

struct ScopedDir {
  fs::path path;
  explicit ScopedDir(fs::path p) : path(std::move(p)) {
    fs::create_directories(path);
  }
  ~ScopedDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

// NullRenderer cannot fulfill texture uploads. Give each simulated application
// lifetime its own retry queue, including when a test exits on an assertion.
class SessionRestoreTestRenderer final : public gfx::NullRenderer {
 public:
  SessionRestoreTestRenderer() { gfx::Arena::Get().ClearTextureQueue(); }
  ~SessionRestoreTestRenderer() override {
    gfx::Arena::Get().ClearTextureQueue();
  }
};

struct ScopedImGuiContext {
  ImGuiContext* prev = nullptr;
  ImGuiContext* ctx = nullptr;
  ScopedImGuiContext() {
    prev = ImGui::GetCurrentContext();
    ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.DisplaySize = ImVec2(1440.0f, 900.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures |
                       ImGuiBackendFlags_RendererHasVtxOffset;
    gui::ThemeManager::Get().ApplyTheme(gui::kCharcoalThemeName);
  }
  ~ScopedImGuiContext() {
    if (ctx) {
      ImGui::DestroyContext(ctx);
    }
    ImGui::SetCurrentContext(prev);
  }
};

void PumpFrames(EditorManager& manager, int count = 2,
                std::string* captured_log = nullptr) {
  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 display_size = io.DisplaySize;
  for (int i = 0; i < count; ++i) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(display_size);
    ImGui::Begin("SessionRestoreTestDockSpace", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking |
                     ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::DockSpace(LayoutManager::OuterDockspaceId(), ImVec2(0.0f, 0.0f),
                     ImGuiDockNodeFlags_PassthruCentralNode |
                         ImGuiDockNodeFlags_NoDockingSplit);
    if (auto* bus = ContentRegistry::Context::event_bus()) {
      bus->Publish(FrameGuiBeginEvent::Create(io.DeltaTime));
    }
    ImGui::End();
    if (auto* lm = ContentRegistry::Context::layout_manager()) {
      lm->SetMainDockspaceId(LayoutManager::OuterDockspaceId());
      lm->DrawEditorHost();
    }
    const bool log_this_frame = (captured_log != nullptr && i + 1 == count);
    if (log_this_frame) {
      ImGui::LogToBuffer();
    }
    manager.Update().IgnoreError();
    if (log_this_frame) {
      *captured_log = GImGui->LogBuffer.c_str();
      ImGui::LogFinish();
    }
    ImGui::Render();
  }
}

struct FeatureFlagsGuard {
  core::FeatureFlags::Flags prev = core::FeatureFlags::get();
  ~FeatureFlagsGuard() { core::FeatureFlags::get() = prev; }
};

fs::path WriteMinimalRom(const fs::path& dir, const std::string& filename,
                         const std::string& title) {
  const fs::path rom_path = dir / filename;
  std::vector<uint8_t> rom_data(512 * 1024, 0x00);
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < rom_data.size(); ++i) {
    rom_data[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
  EXPECT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(rom_data.data()),
            static_cast<std::streamsize>(rom_data.size()));
  EXPECT_TRUE(out.good());
  return rom_path;
}

TEST(SessionRestoreStateTest, RoundTripsFullStateAndConsumesOnce) {
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_rt"));
  const fs::path restore_path = dir.path / "session_restore.json";

  SessionRestoreState state;
  state.sessions = {
      {"/tmp/proj_a.yazeproj", "/tmp/proj_a.yazeproj/rom"},
      {"", "/tmp/rom_b.sfc"},
  };
  state.active_session_index = 1;
  state.active_editor_type = "Overworld";
  state.dungeon_viewport.has_snapshot = true;
  state.dungeon_viewport.rooms = {10, 24};
  state.dungeon_viewport.primary_room = 24;
  state.dungeon_viewport.was_workbench = false;
  state.dungeon_viewport.has_focused_standalone = true;
  state.dungeon_viewport.zoom_scales = {{10, 1.5f}, {24, 2.25f}};
  state.overworld_viewport.has_snapshot = true;
  state.overworld_viewport.current_map = 0x25;
  state.overworld_viewport.current_world = 1;
  state.overworld_viewport.map_pinned = true;
  state.overworld_viewport.scrolling_x = 128.5f;
  state.overworld_viewport.scrolling_y = 64.25f;
  state.overworld_viewport.global_scale = 2.0f;
  state.auto_reload_clean_on_external_change = true;
  state.has_auto_reload_clean_on_external_change = true;
  state.relaunch_project_path = "/tmp/proj_a.yazeproj";
  state.relaunch_room = 24;

  ASSERT_OK(state.Save(restore_path));
  EXPECT_TRUE(SessionRestoreState::Exists(restore_path));

  SessionRestoreState loaded;
  ASSERT_OK_AND_ASSIGN(loaded, SessionRestoreState::Load(restore_path));
  EXPECT_EQ(loaded, state);
  EXPECT_TRUE(SessionRestoreState::Exists(restore_path));

  std::optional<SessionRestoreState> consumed;
  ASSERT_OK_AND_ASSIGN(consumed, SessionRestoreState::Consume(restore_path));
  ASSERT_TRUE(consumed.has_value());
  EXPECT_EQ(*consumed, state);
  EXPECT_FALSE(SessionRestoreState::Exists(restore_path));

  std::optional<SessionRestoreState> second_consume;
  ASSERT_OK_AND_ASSIGN(second_consume,
                       SessionRestoreState::Consume(restore_path));
  EXPECT_FALSE(second_consume.has_value());
}

TEST(SessionRestoreStateTest, RejectsMalformedAndUnsupportedVersions) {
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_err"));
  const fs::path bad_json = dir.path / "bad.json";
  {
    std::ofstream out(bad_json, std::ios::binary | std::ios::trunc);
    out << "{not valid json";
  }
  EXPECT_FALSE(SessionRestoreState::Load(bad_json).ok());
  EXPECT_FALSE(SessionRestoreState::Consume(bad_json).ok());
  EXPECT_FALSE(SessionRestoreState::Exists(bad_json));

  const fs::path bad_ver = dir.path / "bad_ver.json";
  {
    std::ofstream out(bad_ver, std::ios::binary | std::ios::trunc);
    out << R"({"version": 99})";
  }
  EXPECT_EQ(SessionRestoreState::Load(bad_ver).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(SessionRestoreStateTest, ResolvesDefaultPathUnderHomeDotYaze) {
  ScopedDir home(yaze::test::UniqueTempPath("session_restore_home"));
  ScopedEnvVar clear_override("YAZE_SESSION_RESTORE_PATH", std::nullopt);
  ScopedEnvVar scoped_home("HOME", home.path.string());
  // PlatformPaths::GetHomeDirectory reads USERPROFILE on Windows.
  ScopedEnvVar scoped_profile("USERPROFILE", home.path.string());

  EXPECT_EQ(SessionRestoreState::DefaultPath(),
            home.path / ".yaze" / "session_restore.json");
}

TEST(SessionRestoreStateTest, RoundTripsPanelScrollFiltersAndRightDrawerTab) {
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_panels"));
  const fs::path restore_path = dir.path / "session_restore.json";

  SessionRestoreState state;
  state.sessions = {{"", "/tmp/rom_a.sfc"}};
  state.active_editor_type = "Dungeon";
  state.has_auto_reload_clean_on_external_change = true;
  state.panel_scroll_y = {
      {"dungeon.room_list", 248.5f},
      {"sprite.directory", 0.0f},
      {"overworld.tile16", 1024.25f},
  };
  state.panel_filters = {
      {"dungeon.room_list", "Boss"},
      {"sprite.directory", "0x2A"},
      {"message.list", ""},
  };
  state.active_right_drawer_tab = "properties";

  ASSERT_OK(state.Save(restore_path));
  SessionRestoreState loaded;
  ASSERT_OK_AND_ASSIGN(loaded, SessionRestoreState::Load(restore_path));
  EXPECT_EQ(loaded, state);
  EXPECT_FLOAT_EQ(loaded.panel_scroll_y.at("dungeon.room_list"), 248.5f);
  EXPECT_FLOAT_EQ(loaded.panel_scroll_y.at("sprite.directory"), 0.0f);
  EXPECT_FLOAT_EQ(loaded.panel_scroll_y.at("overworld.tile16"), 1024.25f);
  EXPECT_EQ(loaded.panel_filters.at("dungeon.room_list"), "Boss");
  EXPECT_EQ(loaded.panel_filters.at("sprite.directory"), "0x2A");
  EXPECT_EQ(loaded.panel_filters.at("message.list"), "");
  EXPECT_EQ(loaded.active_right_drawer_tab, "properties");

  // Verify operator== distinguishes changes in each new field.
  SessionRestoreState diff_scroll = loaded;
  diff_scroll.panel_scroll_y["dungeon.room_list"] = 12.0f;
  EXPECT_NE(diff_scroll, loaded);

  SessionRestoreState diff_filter = loaded;
  diff_filter.panel_filters["dungeon.room_list"] = "Chest";
  EXPECT_NE(diff_filter, loaded);

  SessionRestoreState diff_drawer = loaded;
  diff_drawer.active_right_drawer_tab = "agent";
  EXPECT_NE(diff_drawer, loaded);
}

TEST(SessionRestoreStateTest, LegacyJsonWithoutPanelStateParsesWithDefaults) {
  const nlohmann::json legacy_doc = {
      {"version", SessionRestoreState::kCurrentVersion},
      {"sessions", nlohmann::json::array({
                       {{"project_path", "/tmp/legacy.yazeproj"},
                        {"rom_path", "/tmp/legacy.sfc"}},
                   })},
      {"active_session_index", 0},
      {"active_editor_type", "Overworld"},
      {"auto_reload_clean_on_external_change", false},
      {"dungeon_viewport", nullptr},
      {"overworld_viewport", nullptr},
  };

  SessionRestoreState loaded;
  ASSERT_OK_AND_ASSIGN(loaded, SessionRestoreState::FromJson(legacy_doc));
  EXPECT_EQ(loaded.version, SessionRestoreState::kCurrentVersion);
  ASSERT_EQ(loaded.sessions.size(), 1u);
  EXPECT_EQ(loaded.active_editor_type, "Overworld");
  EXPECT_TRUE(loaded.panel_scroll_y.empty());
  EXPECT_TRUE(loaded.panel_filters.empty());
  EXPECT_TRUE(loaded.active_right_drawer_tab.empty());
}

TEST(SessionRestoreStateTest,
     SanitizesInvalidScrollOffsetsAndMalformedPanelFields) {
  // Invalid values in C++ state must not serialize into panel_scroll_y.
  SessionRestoreState dirty;
  dirty.panel_scroll_y = {
      {"valid_zero", 0.0f},
      {"valid_pos", 315.5f},
      {"neg", -12.0f},
      {"nan_val", std::numeric_limits<float>::quiet_NaN()},
      {"pos_inf", std::numeric_limits<float>::infinity()},
      {"neg_inf", -std::numeric_limits<float>::infinity()},
      {"", 42.0f},
  };
  dirty.panel_filters = {
      {"valid_panel", "zelda"},
      {"", "ignored"},
  };

  const nlohmann::json serialized = dirty.ToJson();
  SessionRestoreState round_tripped;
  ASSERT_OK_AND_ASSIGN(round_tripped,
                       SessionRestoreState::FromJson(serialized));
  ASSERT_EQ(round_tripped.panel_scroll_y.size(), 2u);
  EXPECT_FLOAT_EQ(round_tripped.panel_scroll_y.at("valid_zero"), 0.0f);
  EXPECT_FLOAT_EQ(round_tripped.panel_scroll_y.at("valid_pos"), 315.5f);
  ASSERT_EQ(round_tripped.panel_filters.size(), 1u);
  EXPECT_EQ(round_tripped.panel_filters.at("valid_panel"), "zelda");

  // Direct JSON with negative, float-overflow, null, string, and empty keys.
  const nlohmann::json raw_doc = nlohmann::json::parse(R"({
    "version": 1,
    "panel_scroll_y": {
      "ok_zero": 0.0,
      "ok_pos": 412.75,
      "negative": -24.5,
      "overflow_pos": 1e308,
      "overflow_neg": -1e308,
      "null_entry": null,
      "string_entry": "not_a_number",
      "": 10.0
    },
    "panel_filters": {
      "ok": "room",
      "bad_int": 123,
      "bad_null": null,
      "": "empty_key"
    },
    "active_right_drawer_tab": "inspector"
  })");
  SessionRestoreState sanitized;
  ASSERT_OK_AND_ASSIGN(sanitized, SessionRestoreState::FromJson(raw_doc));
  ASSERT_EQ(sanitized.panel_scroll_y.size(), 2u);
  EXPECT_FLOAT_EQ(sanitized.panel_scroll_y.at("ok_zero"), 0.0f);
  EXPECT_FLOAT_EQ(sanitized.panel_scroll_y.at("ok_pos"), 412.75f);
  ASSERT_EQ(sanitized.panel_filters.size(), 1u);
  EXPECT_EQ(sanitized.panel_filters.at("ok"), "room");
  EXPECT_EQ(sanitized.active_right_drawer_tab, "inspector");

  // Completely wrong top-level JSON types for the new fields are safely ignored.
  const nlohmann::json wrong_types = nlohmann::json::parse(R"({
    "version": 1,
    "panel_scroll_y": [1, 2, 3],
    "panel_filters": 42,
    "active_right_drawer_tab": 99
  })");
  SessionRestoreState defaults;
  ASSERT_OK_AND_ASSIGN(defaults, SessionRestoreState::FromJson(wrong_types));
  EXPECT_TRUE(defaults.panel_scroll_y.empty());
  EXPECT_TRUE(defaults.panel_filters.empty());
  EXPECT_TRUE(defaults.active_right_drawer_tab.empty());
}

TEST(SessionRestoreIntegrationTest,
     RestoresMultiSessionActiveTabEditorAndLiveSync) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_multi"));
  const fs::path rom_a = WriteMinimalRom(dir.path, "rom_a.sfc", "ROM ALPHA");
  const fs::path rom_b = WriteMinimalRom(dir.path, "rom_b.sfc", "ROM BETA");
  const fs::path restore_path = dir.path / "session_restore.json";

  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);

    ASSERT_OK(manager->OpenRomOrProject(
        rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
    ASSERT_OK(manager->OpenRomOrProject(
        rom_b.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
    ASSERT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 2u);
    manager->SwitchToSession(0);
    ASSERT_EQ(manager->GetCurrentSessionIndex(), 0u);
    manager->SetAutoReloadCleanOnExternalChange(true);
    manager->SwitchToEditor(EditorType::kAssembly, /*force_visible=*/true,
                            /*from_dialog=*/true);

    // Pump frames so deferred SwitchToEditor activates Assembly.
    PumpFrames(*manager);

    const SessionRestoreState captured = manager->CaptureSessionRestoreState();
    ASSERT_EQ(captured.sessions.size(), 2u);
    EXPECT_EQ(captured.active_session_index, 0u);
    EXPECT_EQ(captured.active_editor_type, "Assembly Editor");
    EXPECT_TRUE(captured.auto_reload_clean_on_external_change);
    ASSERT_OK(captured.Save(restore_path));
  }

  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    manager->SetSessionRestorePathForTesting(restore_path);
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());

    EXPECT_FALSE(SessionRestoreState::Exists(restore_path));
    ASSERT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 2u);
    EXPECT_EQ(manager->GetCurrentSessionIndex(), 0u);
    EXPECT_TRUE(manager->auto_reload_clean_on_external_change());
    EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
        manager->GetCurrentRom()->filename(), rom_a.string()));

    PumpFrames(*manager);
    ASSERT_NE(manager->GetCurrentEditor(), nullptr);
    EXPECT_EQ(manager->GetCurrentEditor()->type(), EditorType::kAssembly);
  }
}

TEST(SessionRestoreIntegrationTest,
     CliFlagsOverrideRestoreWithoutConsumingFile) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_cli"));
  const fs::path rom_a = WriteMinimalRom(dir.path, "rom_a.sfc", "ROM ALPHA");
  const fs::path rom_b = WriteMinimalRom(dir.path, "rom_b.sfc", "ROM BETA");
  const fs::path restore_path = dir.path / "session_restore.json";

  SessionRestoreState state;
  state.sessions = {{"", rom_a.string()}, {"", rom_b.string()}};
  state.active_session_index = 1;
  state.active_editor_type = "Assembly";
  state.auto_reload_clean_on_external_change = true;
  state.has_auto_reload_clean_on_external_change = true;
  ASSERT_OK(state.Save(restore_path));

  auto renderer = std::make_unique<SessionRestoreTestRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->SetSessionRestorePathForTesting(restore_path);
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  AppConfig cli_config;
  cli_config.rom_file = rom_a.string();
  cli_config.startup_editor = "Graphics";
  manager->SetStartupLoadHints(cli_config);

  const auto settings_path =
      yaze::test::UniqueTempPath("yaze_cli_override_settings", ".json");
  manager->user_settings().SetSettingsFilePathForTesting(
      settings_path.string());
  manager->Initialize(renderer.get(), rom_a.string());
  manager->ProcessStartupActions(cli_config);

  EXPECT_TRUE(SessionRestoreState::Exists(restore_path));
  EXPECT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 1u);
  EXPECT_FALSE(manager->auto_reload_clean_on_external_change());
}

TEST(SessionRestoreIntegrationTest, LiveSyncStatusBarStatesAndToggle) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_livesync"));
  const fs::path rom_a = WriteMinimalRom(dir.path, "rom_a.sfc", "ROM ALPHA");

  auto renderer = std::make_unique<SessionRestoreTestRenderer>();
  auto manager = std::make_unique<EditorManager>();
  yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_a.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));

  manager->user_settings().prefs().show_status_bar = true;
  manager->status_bar()->SetEnabled(true);
  manager->ui_coordinator()->SetWelcomeScreenBehavior(StartupVisibility::kHide);
  manager->SwitchToEditor(EditorType::kAssembly, /*force_visible=*/true,
                          /*from_dialog=*/true);

  EXPECT_FALSE(manager->auto_reload_clean_on_external_change());
  EXPECT_EQ(manager->BuildLiveSyncStatusSegment(),
            (std::pair<std::string, std::string>{"Auto-Reload", "Off"}));
  std::string status_log;
  PumpFrames(*manager, 2, &status_log);
  EXPECT_NE(status_log.find("Auto-Reload: Off"), std::string::npos);

  manager->SetAutoReloadCleanOnExternalChange(true);
  EXPECT_EQ(manager->BuildLiveSyncStatusSegment(),
            (std::pair<std::string, std::string>{"Live Sync", "Watching"}));
  status_log.clear();
  PumpFrames(*manager, 1, &status_log);
  EXPECT_NE(status_log.find("Live Sync: Watching"), std::string::npos);

  ASSERT_OK(manager->GetCurrentRom()->WriteByte(0x1234, 0x5A));
  EXPECT_EQ(
      manager->BuildLiveSyncStatusSegment(),
      (std::pair<std::string, std::string>{"Live Sync", "Paused (Unsaved)"}));
  status_log.clear();
  PumpFrames(*manager, 1, &status_log);
  EXPECT_NE(status_log.find("Live Sync: Paused (Unsaved)"), std::string::npos);
}

TEST(SessionRestoreIntegrationTest,
     RelaunchFlagsRestoreWithoutOverrideAndApplyViewports) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_relaunch"));
  const fs::path rom_a = WriteMinimalRom(dir.path, "rom_a.sfc", "ROM ALPHA");
  const fs::path rom_b = WriteMinimalRom(dir.path, "rom_b.sfc", "ROM BETA");
  const fs::path restore_path = dir.path / "session_restore.json";

  SessionRestoreState state;
  state.sessions = {{"", rom_a.string()}, {"", rom_b.string()}};
  state.active_session_index = 1;
  state.active_editor_type = "Assembly Editor";
  state.auto_reload_clean_on_external_change = true;
  state.has_auto_reload_clean_on_external_change = true;
  state.relaunch_project_path = rom_b.string();
  state.relaunch_room = 24;
  state.overworld_viewport.has_snapshot = true;
  state.overworld_viewport.current_map = 0x25;
  state.overworld_viewport.current_world = 1;
  state.overworld_viewport.map_pinned = true;
  state.overworld_viewport.scrolling_x = 128.5f;
  state.overworld_viewport.scrolling_y = 64.25f;
  state.overworld_viewport.global_scale = 2.0f;
  state.dungeon_viewport.has_snapshot = true;
  state.dungeon_viewport.rooms = {24};
  state.dungeon_viewport.primary_room = 24;
  state.dungeon_viewport.was_workbench = true;
  state.dungeon_viewport.zoom_scales = {{24, 1.75f}};
  ASSERT_OK(state.Save(restore_path));

  auto renderer = std::make_unique<SessionRestoreTestRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->SetSessionRestorePathForTesting(restore_path);
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  // Matching launcher relaunch flags (--rom_file + --editor=Dungeon + --room)
  // must NOT block session restore of multi-tab sessions or active editor.
  AppConfig relaunch_config;
  relaunch_config.rom_file = rom_b.string();
  relaunch_config.startup_editor = "Dungeon";
  relaunch_config.jump_to_room = 24;
  manager->SetStartupLoadHints(relaunch_config);

  const auto settings_path =
      yaze::test::UniqueTempPath("yaze_relaunch_settings", ".json");
  manager->user_settings().SetSettingsFilePathForTesting(
      settings_path.string());
  manager->Initialize(renderer.get(), rom_b.string());
  manager->ProcessStartupActions(relaunch_config);

  EXPECT_FALSE(SessionRestoreState::Exists(restore_path));
  ASSERT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 2u);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), rom_b.string()));
  EXPECT_TRUE(manager->auto_reload_clean_on_external_change());

  PumpFrames(*manager);
  ASSERT_NE(manager->GetCurrentEditor(), nullptr);
  EXPECT_EQ(manager->GetCurrentEditor()->type(), EditorType::kAssembly);
}

TEST(SessionRestoreIntegrationTest,
     MatchingShortCliEditorNameDoesNotOverrideRestore) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_short_cli"));
  const fs::path rom_a = WriteMinimalRom(dir.path, "rom_a.sfc", "ROM ALPHA");
  const fs::path rom_b = WriteMinimalRom(dir.path, "rom_b.sfc", "ROM BETA");
  const fs::path restore_path = dir.path / "session_restore.json";

  SessionRestoreState state;
  state.sessions = {{"", rom_a.string()}, {"", rom_b.string()}};
  state.active_session_index = 1;
  state.active_editor_type = "Assembly Editor";
  state.auto_reload_clean_on_external_change = true;
  state.has_auto_reload_clean_on_external_change = true;
  ASSERT_OK(state.Save(restore_path));

  auto renderer = std::make_unique<SessionRestoreTestRenderer>();
  auto manager = std::make_unique<EditorManager>();
  manager->SetSessionRestorePathForTesting(restore_path);
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);

  // Short/category name "--editor=Assembly" must match saved "Assembly Editor".
  AppConfig cli_config;
  cli_config.rom_file = rom_a.string();
  cli_config.startup_editor = "Assembly";
  manager->SetStartupLoadHints(cli_config);

  const auto settings_path =
      yaze::test::UniqueTempPath("yaze_short_cli_settings", ".json");
  manager->user_settings().SetSettingsFilePathForTesting(
      settings_path.string());
  manager->Initialize(renderer.get(), rom_a.string());
  manager->ProcessStartupActions(cli_config);

  EXPECT_FALSE(SessionRestoreState::Exists(restore_path));
  ASSERT_EQ(manager->session_coordinator()->GetTotalSessionCount(), 2u);
  ASSERT_NE(manager->GetCurrentRom(), nullptr);
  EXPECT_TRUE(SessionCoordinator::PathsReferToSameBackingFile(
      manager->GetCurrentRom()->filename(), rom_b.string()));
  EXPECT_TRUE(manager->auto_reload_clean_on_external_change());

  PumpFrames(*manager);
  ASSERT_NE(manager->GetCurrentEditor(), nullptr);
  EXPECT_EQ(manager->GetCurrentEditor()->type(), EditorType::kAssembly);
}

fs::path WriteFullTestRom(const fs::path& dir, const std::string& filename,
                          const std::string& title) {
  auto ow_bytes = yaze::test::BuildOverworldAllocationTestRom(/*zs_v3=*/true);
  auto gfx_rom = yaze::test::BuildGfxSheetTestRom();
  std::copy(gfx_rom.bytes.begin() + 0x4F80, gfx_rom.bytes.begin() + 0x5220,
            ow_bytes.begin() + 0x4F80);
  std::copy(gfx_rom.bytes.begin() + 0x80000, gfx_rom.bytes.begin() + 0xE0000,
            ow_bytes.begin() + 0x80000);
  ow_bytes[0x7FD9] = 0x01;
  for (size_t i = 0; i < title.size() && (0x7FC0 + i) < ow_bytes.size(); ++i) {
    ow_bytes[0x7FC0 + i] = static_cast<uint8_t>(title[i]);
  }
  const fs::path rom_path = dir / filename;
  std::ofstream out(rom_path, std::ios::binary | std::ios::trunc);
  EXPECT_TRUE(out.is_open());
  out.write(reinterpret_cast<const char*>(ow_bytes.data()),
            static_cast<std::streamsize>(ow_bytes.size()));
  EXPECT_TRUE(out.good());
  return rom_path;
}

TEST(ViewPreferencesTest, RoundTripsFullAndPartialPreferences) {
  ScopedDir dir(yaze::test::UniqueTempPath("view_prefs_rt"));
  const fs::path prefs_path = dir.path / "view_prefs.json";

  ViewPreferences prefs;
  prefs.overworld_zoom = 2.25f;
  prefs.dungeon_zoom = 1.75f;
  prefs.pixel_editor_zoom = 8.0f;
  prefs.scratch_list_width = 310.0f;

  ASSERT_OK(prefs.Save(prefs_path));
  EXPECT_TRUE(ViewPreferences::Exists(prefs_path));

  ViewPreferences loaded;
  ASSERT_OK_AND_ASSIGN(loaded, ViewPreferences::Load(prefs_path));
  EXPECT_EQ(loaded, prefs);

  ViewPreferences partial;
  partial.overworld_zoom = 1.5f;
  const fs::path partial_path = dir.path / "partial_prefs.json";
  ASSERT_OK(partial.Save(partial_path));
  ViewPreferences loaded_partial;
  ASSERT_OK_AND_ASSIGN(loaded_partial, ViewPreferences::Load(partial_path));
  EXPECT_EQ(loaded_partial, partial);
  EXPECT_TRUE(loaded_partial.overworld_zoom.has_value());
  EXPECT_FALSE(loaded_partial.dungeon_zoom.has_value());
  EXPECT_FALSE(loaded_partial.pixel_editor_zoom.has_value());
  EXPECT_FALSE(loaded_partial.scratch_list_width.has_value());
}

TEST(ViewPreferencesTest, ClampsOutOfRangeAndRejectsCorruptJson) {
  ScopedDir dir(yaze::test::UniqueTempPath("view_prefs_clamp"));

  // Out-of-range numeric fields must clamp to safe UI bounds.
  const fs::path out_of_range_path = dir.path / "out_of_range.json";
  {
    std::ofstream out(out_of_range_path, std::ios::binary | std::ios::trunc);
    out << R"({
      "version": 1,
      "overworld_zoom": 999.0,
      "dungeon_zoom": -4.0,
      "pixel_editor_zoom": 0.0,
      "scratch_list_width": 5000.0
    })";
  }
  ViewPreferences clamped;
  ASSERT_OK_AND_ASSIGN(clamped, ViewPreferences::Load(out_of_range_path));
  ASSERT_TRUE(clamped.overworld_zoom.has_value());
  ASSERT_TRUE(clamped.dungeon_zoom.has_value());
  ASSERT_TRUE(clamped.pixel_editor_zoom.has_value());
  ASSERT_TRUE(clamped.scratch_list_width.has_value());
  EXPECT_FLOAT_EQ(*clamped.overworld_zoom, ViewPreferences::kMaxOverworldZoom);
  EXPECT_FLOAT_EQ(*clamped.dungeon_zoom, ViewPreferences::kMinDungeonZoom);
  EXPECT_FLOAT_EQ(*clamped.pixel_editor_zoom,
                  ViewPreferences::kMinPixelEditorZoom);
  EXPECT_FLOAT_EQ(*clamped.scratch_list_width,
                  ViewPreferences::kMaxScratchListWidth);

  // Lower bound on overworld & upper bound on dungeon/pixel & lower on scratch.
  const fs::path reverse_bounds_path = dir.path / "reverse_bounds.json";
  {
    std::ofstream out(reverse_bounds_path, std::ios::binary | std::ios::trunc);
    out << R"({
      "version": 1,
      "overworld_zoom": -1e308,
      "dungeon_zoom": 1e308,
      "pixel_editor_zoom": 42.0,
      "scratch_list_width": 12.0
    })";
  }
  ViewPreferences reverse_clamped;
  ASSERT_OK_AND_ASSIGN(reverse_clamped,
                       ViewPreferences::Load(reverse_bounds_path));
  EXPECT_FLOAT_EQ(*reverse_clamped.overworld_zoom,
                  ViewPreferences::kMinOverworldZoom);
  EXPECT_FLOAT_EQ(*reverse_clamped.dungeon_zoom,
                  ViewPreferences::kMaxDungeonZoom);
  EXPECT_FLOAT_EQ(*reverse_clamped.pixel_editor_zoom,
                  ViewPreferences::kMaxPixelEditorZoom);
  EXPECT_FLOAT_EQ(*reverse_clamped.scratch_list_width,
                  ViewPreferences::kMinScratchListWidth);

  // Non-numeric field types are safely ignored while valid fields survive.
  const fs::path mixed_types_path = dir.path / "mixed_types.json";
  {
    std::ofstream out(mixed_types_path, std::ios::binary | std::ios::trunc);
    out << R"({
      "version": 1,
      "overworld_zoom": "invalid",
      "dungeon_zoom": null,
      "pixel_editor_zoom": 6.0,
      "scratch_list_width": []
    })";
  }
  ViewPreferences mixed;
  ASSERT_OK_AND_ASSIGN(mixed, ViewPreferences::Load(mixed_types_path));
  EXPECT_FALSE(mixed.overworld_zoom.has_value());
  EXPECT_FALSE(mixed.dungeon_zoom.has_value());
  ASSERT_TRUE(mixed.pixel_editor_zoom.has_value());
  EXPECT_FLOAT_EQ(*mixed.pixel_editor_zoom, 6.0f);
  EXPECT_FALSE(mixed.scratch_list_width.has_value());

  // Malformed JSON and unsupported versions fail cleanly.
  const fs::path bad_json = dir.path / "bad.json";
  {
    std::ofstream out(bad_json, std::ios::binary | std::ios::trunc);
    out << "{not valid json";
  }
  EXPECT_FALSE(ViewPreferences::Load(bad_json).ok());

  const fs::path bad_ver = dir.path / "bad_ver.json";
  {
    std::ofstream out(bad_ver, std::ios::binary | std::ios::trunc);
    out << R"({"version": 99})";
  }
  EXPECT_EQ(ViewPreferences::Load(bad_ver).status().code(),
            absl::StatusCode::kInvalidArgument);

  // Direct C++ clamping handles NaN and +/-Infinity cleanly.
  const float nan_val = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -std::numeric_limits<float>::infinity();
  EXPECT_FLOAT_EQ(ViewPreferences::ClampOverworldZoom(nan_val),
                  ViewPreferences::kDefaultOverworldZoom);
  EXPECT_FLOAT_EQ(ViewPreferences::ClampDungeonZoom(nan_val),
                  ViewPreferences::kDefaultDungeonZoom);
  EXPECT_FLOAT_EQ(ViewPreferences::ClampPixelEditorZoom(nan_val),
                  ViewPreferences::kDefaultPixelEditorZoom);
  EXPECT_FLOAT_EQ(ViewPreferences::ClampScratchListWidth(nan_val),
                  ViewPreferences::kDefaultScratchListWidth);
  EXPECT_FLOAT_EQ(ViewPreferences::ClampOverworldZoom(pos_inf),
                  ViewPreferences::kMaxOverworldZoom);
  EXPECT_FLOAT_EQ(ViewPreferences::ClampOverworldZoom(neg_inf),
                  ViewPreferences::kMinOverworldZoom);
}

TEST(ViewPreferencesTest, ResolvesDefaultPathUnderAppDataOrHomeDotYaze) {
  ScopedDir home(yaze::test::UniqueTempPath("view_prefs_home"));
  ScopedEnvVar clear_override("YAZE_VIEW_PREFS_PATH", std::nullopt);
  ScopedEnvVar clear_app_data("YAZE_APP_DATA_DIR", std::nullopt);
  ScopedEnvVar scoped_home("HOME", home.path.string());
  // PlatformPaths::GetHomeDirectory reads USERPROFILE on Windows.
  ScopedEnvVar scoped_profile("USERPROFILE", home.path.string());

  EXPECT_EQ(ViewPreferences::DefaultPath(),
            home.path / ".yaze" / "view_prefs.json");

  const fs::path isolated_app_data = home.path / "workspace_yaze";
  {
    ScopedEnvVar scoped_app_data("YAZE_APP_DATA_DIR",
                                 isolated_app_data.string());
    EXPECT_EQ(ViewPreferences::DefaultPath(),
              isolated_app_data / "view_prefs.json");

    const fs::path explicit_override = home.path / "custom_prefs.json";
    ScopedEnvVar set_override("YAZE_VIEW_PREFS_PATH",
                              explicit_override.string());
    EXPECT_EQ(ViewPreferences::DefaultPath(), explicit_override);
  }
}

TEST(ViewPreferencesIntegrationTest,
     DefaultDisabledKeepsOverworldAt100AndDungeonAutoFit) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("view_prefs_default_off"));
  const fs::path rom_path =
      WriteFullTestRom(dir.path, "test_full.sfc", "DEFAULT ZOOM ROM");
  const fs::path prefs_path = dir.path / "view_prefs.json";
  ScopedEnvVar scoped_prefs("YAZE_VIEW_PREFS_PATH", prefs_path.string());

  {
    ViewPreferences pre;
    pre.overworld_zoom = 1.75f;
    pre.dungeon_zoom = 1.625f;
    pre.pixel_editor_zoom = 12.0f;
    ASSERT_OK(pre.Save(prefs_path));
  }

  auto renderer = std::make_unique<SessionRestoreTestRenderer>();
  auto manager = std::make_unique<EditorManager>();
  yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
  ASSERT_FALSE(manager->user_settings().prefs().remember_canvas_zoom);
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_OK(manager->OpenRomOrProject(
      rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));

  auto* editors = manager->GetCurrentEditorSet();
  ASSERT_NE(editors, nullptr);
  auto* overworld =
      editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
  auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
  ASSERT_NE(overworld, nullptr);
  ASSERT_NE(dungeon, nullptr);

  // Overworld must start at 100% (1:1) and Dungeon must stay in Auto-Fit
  // instead of inheriting 175% / 162.5% from ~/.yaze/view_prefs.json.
  EXPECT_FLOAT_EQ(overworld->ow_map_canvas().global_scale(), 1.0f);
  auto* dungeon_viewer = dungeon->GetViewerForRoom(dungeon->current_room_id());
  ASSERT_NE(dungeon_viewer, nullptr);
  EXPECT_FLOAT_EQ(dungeon_viewer->canvas().global_scale(), 1.0f);
  EXPECT_TRUE(dungeon_viewer->is_room_viewport_auto_fit());

  ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* graphics = editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
  ASSERT_NE(graphics, nullptr);
  EXPECT_FLOAT_EQ(graphics->PixelEditorZoom(), 2.0f);
  graphics->SetPixelEditorZoom(5.0f);
  EXPECT_FLOAT_EQ(graphics->PixelEditorZoom(), 5.0f);

  // Zooming Overworld while remember_canvas_zoom is off must not overwrite the
  // persisted file with a new zoom.
  overworld->ow_map_canvas().set_global_scale(2.5f);
  manager->Quit();

  ViewPreferences after;
  ASSERT_OK_AND_ASSIGN(after, ViewPreferences::Load(prefs_path));
  EXPECT_EQ(after.overworld_zoom, 1.75f);
  EXPECT_EQ(after.dungeon_zoom, 1.625f);
  EXPECT_EQ(after.pixel_editor_zoom, 12.0f);
}

TEST(ViewPreferencesIntegrationTest,
     PersistsAndRestoresZoomAcrossNormalRestart) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("view_prefs_restart"));
  const fs::path rom_path =
      WriteFullTestRom(dir.path, "test_full.sfc", "VIEW PREFS ROM");
  const fs::path prefs_path = dir.path / "view_prefs.json";
  ScopedEnvVar scoped_prefs("YAZE_VIEW_PREFS_PATH", prefs_path.string());

  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->user_settings().prefs().remember_canvas_zoom = true;
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(
        rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));

    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));

    auto* editors = manager->GetCurrentEditorSet();
    ASSERT_NE(editors, nullptr);
    auto* overworld =
        editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
    auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
    auto* graphics =
        editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
    ASSERT_NE(overworld, nullptr);
    ASSERT_NE(dungeon, nullptr);
    ASSERT_NE(graphics, nullptr);

    overworld->ow_map_canvas().set_global_scale(2.25f);
    auto* dungeon_viewer =
        dungeon->GetViewerForRoom(dungeon->current_room_id());
    ASSERT_NE(dungeon_viewer, nullptr);
    dungeon_viewer->canvas().set_global_scale(1.75f);
    graphics->SetPixelEditorZoom(8.0f);
    graphics->SetScratchListWidth(310.0f);

    manager->Quit();
    EXPECT_TRUE(manager->quit());
  }

  ASSERT_TRUE(ViewPreferences::Exists(prefs_path));
  ViewPreferences saved_prefs;
  ASSERT_OK_AND_ASSIGN(saved_prefs, ViewPreferences::Load(prefs_path));
  EXPECT_EQ(saved_prefs.overworld_zoom, 2.25f);
  EXPECT_EQ(saved_prefs.dungeon_zoom, 1.75f);
  EXPECT_EQ(saved_prefs.pixel_editor_zoom, 8.0f);
  EXPECT_EQ(saved_prefs.scratch_list_width, 310.0f);

  // Normal restart (no session_restore.json) restores all 4 view preferences
  // when remember_canvas_zoom is enabled.
  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->user_settings().prefs().remember_canvas_zoom = true;
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(
        rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));

    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));

    auto* editors = manager->GetCurrentEditorSet();
    ASSERT_NE(editors, nullptr);
    auto* overworld =
        editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
    auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
    auto* graphics =
        editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
    ASSERT_NE(overworld, nullptr);
    ASSERT_NE(dungeon, nullptr);
    ASSERT_NE(graphics, nullptr);

    EXPECT_FLOAT_EQ(overworld->ow_map_canvas().global_scale(), 2.25f);
    auto* dungeon_viewer =
        dungeon->GetViewerForRoom(dungeon->current_room_id());
    ASSERT_NE(dungeon_viewer, nullptr);
    EXPECT_FLOAT_EQ(dungeon_viewer->canvas().global_scale(), 1.75f);
    EXPECT_FLOAT_EQ(graphics->PixelEditorZoom(), 8.0f);
    EXPECT_FLOAT_EQ(graphics->ScratchListWidth(), 310.0f);
  }
}

TEST(ViewPreferencesIntegrationTest,
     ClampsCorruptViewPrefsAndRespectsOneShotSessionRestore) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("view_prefs_corrupt_relaunch"));
  const fs::path rom_path =
      WriteFullTestRom(dir.path, "test_full.sfc", "CORRUPT PREFS ROM");
  const fs::path prefs_path = dir.path / "view_prefs.json";
  const fs::path restore_path = dir.path / "session_restore.json";
  ScopedEnvVar scoped_prefs("YAZE_VIEW_PREFS_PATH", prefs_path.string());

  {
    std::ofstream out(prefs_path, std::ios::binary | std::ios::trunc);
    out << R"({
      "version": 1,
      "overworld_zoom": 999.0,
      "dungeon_zoom": -2.0,
      "pixel_editor_zoom": 99.0,
      "scratch_list_width": 10.0
    })";
  }

  // Verify corrupt persistent view_prefs.json clamps on startup without
  // breaking editor zoom/splitter ranges.
  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->user_settings().prefs().remember_canvas_zoom = true;
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(
        rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));

    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));

    auto* editors = manager->GetCurrentEditorSet();
    auto* overworld =
        editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
    auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
    auto* graphics =
        editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
    ASSERT_NE(overworld, nullptr);
    ASSERT_NE(dungeon, nullptr);
    ASSERT_NE(graphics, nullptr);

    EXPECT_FLOAT_EQ(overworld->ow_map_canvas().global_scale(),
                    ViewPreferences::kMaxOverworldZoom);
    auto* dungeon_viewer =
        dungeon->GetViewerForRoom(dungeon->current_room_id());
    ASSERT_NE(dungeon_viewer, nullptr);
    EXPECT_FLOAT_EQ(dungeon_viewer->canvas().global_scale(),
                    ViewPreferences::kMinDungeonZoom);
    EXPECT_FLOAT_EQ(graphics->PixelEditorZoom(),
                    ViewPreferences::kMaxPixelEditorZoom);
    EXPECT_FLOAT_EQ(graphics->ScratchListWidth(),
                    ViewPreferences::kMinScratchListWidth);
  }

  // Verify one-shot session_restore.json viewport scale still takes precedence
  // over view_prefs.json on Dev relaunch.
  SessionRestoreState state;
  state.sessions = {{"", rom_path.string()}};
  state.active_session_index = 0;
  state.active_editor_type = "Overworld Editor";
  state.overworld_viewport.has_snapshot = true;
  state.overworld_viewport.global_scale = 2.0f;
  ASSERT_OK(state.Save(restore_path));

  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    manager->SetSessionRestorePathForTesting(restore_path);
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());

    EXPECT_FALSE(SessionRestoreState::Exists(restore_path));
    auto* editors = manager->GetCurrentEditorSet();
    ASSERT_NE(editors, nullptr);
    auto* overworld =
        editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
    ASSERT_NE(overworld, nullptr);
    EXPECT_FLOAT_EQ(overworld->ow_map_canvas().global_scale(), 2.0f);
  }
}

TEST(ViewPreferencesIntegrationTest,
     DebouncedSavePersistsOnFrameUpdateAndKeepsRestoredDungeonZoom) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("view_prefs_debounce"));
  const fs::path rom_path =
      WriteFullTestRom(dir.path, "test_full.sfc", "DEBOUNCE PREFS ROM");
  const fs::path prefs_path = dir.path / "view_prefs.json";
  ScopedEnvVar scoped_prefs("YAZE_VIEW_PREFS_PATH", prefs_path.string());

  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->user_settings().prefs().remember_canvas_zoom = true;
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(
        rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
    manager->SwitchToEditor(EditorType::kOverworld, /*force_visible=*/true,
                            /*from_dialog=*/true);

    PumpFrames(*manager, 2);

    auto* editors = manager->GetCurrentEditorSet();
    ASSERT_NE(editors, nullptr);
    auto* overworld =
        editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
    auto* dungeon = editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
    auto* graphics =
        editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
    ASSERT_NE(overworld, nullptr);
    ASSERT_NE(dungeon, nullptr);
    ASSERT_NE(graphics, nullptr);

    overworld->ow_map_canvas().set_global_scale(2.75f);
    auto* dungeon_viewer =
        dungeon->GetViewerForRoom(dungeon->current_room_id());
    ASSERT_NE(dungeon_viewer, nullptr);
    dungeon_viewer->canvas().set_global_scale(1.5f);
    graphics->SetPixelEditorZoom(12.0f);
    graphics->SetScratchListWidth(360.0f);

    // Trigger dirty tracking, wait past debounce window, then pump another frame.
    PumpFrames(*manager, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    PumpFrames(*manager, 1);

    // Check the frame-driven save while the first manager is still running.
    ASSERT_TRUE(ViewPreferences::Exists(prefs_path));
    ViewPreferences saved_prefs;
    ASSERT_OK_AND_ASSIGN(saved_prefs, ViewPreferences::Load(prefs_path));
    EXPECT_EQ(saved_prefs.overworld_zoom, 2.75f);
    EXPECT_EQ(saved_prefs.dungeon_zoom, 1.5f);
    EXPECT_EQ(saved_prefs.pixel_editor_zoom, 12.0f);
    EXPECT_EQ(saved_prefs.scratch_list_width, 360.0f);
  }
  ASSERT_FALSE(gfx::Arena::Get().HasPendingTextures());

  // Restart and pump several Dungeon frames to confirm auto-fit does not
  // overwrite the restored non-default Dungeon room zoom.
  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->user_settings().prefs().remember_canvas_zoom = true;
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(
        rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kDungeon));
    manager->SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true,
                            /*from_dialog=*/true);

    PumpFrames(*manager, 3);

    auto* dungeon =
        manager->GetCurrentEditorSet()->GetEditorAs<DungeonEditorV2>(
            EditorType::kDungeon);
    ASSERT_NE(dungeon, nullptr);
    auto* dungeon_viewer =
        dungeon->GetViewerForRoom(dungeon->current_room_id());
    ASSERT_NE(dungeon_viewer, nullptr);
    EXPECT_FLOAT_EQ(dungeon_viewer->canvas().global_scale(), 1.5f);
  }
}

TEST(SessionRestoreIntegrationTest,
     RestoresRightDrawerTabPanelScrollAndFilters) {
  FeatureFlagsGuard flags_guard;
  ScopedImGuiContext imgui;
  ScopedDir dir(yaze::test::UniqueTempPath("session_restore_continuity"));
  const fs::path rom_path =
      WriteFullTestRom(dir.path, "test_full.sfc", "CONTINUITY ROM");
  const fs::path restore_path = dir.path / "session_restore.json";

  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    ASSERT_OK(manager->OpenRomOrProject(
        rom_path.string(), EditorManager::LoadOptionsPrompt::kNoPrompt));
    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
    manager->SwitchToEditor(EditorType::kOverworld, /*force_visible=*/true,
                            /*from_dialog=*/true);

    auto* overworld =
        manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
            EditorType::kOverworld);
    ASSERT_NE(overworld, nullptr);
    overworld->SetTile16UsageFilter(Tile16UsageFilter::kUnused);
    ASSERT_NE(manager->right_drawer_manager(), nullptr);
    manager->right_drawer_manager()->OpenDrawer(
        RightDrawerManager::DrawerType::kSettings);

    PumpFrames(*manager, 2);

    SessionRestoreState captured = manager->CaptureSessionRestoreState();
    EXPECT_EQ(captured.active_right_drawer_tab, "settings");
    ASSERT_TRUE(captured.panel_filters.contains("overworld.tile16_usage"));
    EXPECT_EQ(captured.panel_filters.at("overworld.tile16_usage"), "unused");

    // Seed an additional panel scroll offset and custom filter to verify
    // deferred scroll restoration and unconsumed filter preservation.
    captured.panel_scroll_y["custom.scroll_panel"] = 128.0f;
    captured.panel_filters["custom.panel"] = "boss_key";
    ASSERT_OK(captured.Save(restore_path));
  }

  {
    auto renderer = std::make_unique<SessionRestoreTestRenderer>();
    auto manager = std::make_unique<EditorManager>();
    manager->SetSessionRestorePathForTesting(restore_path);
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());

    EXPECT_FALSE(SessionRestoreState::Exists(restore_path));
    ASSERT_NE(manager->right_drawer_manager(), nullptr);
    EXPECT_EQ(manager->right_drawer_manager()->GetActiveDrawer(),
              RightDrawerManager::DrawerType::kSettings);

    ASSERT_OK(manager->EnsureEditorAssetsLoaded(EditorType::kOverworld));
    auto* overworld =
        manager->GetCurrentEditorSet()->GetEditorAs<OverworldEditor>(
            EditorType::kOverworld);
    ASSERT_NE(overworld, nullptr);

    // Pump three frames with the target panel window visible: Frame 0 creates
    // the window, Frame 1 computes ScrollMax.y and applies the deferred
    // ScrollTarget.y, and Frame 2 commits it into window->Scroll.y.
    for (int frame = 0; frame < 3; ++frame) {
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(40.0f, 40.0f), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(240.0f, 200.0f), ImGuiCond_Always);
      if (ImGui::Begin("custom.scroll_panel", nullptr,
                       ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::Dummy(ImVec2(180.0f, 1000.0f));
      }
      ImGui::End();
      manager->Update().IgnoreError();
      ImGui::Render();
    }

    EXPECT_EQ(overworld->tile16_usage_filter(), Tile16UsageFilter::kUnused);
    ImGuiWindow* scroll_win = ImGui::FindWindowByName("custom.scroll_panel");
    ASSERT_NE(scroll_win, nullptr);
    EXPECT_FLOAT_EQ(scroll_win->Scroll.y, 128.0f);

    // Unconsumed panel filters for panels not yet wired must survive recapture.
    const SessionRestoreState recaptured =
        manager->CaptureSessionRestoreState();
    EXPECT_EQ(recaptured.active_right_drawer_tab, "settings");
    ASSERT_TRUE(recaptured.panel_filters.contains("overworld.tile16_usage"));
    EXPECT_EQ(recaptured.panel_filters.at("overworld.tile16_usage"), "unused");
    ASSERT_TRUE(recaptured.panel_filters.contains("custom.panel"));
    EXPECT_EQ(recaptured.panel_filters.at("custom.panel"), "boss_key");
  }
}

}  // namespace
}  // namespace yaze::editor
