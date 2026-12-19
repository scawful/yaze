#include <gtest/gtest.h>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_content.h"
#include "app/editor/editor_manager.h"
#include "app/editor/shell/feedback/ui_friction_reporter.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/shortcut_configurator.h"
#include "app/editor/system/shortcut_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/backend/null_renderer.h"
#include "core/features.h"
#include "editor_test_support.h"
#include "imgui/imgui.h"

namespace yaze::editor {

class DungeonEditorV2ShortcutTestPeer {
 public:
  static void MarkLoadedWithoutRooms(DungeonEditorV2& editor) {
    editor.is_loaded_ = true;
    editor.current_room_id_ = -1;
  }

  static bool HasQueuedWorkflowChange(const DungeonEditorV2& editor) {
    return editor.pending_workflow_mode_.pending;
  }

  static bool HasQueuedDelete(const DungeonEditorV2& editor) {
    return editor.room_canvas_delete_shortcut_frame_.has_value();
  }

  static std::optional<int> QueuedDeleteFrame(const DungeonEditorV2& editor) {
    return editor.room_canvas_delete_shortcut_frame_;
  }

  static bool ConsumeQueuedDelete(DungeonEditorV2& editor,
                                  DungeonCanvasViewer& viewer) {
    return editor.ConsumeRoomCanvasDeleteShortcut(viewer);
  }

  static void ExpireStaleDelete(DungeonEditorV2& editor) {
    editor.ExpireStaleRoomCanvasDeleteShortcut();
  }

  static void SetRoomNavigationState(DungeonEditorV2& editor, int current_room,
                                     std::deque<int> recent_rooms) {
    editor.current_room_id_ = current_room;
    editor.recent_rooms_ = std::move(recent_rooms);
  }
};

namespace {

struct DungeonWorkbenchFlagGuard {
  bool previous = core::FeatureFlags::get().dungeon.kUseWorkbench;
  ~DungeonWorkbenchFlagGuard() {
    core::FeatureFlags::get().dungeon.kUseWorkbench = previous;
  }
};

class ShortcutConfiguratorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    imgui_context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_context_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1400.0f, 1000.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    renderer_ = std::make_unique<gfx::NullRenderer>();
    editor_manager_ = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*editor_manager_,
                                                 renderer_.get());

    auto* window_manager = editor_manager_->GetWindowManager();
    window_manager->RegisterSession(0);
    window_manager->SetActiveSession(0);

    test_window_visible_ = false;
    WindowDescriptor descriptor;
    descriptor.card_id = "test.demo";
    descriptor.display_name = "Demo";
    descriptor.icon = "ICON_DEMO";
    descriptor.category = "Dungeon";
    descriptor.shortcut_hint = "Ctrl+Alt+M";
    descriptor.visibility_flag = &test_window_visible_;
    descriptor.priority = 1;
    window_manager->RegisterWindow(0, descriptor);
  }

  void TearDown() override {
    editor_manager_.reset();
    renderer_.reset();
    if (imgui_context_) {
      ImGui::DestroyContext(imgui_context_);
      imgui_context_ = nullptr;
    }
  }

  ShortcutManager ConfigureShortcuts() {
    ShortcutManager shortcuts;
    ShortcutDependencies deps;
    deps.editor_manager = editor_manager_.get();
    deps.window_manager = editor_manager_->GetWindowManager();
    ConfigureEditorShortcuts(deps, &shortcuts);
    return shortcuts;
  }

  void RegisterSecondSessionDemoWindow() {
    auto* window_manager = editor_manager_->GetWindowManager();
    window_manager->RegisterSession(1);

    WindowDescriptor descriptor;
    descriptor.card_id = "test.demo";
    descriptor.display_name = "Demo";
    descriptor.icon = "ICON_DEMO";
    descriptor.category = "Dungeon";
    descriptor.shortcut_hint = "Ctrl+Alt+M";
    descriptor.visibility_flag = &second_window_visible_;
    descriptor.priority = 1;
    window_manager->RegisterWindow(1, descriptor);
  }

  std::unique_ptr<gfx::NullRenderer> renderer_;
  std::unique_ptr<EditorManager> editor_manager_;
  ImGuiContext* imgui_context_ = nullptr;
  bool test_window_visible_ = false;
  bool second_window_visible_ = false;
};

TEST_F(ShortcutConfiguratorTest, RegistersWindowBrowserAndDrawerAliases) {
  ShortcutManager shortcuts = ConfigureShortcuts();

  // Canonical "Window" names own the chords; legacy "Panel" names stay as
  // keyless palette aliases so one chord maps to exactly one shortcut.
  const Shortcut* panel_browser = shortcuts.FindShortcut("Panel Browser");
  const Shortcut* window_browser = shortcuts.FindShortcut("Window Browser");
  ASSERT_NE(panel_browser, nullptr);
  ASSERT_NE(window_browser, nullptr);
  EXPECT_FALSE(window_browser->keys.empty());
  EXPECT_TRUE(panel_browser->keys.empty());
  EXPECT_TRUE(static_cast<bool>(panel_browser->callback));

  const Shortcut* panel_browser_alt =
      shortcuts.FindShortcut("Panel Browser (Alt)");
  const Shortcut* window_browser_alt =
      shortcuts.FindShortcut("Window Browser (Alt)");
  ASSERT_NE(panel_browser_alt, nullptr);
  ASSERT_NE(window_browser_alt, nullptr);
  EXPECT_FALSE(window_browser_alt->keys.empty());
  EXPECT_TRUE(panel_browser_alt->keys.empty());

  // The drawer cycle chords used to be erased by a later keyless
  // re-registration of the same names.
  const Shortcut* prev_drawer =
      shortcuts.FindShortcut("View: Previous Right Drawer");
  const Shortcut* next_drawer =
      shortcuts.FindShortcut("View: Next Right Drawer");
  ASSERT_NE(prev_drawer, nullptr);
  ASSERT_NE(next_drawer, nullptr);
  EXPECT_EQ(prev_drawer->keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiMod_Alt,
                                   ImGuiKey_LeftBracket}));
  EXPECT_EQ(next_drawer->keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiMod_Alt,
                                   ImGuiKey_RightBracket}));
  EXPECT_NE(shortcuts.FindShortcut("View: Previous Right Panel"), nullptr);
  EXPECT_NE(shortcuts.FindShortcut("View: Toggle Project Drawer"), nullptr);
  EXPECT_NE(shortcuts.FindShortcut("View: Show Window Browser"), nullptr);
}

TEST_F(ShortcutConfiguratorTest, DefaultBindingsHaveNoUnintendedConflicts) {
  ShortcutManager shortcuts;
  ShortcutDependencies deps;
  deps.editor_manager = editor_manager_.get();
  deps.window_manager = editor_manager_->GetWindowManager();
  ConfigureEditorShortcuts(deps, &shortcuts);
  ConfigureMenuShortcuts(deps, &shortcuts);

  // Overworld deliberately overrides these globals while it is active
  // (editor-scoped beats global).
  const std::set<std::pair<std::string, std::string>> intended = {
      {"Maximize Window", "overworld.toggle_fullscreen"},
      {"Test Dashboard", "overworld.toggle_tile16_editor"},
  };

  for (const auto& [name, shortcut] : shortcuts.GetShortcuts()) {
    for (const auto& other : shortcuts.FindConflicts(name)) {
      const auto pair = name < other ? std::make_pair(name, other)
                                     : std::make_pair(other, name);
      EXPECT_TRUE(intended.count(pair) > 0)
          << name << " conflicts with " << other << " on "
          << shortcuts.GetDisplayString(name);
    }
  }

  // Ctrl/Cmd+0 resets the font scale; nothing else may claim it.
  EXPECT_TRUE(shortcuts.FindConflicts("ui.font_scale_reset").empty());

  // Ctrl+Y is a Redo alias (menus advertise it); Ctrl+Shift+Z stays primary.
  EXPECT_EQ(shortcuts.GetShortcut("Redo (Alt)").keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiKey_Y}));
  EXPECT_EQ(shortcuts.GetShortcut("Redo").keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiKey_Z}));

  // Graphics tool, zoom and grid keys are dispatched to the graphics editor
  // and owned by it, so B, =, -, 0 and G never collide with the overworld.
  for (const char* id :
       {"graphics.tool.pencil", "graphics.tool.select", "graphics.zoom_in",
        "graphics.zoom_out", "graphics.zoom_reset", "graphics.toggle_grid"}) {
    const Shortcut* graphics = shortcuts.FindShortcut(id);
    ASSERT_NE(graphics, nullptr) << id;
    ASSERT_TRUE(graphics->editor_type.has_value()) << id;
    EXPECT_EQ(*graphics->editor_type, EditorType::kGraphics) << id;
  }

  // Dungeon zoom keys are scoped to Dungeon so they mirror Overworld without
  // conflicting across editors.
  for (const char* id : {"dungeon.zoom_in", "dungeon.zoom_out",
                         "dungeon.zoom_reset", "dungeon.zoom_fit"}) {
    const Shortcut* dungeon = shortcuts.FindShortcut(id);
    ASSERT_NE(dungeon, nullptr) << id;
    ASSERT_TRUE(dungeon->editor_type.has_value()) << id;
    EXPECT_EQ(*dungeon->editor_type, EditorType::kDungeon) << id;
  }

  // Editor tool keys are owned by their editor.
  const Shortcut* brush = shortcuts.FindShortcut("overworld.brush_toggle");
  ASSERT_NE(brush, nullptr);
  ASSERT_TRUE(brush->editor_type.has_value());
  EXPECT_EQ(*brush->editor_type, EditorType::kOverworld);
  const Shortcut* map_properties =
      shortcuts.FindShortcut("overworld.toggle_map_properties");
  ASSERT_NE(map_properties, nullptr);
  ASSERT_TRUE(map_properties->editor_type.has_value());
  EXPECT_EQ(*map_properties->editor_type, EditorType::kOverworld);
  EXPECT_EQ(map_properties->keys, (std::vector<ImGuiKey>{ImGuiKey_M}));
  const Shortcut* next_object =
      shortcuts.FindShortcut("dungeon.object.next_object");
  ASSERT_NE(next_object, nullptr);
  ASSERT_TRUE(next_object->editor_type.has_value());
  EXPECT_EQ(*next_object->editor_type, EditorType::kDungeon);

  const Shortcut* room_right =
      shortcuts.FindShortcut("dungeon.room.navigate_right");
  ASSERT_NE(room_right, nullptr);
  EXPECT_EQ(room_right->keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiKey_RightArrow}));
  ASSERT_TRUE(room_right->editor_type.has_value());
  EXPECT_EQ(*room_right->editor_type, EditorType::kDungeon);
  EXPECT_TRUE(static_cast<bool>(room_right->enabled));
  EXPECT_TRUE(shortcuts.FindConflicts("Session Switcher").empty());
  EXPECT_EQ(shortcuts.GetShortcut("dungeon.room.next").keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiKey_PageDown}));
  EXPECT_EQ(shortcuts.GetShortcut("dungeon.open_room_list").keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiMod_Alt, ImGuiKey_L}));
}

TEST_F(ShortcutConfiguratorTest, ResetLayoutShortcutQueuesMenuReset) {
  const Shortcut* reset =
      editor_manager_->shortcut_manager()->FindShortcut("Reset Layout");
  ASSERT_NE(reset, nullptr);
  ASSERT_TRUE(static_cast<bool>(reset->callback));
  EXPECT_EQ(reset->keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiMod_Alt, ImGuiKey_R}));
  const int before =
      editor_manager_->GetUiSyncStateSnapshot().pending_editor_actions;
  reset->callback();
  EXPECT_EQ(editor_manager_->GetUiSyncStateSnapshot().pending_editor_actions,
            before + 1);
}

TEST_F(ShortcutConfiguratorTest, ReportUiFrictionOwnsCtrlShiftJ) {
  const std::string name = UiFrictionReporter::kCommandName;
  const std::vector<ImGuiKey> chord = {ImGuiMod_Ctrl, ImGuiMod_Shift,
                                       ImGuiKey_J};

  // The app's own manager also carries panel hint bindings.
  ShortcutManager* live = editor_manager_->shortcut_manager();
  ASSERT_NE(live->FindShortcut(name), nullptr);
  EXPECT_EQ(live->GetShortcut(name).keys, chord);
  EXPECT_TRUE(live->FindConflicts(name).empty());

  // Worst case for dispatch: no active-editor filter, so every editor's
  // Ctrl+J / Ctrl+Shift+J binding would compete. Nothing may outrank it.
  ShortcutManager shortcuts;
  ShortcutDependencies deps;
  deps.editor_manager = editor_manager_.get();
  deps.window_manager = editor_manager_->GetWindowManager();
  ConfigureEditorShortcuts(deps, &shortcuts);
  ConfigureMenuShortcuts(deps, &shortcuts);
  int fired = 0;
  shortcuts.RegisterShortcut(
      name, chord, [&]() { ++fired; }, Shortcut::Scope::kGlobal);

  auto frame = [](const std::function<void(ImGuiIO&)>& inject,
                  const std::function<void()>& body) {
    ImGuiIO& io = ImGui::GetIO();
    if (inject) {
      inject(io);
    }
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(200, 200));
    ImGui::SetNextWindowFocus();
    ImGui::Begin(
        "##FrictionShortcutHost", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    body();
    ImGui::End();
    ImGui::EndFrame();
    ImGui::Render();
  };
  frame(nullptr, []() {});
  frame(
      [](ImGuiIO& io) {
        io.AddKeyEvent(
            io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiMod_Shift, true);
        io.AddKeyEvent(ImGuiKey_J, true);
      },
      [&]() { ExecuteShortcuts(shortcuts); });
  EXPECT_EQ(fired, 1);
}

TEST_F(ShortcutConfiguratorTest, PanelHintDoesNotShadowGlobalChord) {
  auto* window_manager = editor_manager_->GetWindowManager();
  bool visible = false;
  WindowDescriptor descriptor;
  descriptor.card_id = "test.music_like";
  descriptor.display_name = "Music Like";
  descriptor.category = "Music";
  descriptor.shortcut_hint = "Ctrl+Shift+P";  // Command Palette's chord
  descriptor.visibility_flag = &visible;
  window_manager->RegisterWindow(0, descriptor);

  ShortcutManager shortcuts = ConfigureShortcuts();
  ShortcutDependencies deps;
  deps.editor_manager = editor_manager_.get();
  deps.window_manager = window_manager;
  ConfigurePanelShortcuts(deps, &shortcuts);

  EXPECT_EQ(shortcuts.FindShortcut("view.toggle.test.music_like"), nullptr);

  // Non-colliding hints register as panel-scoped, editor-owned toggles.
  const Shortcut* demo = shortcuts.FindShortcut("view.toggle.test.demo");
  ASSERT_NE(demo, nullptr);
  EXPECT_EQ(demo->scope, Shortcut::Scope::kPanel);
  ASSERT_TRUE(demo->editor_type.has_value());
  EXPECT_EQ(*demo->editor_type, EditorType::kDungeon);
}

TEST_F(ShortcutConfiguratorTest, UserPanelBindingIsRegisteredEvenIfItCollides) {
  auto* window_manager = editor_manager_->GetWindowManager();
  bool visible = false;
  WindowDescriptor descriptor;
  descriptor.card_id = "test.music_like";
  descriptor.display_name = "Music Like";
  descriptor.category = "Music";
  descriptor.shortcut_hint = "Ctrl+Shift+P";
  descriptor.visibility_flag = &visible;
  window_manager->RegisterWindow(0, descriptor);

  UserSettings settings;
  settings.prefs().panel_shortcuts["test.music_like"] = "Ctrl+Shift+P";
  settings.prefs().global_shortcuts["Command Palette"] = "Ctrl+Alt+Shift+P";

  ShortcutManager shortcuts;
  ShortcutDependencies deps;
  deps.editor_manager = editor_manager_.get();
  deps.window_manager = window_manager;
  deps.user_settings = &settings;
  ConfigureEditorShortcuts(deps, &shortcuts);
  ConfigurePanelShortcuts(deps, &shortcuts);

  const Shortcut* toggle =
      shortcuts.FindShortcut("view.toggle.test.music_like");
  ASSERT_NE(toggle, nullptr);
  EXPECT_EQ(toggle->scope, Shortcut::Scope::kPanel);
  EXPECT_TRUE(
      SameChord(shortcuts.GetShortcut("Command Palette").keys,
                {ImGuiMod_Ctrl, ImGuiMod_Alt, ImGuiMod_Shift, ImGuiKey_P}));
}

TEST_F(ShortcutConfiguratorTest, WorkbenchHasNoDefaultCloseSessionChord) {
  DungeonWorkbenchFlagGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;
  DungeonEditorV2 dungeon_editor;
  EditorDependencies editor_deps;
  editor_deps.window_manager = editor_manager_->GetWindowManager();
  dungeon_editor.SetDependencies(editor_deps);
  dungeon_editor.Initialize();

  const auto* descriptor =
      editor_deps.window_manager->GetWindowDescriptor(0, "dungeon.workbench");
  ASSERT_NE(descriptor, nullptr);
  EXPECT_TRUE(descriptor->shortcut_hint.empty());

  ShortcutManager shortcuts;
  ShortcutDependencies deps;
  deps.editor_manager = editor_manager_.get();
  deps.window_manager = editor_deps.window_manager;
  ConfigureMenuShortcuts(deps, &shortcuts);
  ConfigurePanelShortcuts(deps, &shortcuts);

  const auto* close_session = shortcuts.FindShortcut("Close Session");
  ASSERT_NE(close_session, nullptr);
  EXPECT_EQ(close_session->keys,
            (std::vector<ImGuiKey>{ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiKey_W}));
  EXPECT_EQ(shortcuts.FindShortcut("view.toggle.dungeon.workbench"), nullptr);
}

class DungeonCloseSessionShortcutTest
    : public ShortcutConfiguratorTest,
      public ::testing::WithParamInterface<bool> {};

TEST_P(DungeonCloseSessionShortcutTest,
       CloseSessionChordDoesNotQueueOrToggleWorkbench) {
  DungeonWorkbenchFlagGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;
  DungeonEditorV2 dungeon_editor;
  EditorDependencies editor_deps;
  editor_deps.window_manager = editor_manager_->GetWindowManager();
  dungeon_editor.SetDependencies(editor_deps);
  dungeon_editor.Initialize();
  // Exercise the active editor's keyboard path without loading room assets or
  // invoking a real close/save operation.
  DungeonEditorV2ShortcutTestPeer::MarkLoadedWithoutRooms(dungeon_editor);
  const bool workbench_enabled = GetParam();
  dungeon_editor.SetWorkbenchWorkflowMode(workbench_enabled,
                                          /*show_toast=*/false);
  ASSERT_EQ(dungeon_editor.IsWorkbenchWorkflowEnabled(), workbench_enabled);

  ShortcutManager shortcuts;
  ShortcutDependencies deps;
  deps.editor_manager = editor_manager_.get();
  deps.window_manager = editor_deps.window_manager;
  ConfigureMenuShortcuts(deps, &shortcuts);
  ConfigurePanelShortcuts(deps, &shortcuts);
  const auto* close_session = shortcuts.FindShortcut("Close Session");
  ASSERT_NE(close_session, nullptr);
  const auto close_keys = close_session->keys;
  const auto close_scope = close_session->scope;
  int close_requests = 0;
  shortcuts.RegisterShortcut(
      "Close Session", close_keys, [&]() { ++close_requests; }, close_scope);

  auto run_frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##DungeonCloseSessionShortcutHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    ExecuteShortcuts(shortcuts);
    EXPECT_TRUE(dungeon_editor.Update().ok());
    ImGui::End();
    ImGui::Render();
  };
  run_frame();

  ImGuiIO& io = ImGui::GetIO();
  const ImGuiKey primary =
      io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
  io.AddKeyEvent(primary, true);
  io.AddKeyEvent(ImGuiMod_Shift, true);
  io.AddKeyEvent(ImGuiKey_W, true);
  run_frame();
  EXPECT_EQ(close_requests, 1);
  EXPECT_FALSE(
      DungeonEditorV2ShortcutTestPeer::HasQueuedWorkflowChange(dungeon_editor));
  EXPECT_EQ(dungeon_editor.IsWorkbenchWorkflowEnabled(), workbench_enabled);

  io.AddKeyEvent(ImGuiKey_W, false);
  io.AddKeyEvent(ImGuiMod_Shift, false);
  io.AddKeyEvent(primary, false);
  run_frame();
  EXPECT_EQ(close_requests, 1);
  EXPECT_FALSE(
      DungeonEditorV2ShortcutTestPeer::HasQueuedWorkflowChange(dungeon_editor));
  EXPECT_EQ(dungeon_editor.IsWorkbenchWorkflowEnabled(), workbench_enabled);
}

INSTANTIATE_TEST_SUITE_P(WorkflowModes, DungeonCloseSessionShortcutTest,
                         ::testing::Bool());

TEST_F(ShortcutConfiguratorTest,
       RegistersWindowCommandsAndExecutesDrawerAlias) {
  ShortcutManager shortcuts = ConfigureShortcuts();

  const Shortcut* open_demo_window =
      shortcuts.FindShortcut("View: Open Demo Window");
  ASSERT_NE(open_demo_window, nullptr);
  EXPECT_TRUE(open_demo_window->keys.empty());

  const Shortcut* toggle_demo_window =
      shortcuts.FindShortcut("View: Toggle Demo Window");
  ASSERT_NE(toggle_demo_window, nullptr);
  EXPECT_TRUE(toggle_demo_window->keys.empty());

  auto* drawers = editor_manager_->right_drawer_manager();
  ASSERT_NE(drawers, nullptr);
  EXPECT_EQ(drawers->GetActiveDrawer(), RightDrawerManager::DrawerType::kNone);

  shortcuts.ExecuteShortcut("View: Toggle Project Drawer");
  EXPECT_EQ(drawers->GetActiveDrawer(),
            RightDrawerManager::DrawerType::kProject);

  shortcuts.ExecuteShortcut("View: Open Demo Window");
  EXPECT_TRUE(test_window_visible_);

  shortcuts.ExecuteShortcut("View: Toggle Demo Window");
  EXPECT_FALSE(test_window_visible_);
}

TEST_F(ShortcutConfiguratorTest,
       WindowActionsRouteToActiveSessionAtInvokeTime) {
  RegisterSecondSessionDemoWindow();
  ShortcutManager shortcuts = ConfigureShortcuts();

  ShortcutDependencies deps;
  deps.window_manager = editor_manager_->GetWindowManager();
  ConfigurePanelShortcuts(deps, &shortcuts);

  auto* window_manager = editor_manager_->GetWindowManager();
  window_manager->SetActiveSession(1);

  shortcuts.ExecuteShortcut("Show Dungeon Panels");
  EXPECT_FALSE(test_window_visible_);
  EXPECT_TRUE(second_window_visible_);

  second_window_visible_ = false;
  shortcuts.ExecuteShortcut("View: Open Demo Window");
  EXPECT_FALSE(test_window_visible_);
  EXPECT_TRUE(second_window_visible_);

  shortcuts.ExecuteShortcut("view.toggle.test.demo");
  EXPECT_FALSE(test_window_visible_);
  EXPECT_FALSE(second_window_visible_);
}

TEST_F(ShortcutConfiguratorTest,
       DungeonDeleteRequestExpiresWhenItsFramePassesWithoutCanvasOwnership) {
  DungeonEditorV2 dungeon_editor;

  ImGui::NewFrame();
  dungeon_editor.QueueRoomCanvasDeleteShortcut();
  const int queued_frame = ImGui::GetFrameCount();
  EXPECT_TRUE(DungeonEditorV2ShortcutTestPeer::HasQueuedDelete(dungeon_editor));
  EXPECT_EQ(DungeonEditorV2ShortcutTestPeer::QueuedDeleteFrame(dungeon_editor),
            queued_frame);
  EXPECT_TRUE(dungeon_editor.Update().ok());
  EXPECT_TRUE(DungeonEditorV2ShortcutTestPeer::HasQueuedDelete(dungeon_editor));
  ImGui::Render();

  ImGui::NewFrame();
  EXPECT_TRUE(dungeon_editor.Update().ok());
  EXPECT_FALSE(
      DungeonEditorV2ShortcutTestPeer::HasQueuedDelete(dungeon_editor));
  ImGui::Render();
}

TEST_F(ShortcutConfiguratorTest,
       DungeonDeleteWaitsForDetachedWorkbenchCanvasInTheSameFrame) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());

  DungeonEditorV2 dungeon_editor;
  DungeonCanvasViewer viewer(&rom);
  DungeonRoomSelector room_selector(&rom);
  int current_room_id = 0;
  const std::deque<int> recent_rooms{current_room_id};
  DungeonWorkbenchContent workbench(
      &room_selector, &current_room_id, [](int) {},
      [](int, RoomSelectionIntent) {}, [](int) {}, []() {},
      [&viewer]() { return &viewer; },
      [](int) -> DungeonCanvasViewer* { return nullptr; },
      [&recent_rooms]() -> const std::deque<int>& { return recent_rooms; },
      [](int) {}, [](bool) {}, &rom);

  bool delete_consumed = false;
  workbench.SetPrimaryCanvasDrawnCallback(
      [&](DungeonCanvasViewer& drawn_viewer) {
        delete_consumed = DungeonEditorV2ShortcutTestPeer::ConsumeQueuedDelete(
                              dungeon_editor, drawn_viewer) ||
                          delete_consumed;
      });

  auto draw_workbench = [&]() {
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1200.0f, 850.0f), ImGuiCond_Always);
    ImGui::Begin("##DetachedWorkbenchShortcutHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    workbench.Draw(nullptr);
    ImGui::End();
  };

  ImGuiIO& io = ImGui::GetIO();
  io.AddMousePosEvent(-1000.0f, -1000.0f);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  ImGui::NewFrame();
  draw_workbench();
  const ImVec2 canvas_origin = viewer.canvas().zero_point();
  const ImVec2 canvas_size = viewer.canvas().canvas_size();
  ASSERT_GT(canvas_size.x, 0.0f);
  ASSERT_GT(canvas_size.y, 0.0f);
  ImGui::Render();

  // Give the detached canvas shortcut ownership in the preceding frame.
  io.AddMousePosEvent(canvas_origin.x + canvas_size.x * 0.5f,
                      canvas_origin.y + canvas_size.y * 0.5f);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  ImGui::NewFrame();
  draw_workbench();
  EXPECT_TRUE(viewer.CanHandleRoomCanvasShortcut());
  ImGui::Render();

  // ShortcutManager queues before DungeonEditorV2::Update. The detached
  // Workbench canvas draws later, so the request must survive Update and be
  // consumed only after that canvas refreshes its ownership for this frame.
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  ImGui::NewFrame();
  dungeon_editor.QueueRoomCanvasDeleteShortcut();
  const int queued_frame = ImGui::GetFrameCount();
  DungeonEditorV2ShortcutTestPeer::ExpireStaleDelete(dungeon_editor);
  EXPECT_EQ(DungeonEditorV2ShortcutTestPeer::QueuedDeleteFrame(dungeon_editor),
            queued_frame);
  EXPECT_FALSE(delete_consumed);

  draw_workbench();
  EXPECT_TRUE(delete_consumed);
  EXPECT_FALSE(
      DungeonEditorV2ShortcutTestPeer::HasQueuedDelete(dungeon_editor));
  ImGui::Render();
}

TEST_F(ShortcutConfiguratorTest, DungeonRoomNavigationRespectsGridEdges) {
  DungeonWorkbenchFlagGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;
  DungeonEditorV2 editor;
  DungeonEditorV2ShortcutTestPeer::SetRoomNavigationState(editor, 0x000,
                                                          {0x000});

  EXPECT_FALSE(
      editor.NavigateToAdjacentRoom(DungeonRoomNavigationDirection::kUp));
  EXPECT_FALSE(
      editor.NavigateToAdjacentRoom(DungeonRoomNavigationDirection::kLeft));
  EXPECT_TRUE(
      editor.NavigateToAdjacentRoom(DungeonRoomNavigationDirection::kRight));
  EXPECT_EQ(*editor.mutable_current_room_id(), 0x001);
  EXPECT_TRUE(
      editor.NavigateToAdjacentRoom(DungeonRoomNavigationDirection::kDown));
  EXPECT_EQ(*editor.mutable_current_room_id(), 0x011);

  DungeonEditorV2ShortcutTestPeer::SetRoomNavigationState(editor, 0x127,
                                                          {0x127});
  EXPECT_FALSE(
      editor.NavigateToAdjacentRoom(DungeonRoomNavigationDirection::kDown));
  EXPECT_FALSE(
      editor.NavigateToAdjacentRoom(DungeonRoomNavigationDirection::kRight));
}

TEST_F(ShortcutConfiguratorTest, DungeonRoomCycleUsesDedicatedCommands) {
  DungeonWorkbenchFlagGuard guard;
  core::FeatureFlags::get().dungeon.kUseWorkbench = true;
  DungeonEditorV2 editor;
  DungeonEditorV2ShortcutTestPeer::SetRoomNavigationState(
      editor, 0x010, {0x010, 0x011, 0x012});

  EXPECT_TRUE(editor.CycleRoomSelection(1));
  EXPECT_EQ(*editor.mutable_current_room_id(), 0x011);
}

}  // namespace
}  // namespace yaze::editor
