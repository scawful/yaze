#include "app/editor/system/workspace/editor_activator.h"

#include "absl/cleanup/cleanup.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/graphics/sheet_browser_panel.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/registry/event_bus.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/animation/animator.h"
#include "app/gui/app/editor_layout.h"
#include "core/custom_gfx_manifest.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <vector>

namespace yaze::editor {
namespace {

class EditorActivatorLayoutTest : public ::testing::Test {
 protected:
  void SetUp() override {
    imgui_context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_context_);

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();

    window_manager_.RegisterSession(0);
    window_manager_.SetActiveSession(0);
    layout_manager_.SetWindowManager(&window_manager_);

    EditorActivator::Dependencies deps;
    deps.window_manager = &window_manager_;
    deps.layout_manager = &layout_manager_;
    deps.get_current_editor_set = [this]() {
      return &editor_set_;
    };
    deps.get_current_session_id = [this]() {
      return window_manager_.GetActiveSessionId();
    };
    deps.ensure_editor_assets_loaded = [this](EditorType type) {
      if (materialize_on_switch_) {
        editor_set_.GetEditor(type);
      }
      return absl::OkStatus();
    };
    deps.queue_deferred_action = [this](std::function<void()> action) {
      if (defer_layout_actions_) {
        deferred_layout_actions_.push_back(std::move(action));
      } else {
        action();
      }
    };
    activator_.Initialize(deps);
  }

  void TearDown() override {
    ImGui::DockBuilderRemoveNode(ImGui::GetID("MainDockSpace"));
    ImGui::EndFrame();
    ImGui::DestroyContext(imgui_context_);
    imgui_context_ = nullptr;
  }

  void RegisterDungeonPanel(size_t session_id, const char* panel_id,
                            bool* visible) {
    RegisterPanel(session_id, panel_id, "Dungeon", visible);
  }

  void RegisterPanel(size_t session_id, const char* panel_id,
                     const char* category, bool* visible) {
    WindowDescriptor descriptor{};
    descriptor.card_id = panel_id;
    descriptor.display_name = panel_id;
    descriptor.icon = "ICON_MD_ACCOUNT_TREE";
    descriptor.category = category;
    descriptor.priority = 1;
    descriptor.visibility_flag = visible;
    window_manager_.RegisterWindow(session_id, descriptor);
  }

  ImGuiContext* imgui_context_ = nullptr;
  bool session_zero_workbench_visible_ = false;
  bool session_one_workbench_visible_ = false;
  bool session_one_object_selector_visible_ = false;
  bool overworld_canvas_visible_ = false;
  bool overworld_tile_selector_visible_ = false;
  bool overworld_properties_visible_ = false;
  bool defer_layout_actions_ = false;
  bool materialize_on_switch_ = false;
  std::vector<std::function<void()>> deferred_layout_actions_;
  WorkspaceWindowManager window_manager_;
  LayoutManager layout_manager_;
  EditorSet editor_set_{nullptr, nullptr, nullptr, 0, nullptr};
  EditorActivator activator_;
};

class TransitionPanel final : public WindowContent {
 public:
  explicit TransitionPanel(const char* id) : id_(id) {}
  std::string GetId() const override { return id_; }
  std::string GetDisplayName() const override { return id_; }
  std::string GetIcon() const override { return "ICON"; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  bool IsVisibleByDefault() const override { return true; }
  void Draw(bool*) override {}

 private:
  std::string id_;
};

class OverworldFirstDockTest : public EditorActivatorLayoutTest {
 protected:
  using Panels = LayoutPresets::Panels;
  void SetUp() override {
    EditorActivatorLayoutTest::SetUp();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().DisplaySize = ImVec2(1600, 1000);
    auto& animator = gui::GetAnimator();
    reduced_ = animator.reduced_motion();
    animator.SetMotionPreferences(true, animator.motion_profile());
    ASSERT_NE(editor_set_.GetDungeonEditor(), nullptr);
    ASSERT_NE(editor_set_.GetOverworldEditor(), nullptr);
    activator_.SwitchToEditor(EditorType::kDungeon, true);
    ASSERT_EQ(window_manager_.GetActiveCategory(), "Dungeon");
    for (auto id :
         {Panels::kOverworldCanvas, Panels::kOverworldTile16Selector}) {
      window_manager_.RegisterWindowContent(
          std::make_unique<TransitionPanel>(id));
      ASSERT_TRUE(window_manager_.OpenWindow(0, id));
    }
    defer_layout_actions_ = true;
  }

  void TearDown() override {
    auto& animator = gui::GetAnimator();
    animator.SetMotionPreferences(reduced_, animator.motion_profile());
    EditorActivatorLayoutTest::TearDown();
  }

  void SwitchAndDraw() {
    activator_.SwitchToEditor(EditorType::kOverworld, true);
    ASSERT_EQ(window_manager_.GetActiveCategory(), "Overworld");
    ASSERT_FALSE(deferred_layout_actions_.empty());
    gui::PanelWindow::ResetFrameTracking();
    window_manager_.DrawAllVisiblePanels();
    ImGui::EndFrame();
    ImGui::NewFrame();
    auto actions = std::move(deferred_layout_actions_);
    deferred_layout_actions_.clear();
    for (auto& action : actions)
      action();
    ASSERT_TRUE(layout_manager_.IsLayoutInitialized(EditorType::kOverworld));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("Transition host");
    ImGui::DockSpace(LayoutManager::EditorDockspaceId(EditorType::kOverworld));
    ImGui::End();
    gui::PanelWindow::ResetFrameTracking();
    window_manager_.DrawAllVisiblePanels();
  }

  ImGuiWindow* Find(const char* id) {
    return ImGui::FindWindowByName(
        window_manager_.GetWorkspaceWindowName(0, id).c_str());
  }

  bool reduced_ = false;
};

TEST_F(OverworldFirstDockTest, RestoredVisibilityWaitsForFirstDock) {
  SwitchAndDraw();
  auto* canvas = Find(Panels::kOverworldCanvas);
  auto* selector = Find(Panels::kOverworldTile16Selector);
  ASSERT_NE(canvas, nullptr);
  ASSERT_NE(selector, nullptr);
  ASSERT_NE(canvas->DockNode, nullptr);
  ASSERT_NE(selector->DockNode, nullptr);
  EXPECT_TRUE(canvas->DockNode->IsCentralNode());
  EXPECT_NE(canvas->DockId, selector->DockId);
  EXPECT_EQ(canvas->DockNode->ParentNode, selector->DockNode->ParentNode);
}

TEST_F(OverworldFirstDockTest, ExplicitPopOutRemainsFloating) {
  ASSERT_TRUE(
      window_manager_.PopOutWindow(0, Panels::kOverworldTile16Selector));
  SwitchAndDraw();
  ASSERT_NE(Find(Panels::kOverworldCanvas), nullptr);
  EXPECT_NE(Find(Panels::kOverworldCanvas)->DockId, 0u);
  ASSERT_NE(Find(Panels::kOverworldTile16Selector), nullptr);
  EXPECT_EQ(Find(Panels::kOverworldTile16Selector)->DockId, 0u);
}

TEST_F(OverworldFirstDockTest, RestoredLeftHandToolsStayOnTheLeft) {
  const auto type = EditorType::kOverworld;
  const auto root = LayoutManager::EditorDockspaceId(type);
  ImGui::DockBuilderAddNode(root, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(root, ImGui::GetIO().DisplaySize);
  ImGuiID tools = 0, map = 0;
  ImGui::DockBuilderSplitNode(root, ImGuiDir_Left, 0.3f, &tools, &map);
  ImGui::DockBuilderDockWindow(
      window_manager_.GetWorkspaceWindowName(0, Panels::kOverworldCanvas)
          .c_str(),
      map);
  ImGui::DockBuilderDockWindow(
      window_manager_
          .GetWorkspaceWindowName(0, Panels::kOverworldTile16Selector)
          .c_str(),
      tools);
  ImGui::DockBuilderFinish(root);
  layout_manager_.MarkLayoutInitialized(type);
  ImGui::DockSpace(root, ImVec2(0, 0), ImGuiDockNodeFlags_KeepAliveOnly);
  SwitchAndDraw();
  auto* canvas = Find(Panels::kOverworldCanvas);
  auto* selector = Find(Panels::kOverworldTile16Selector);
  ASSERT_NE(canvas, nullptr);
  ASSERT_NE(selector, nullptr);
  EXPECT_EQ(canvas->DockId, map);
  EXPECT_EQ(selector->DockId, tools);
  EXPECT_LT(selector->Pos.x, canvas->Pos.x);
}

TEST_F(OverworldFirstDockTest, SavedFloatingCanvasKeepsItsPosition) {
  const auto title =
      window_manager_.GetWorkspaceWindowName(0, Panels::kOverworldCanvas);
  auto* saved = ImGui::CreateNewWindowSettings(title.c_str());
  saved->Pos = ImVec2ih(90, 110);
  saved->Size = ImVec2ih(620, 410);
  saved->DockId = 0;
  SwitchAndDraw();
  auto* canvas = Find(Panels::kOverworldCanvas);
  ASSERT_NE(canvas, nullptr);
  EXPECT_EQ(canvas->DockId, 0u);
  EXPECT_FLOAT_EQ(canvas->Pos.x, 90);
  EXPECT_FLOAT_EQ(canvas->Pos.y, 110);
  ASSERT_NE(Find(Panels::kOverworldTile16Selector), nullptr);
  EXPECT_NE(Find(Panels::kOverworldTile16Selector)->DockId, 0u);
}

TEST(EditorActivatorTest, RejectsInvalidOverworldMapJumpTargets) {
  EditorSet editor_set(nullptr, nullptr, nullptr, 0, nullptr);
  auto* overworld_editor = editor_set.GetOverworldEditor();
  ASSERT_NE(overworld_editor, nullptr);

  ToastManager toast_manager;
  EditorActivator activator;
  EditorActivator::Dependencies deps;
  deps.toast_manager = &toast_manager;
  deps.get_current_editor_set = [&editor_set]() {
    return &editor_set;
  };
  activator.Initialize(deps);

  activator.JumpToOverworldMap(0x103);

  EXPECT_EQ(overworld_editor->current_map_id(), 0);
  ASSERT_FALSE(toast_manager.GetHistory().empty());
  EXPECT_EQ(toast_manager.GetHistory().front().type, ToastType::kWarning);
  EXPECT_EQ(toast_manager.GetHistory().front().message,
            "Invalid overworld map ID: 259");
}

TEST(EditorActivatorTest, LoadsProjectCapabilitiesBeforeRejectingMapTarget) {
  EditorSet editor_set(nullptr, nullptr, nullptr, 0, nullptr);
  auto* overworld = editor_set.GetOverworldEditor();
  ToastManager toasts;
  EditorActivator activator;
  bool prepared = false;
  EditorActivator::Dependencies deps;
  deps.toast_manager = &toasts;
  deps.get_current_editor_set = [&]() {
    return &editor_set;
  };
  deps.ensure_editor_assets_loaded = [&](EditorType type) {
    EXPECT_EQ(type, EditorType::kOverworld);
    prepared = true;
    return absl::OkStatus();
  };
  activator.Initialize(deps);
  // An ordinary project without loaded Lyra terrain must still refuse A0.
  activator.JumpToOverworldMap(0xA0);
  EXPECT_TRUE(prepared);
  EXPECT_EQ(overworld->current_map_id(), 0);
  ASSERT_FALSE(toasts.GetHistory().empty());
  EXPECT_EQ(toasts.GetHistory().front().message,
            "Invalid overworld map ID: 160");
}

TEST(EditorActivatorTest, AppliesValidOverworldMapJumpTargets) {
  EditorSet editor_set(nullptr, nullptr, nullptr, 0, nullptr);
  auto* overworld_editor = editor_set.GetOverworldEditor();
  ASSERT_NE(overworld_editor, nullptr);

  ToastManager toast_manager;
  EditorActivator activator;
  EditorActivator::Dependencies deps;
  deps.toast_manager = &toast_manager;
  deps.get_current_editor_set = [&editor_set]() {
    return &editor_set;
  };
  activator.Initialize(deps);

  activator.JumpToOverworldMap(0x7F);

  EXPECT_EQ(overworld_editor->current_map_id(), 0x7F);
  EXPECT_TRUE(toast_manager.GetHistory().empty());
}

TEST_F(EditorActivatorLayoutTest,
       RepeatedMapNavigationKeepsVisibleOverworldActive) {
  auto* dungeon = editor_set_.GetEditor(EditorType::kDungeon);
  auto* overworld = editor_set_.GetOverworldEditor();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_NE(overworld, nullptr);
  activator_.SwitchToEditor(EditorType::kDungeon, true);
  activator_.SwitchToEditor(EditorType::kOverworld, true);

  for (const int map_id : {0x23, 0x7F, 0x7F}) {
    activator_.JumpToOverworldMap(map_id);
    EXPECT_TRUE(*overworld->active());
    EXPECT_EQ(window_manager_.GetActiveCategory(), "Overworld");
    EXPECT_EQ(overworld->current_map_id(), map_id);
  }
}

TEST_F(EditorActivatorLayoutTest,
       DeferredFreshStartupMapNavigationKeepsExplicitOverworldActive) {
  auto* dungeon = editor_set_.GetEditor(EditorType::kDungeon);
  auto* overworld = editor_set_.GetOverworldEditor();
  ASSERT_NE(dungeon, nullptr);
  ASSERT_NE(overworld, nullptr);
  dungeon->set_active(false);
  overworld->set_active(false);
  defer_layout_actions_ = true;
  ImGui::EndFrame();

  // Post-load fallback, explicit --editor, then --map arrive before frame one.
  activator_.SwitchToEditor(EditorType::kDungeon, true);
  activator_.SwitchToEditor(EditorType::kOverworld, true);
  activator_.JumpToOverworldMap(0x7F);
  const size_t startup_action_count = deferred_layout_actions_.size();
  ImGui::NewFrame();
  ASSERT_EQ(startup_action_count, 3u);
  auto startup_actions = std::move(deferred_layout_actions_);
  deferred_layout_actions_.clear();
  for (auto& action : startup_actions) {
    action();
  }
  // Editor activation queued layout work for the following frame as well.
  auto layout_actions = std::move(deferred_layout_actions_);
  deferred_layout_actions_.clear();
  for (auto& action : layout_actions) {
    action();
  }

  EXPECT_TRUE(*overworld->active());
  EXPECT_EQ(window_manager_.GetActiveCategory(), "Overworld");
  EXPECT_EQ(overworld->current_map_id(), 0x7F);
  activator_.JumpToOverworldMap(0x7F);
  EXPECT_TRUE(*overworld->active());
  EXPECT_EQ(window_manager_.GetActiveCategory(), "Overworld");
}

TEST_F(EditorActivatorLayoutTest,
       RepeatedDungeonActivationRefreshesLazyDockingForActiveSession) {
  RegisterDungeonPanel(0, LayoutPresets::Panels::kDungeonWorkbench,
                       &session_zero_workbench_visible_);
  Editor* dungeon_editor = editor_set_.GetEditor(EditorType::kDungeon);
  ASSERT_NE(dungeon_editor, nullptr);

  activator_.SwitchToEditor(EditorType::kDungeon, true);
  ASSERT_TRUE(layout_manager_.IsLayoutInitialized(EditorType::kDungeon));

  window_manager_.RegisterSession(1);
  RegisterDungeonPanel(1, LayoutPresets::Panels::kDungeonWorkbench,
                       &session_one_workbench_visible_);
  RegisterDungeonPanel(1, LayoutPresets::Panels::kDungeonObjectSelector,
                       &session_one_object_selector_visible_);
  window_manager_.SetActiveSession(1);

  activator_.SwitchToEditor(EditorType::kDungeon, true);

  EXPECT_TRUE(layout_manager_.DockDefaultPositionOnFirstOpen(
      1, LayoutPresets::Panels::kDungeonObjectSelector));
}

TEST_F(EditorActivatorLayoutTest,
       DeactivatingForegroundEditorRefreshesFallbackLayoutContext) {
  RegisterDungeonPanel(0, LayoutPresets::Panels::kDungeonWorkbench,
                       &session_zero_workbench_visible_);
  RegisterPanel(0, LayoutPresets::Panels::kOverworldCanvas, "Overworld",
                &overworld_canvas_visible_);
  RegisterPanel(0, LayoutPresets::Panels::kOverworldTile16Selector, "Overworld",
                &overworld_tile_selector_visible_);
  RegisterPanel(0, LayoutPresets::Panels::kOverworldMapProperties, "Overworld",
                &overworld_properties_visible_);

  auto* dungeon_editor = editor_set_.GetDungeonEditor();
  auto* overworld_editor = editor_set_.GetOverworldEditor();
  ASSERT_NE(dungeon_editor, nullptr);
  ASSERT_NE(overworld_editor, nullptr);

  activator_.SwitchToEditor(EditorType::kDungeon, true);
  activator_.SwitchToEditor(EditorType::kOverworld, true);
  ASSERT_EQ(window_manager_.GetActiveCategory(), "Overworld");

  window_manager_.RegisterSession(1);
  RegisterDungeonPanel(1, LayoutPresets::Panels::kDungeonWorkbench,
                       &session_one_workbench_visible_);
  RegisterDungeonPanel(1, LayoutPresets::Panels::kDungeonObjectSelector,
                       &session_one_object_selector_visible_);
  window_manager_.SetActiveSession(1);

  activator_.SwitchToEditor(EditorType::kOverworld);

  EXPECT_EQ(window_manager_.GetActiveCategory(), "Dungeon");
  EXPECT_TRUE(layout_manager_.DockDefaultPositionOnFirstOpen(
      1, LayoutPresets::Panels::kDungeonObjectSelector));
}

TEST_F(EditorActivatorLayoutTest,
       DeferredLayoutInitializationDoesNotCrossRomSessions) {
  RegisterDungeonPanel(0, LayoutPresets::Panels::kDungeonWorkbench,
                       &session_zero_workbench_visible_);
  ASSERT_NE(editor_set_.GetDungeonEditor(), nullptr);

  defer_layout_actions_ = true;
  activator_.SwitchToEditor(EditorType::kDungeon, true);
  ASSERT_EQ(deferred_layout_actions_.size(), 1u);
  EXPECT_FALSE(layout_manager_.IsLayoutInitialized(EditorType::kDungeon));

  window_manager_.RegisterSession(1);
  window_manager_.SetActiveSession(1);
  auto action = std::move(deferred_layout_actions_.front());
  deferred_layout_actions_.clear();
  action();

  EXPECT_FALSE(layout_manager_.IsLayoutInitialized(EditorType::kDungeon));
}

TEST_F(EditorActivatorLayoutTest, DeferredEditorSwitchDoesNotCrossRomSessions) {
  RegisterDungeonPanel(0, LayoutPresets::Panels::kDungeonWorkbench,
                       &session_zero_workbench_visible_);
  Editor* dungeon_editor = editor_set_.GetEditor(EditorType::kDungeon);
  ASSERT_NE(dungeon_editor, nullptr);
  dungeon_editor->set_active(false);

  ImGui::EndFrame();
  defer_layout_actions_ = true;
  activator_.SwitchToEditor(EditorType::kDungeon, true);
  ASSERT_EQ(deferred_layout_actions_.size(), 1u);

  window_manager_.RegisterSession(1);
  window_manager_.SetActiveSession(1);
  ImGui::NewFrame();
  auto action = std::move(deferred_layout_actions_.front());
  deferred_layout_actions_.clear();
  action();

  EXPECT_FALSE(*dungeon_editor->active());
  EXPECT_FALSE(layout_manager_.IsLayoutInitialized(EditorType::kDungeon));
}

TEST_F(EditorActivatorLayoutTest, PlanningSwitchFromDashboardShowsPlanning) {
  bool overview_visible = false;
  RegisterPanel(0, "planning.overview", "Planning", &overview_visible);
  window_manager_.SetActiveCategory("Dashboard");
  materialize_on_switch_ = true;

  activator_.SwitchToEditor(EditorType::kPlanning, true);

  Editor* planning = editor_set_.GetEditor(EditorType::kPlanning);
  ASSERT_NE(planning, nullptr);
  EXPECT_TRUE(*planning->active());
  EXPECT_EQ(window_manager_.GetActiveCategory(), "Planning");

  activator_.SwitchToEditor(EditorType::kPlanning, true);

  EXPECT_TRUE(*planning->active());
  EXPECT_EQ(window_manager_.GetActiveCategory(), "Planning");
  EXPECT_EQ(std::count(editor_set_.active_editors_.begin(),
                       editor_set_.active_editors_.end(), planning),
            1);
}

TEST_F(EditorActivatorLayoutTest,
       JumpToCustomSheetEventActivatesGraphicsAndFocusesBrowser) {
  namespace fs = std::filesystem;
  const fs::path temp_root =
      fs::temp_directory_path() /
      ("yaze_activator_custom_sheet_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(temp_root / "Data/graphics/custom");
  {
    std::ofstream bin(temp_root / "Data/graphics/custom/alpha.bin",
                      std::ios::binary);
    std::vector<uint8_t> zeros(4096, 0);
    bin.write(reinterpret_cast<const char*>(zeros.data()), zeros.size());
  }
  {
    std::ofstream mf(temp_root / core::CustomGfxManifest::kDefaultRelativePath);
    mf << R"json({
      "schema_version": 2,
      "assets": [{
        "id": "boss_alpha",
        "label": "Boss Alpha",
        "category": "bosses",
        "bpp": 4,
        "yaze_4bpp_bin": "Data/graphics/custom/alpha.bin",
        "tile_layout": {"pages": [{"offset": 0, "hex": "00", "label": "P0"}]}
      }]
    })json";
  }

  project::YazeProject proj;
  proj.filepath = (temp_root / "project.yaze").string();
  proj.code_folder = temp_root.string();
  proj.name = "Activator Custom Sheet Test";
  ASSERT_TRUE(proj.Save().ok());

  EditorDependencies editor_deps;
  editor_deps.window_manager = &window_manager_;
  editor_deps.project = &proj;
  editor_deps.session_id = 0;
  editor_set_.ApplyDependencies(editor_deps);

  absl::Cleanup cleanup([&]() {
    editor_deps.project = nullptr;
    editor_set_.ApplyDependencies(editor_deps);
    std::error_code ec;
    fs::remove_all(temp_root, ec);
  });

  bool sheet_browser_visible = false;
  RegisterPanel(0, "graphics.sheet_browser_v2", "Graphics",
                &sheet_browser_visible);
  auto* gfx_editor = editor_set_.GetGraphicsEditor();
  ASSERT_NE(gfx_editor, nullptr);
  gfx_editor->Initialize();

  EventBus bus;
  ToastManager toast_manager;
  EditorActivator::Dependencies custom_deps;
  custom_deps.window_manager = &window_manager_;
  custom_deps.layout_manager = &layout_manager_;
  custom_deps.toast_manager = &toast_manager;
  custom_deps.event_bus = &bus;
  custom_deps.get_current_editor_set = [this]() {
    return &editor_set_;
  };
  custom_deps.get_current_session_id = [this]() {
    return window_manager_.GetActiveSessionId();
  };
  custom_deps.ensure_editor_assets_loaded = [](EditorType) {
    return absl::OkStatus();
  };
  EditorActivator custom_activator;
  custom_activator.Initialize(custom_deps);

  window_manager_.CloseWindow(0, "graphics.sheet_browser_v2");
  ASSERT_FALSE(window_manager_.IsWindowOpen(0, "graphics.sheet_browser_v2"));

  bus.Publish(
      JumpToCustomSheetRequestEvent::Create("boss_alpha", std::nullopt, false));

  EXPECT_TRUE(*gfx_editor->active());
  EXPECT_EQ(window_manager_.GetActiveCategory(), "Graphics");
  EXPECT_TRUE(window_manager_.IsWindowOpen(0, "graphics.sheet_browser_v2"));
  ASSERT_NE(gfx_editor->sheet_browser_panel(), nullptr);
  EXPECT_EQ(gfx_editor->sheet_browser_panel()->selected_custom_asset_id(),
            "boss_alpha");
  EXPECT_TRUE(toast_manager.GetHistory().empty());

  // Missing and empty targets must warn/ignore gracefully without crashing.
  window_manager_.CloseWindow(0, "graphics.sheet_browser_v2");
  bus.Publish(JumpToCustomSheetRequestEvent::Create("", std::nullopt, false));
  EXPECT_FALSE(window_manager_.IsWindowOpen(0, "graphics.sheet_browser_v2"));
  EXPECT_TRUE(toast_manager.GetHistory().empty());

  bus.Publish(JumpToCustomSheetRequestEvent::Create("missing_sheet",
                                                    std::nullopt, false));
  EXPECT_FALSE(window_manager_.IsWindowOpen(0, "graphics.sheet_browser_v2"));
  ASSERT_FALSE(toast_manager.GetHistory().empty());
}

TEST_F(EditorActivatorLayoutTest,
       JumpToSpriteDirectoryAndStoryEventOpenExpectedPanels) {
  bool sprite_directory_visible = false;
  bool story_graph_visible = false;
  RegisterPanel(0, "sprite.directory", "Sprite", &sprite_directory_visible);
  RegisterPanel(0, "oracle.story_event_graph", "Agent", &story_graph_visible);

  auto* sprite_editor = editor_set_.GetSpriteEditor();
  ASSERT_NE(sprite_editor, nullptr);

  EventBus bus;
  ToastManager toast_manager;
  bool prepared_sprite = false;
  EditorActivator::Dependencies nav_deps;
  nav_deps.window_manager = &window_manager_;
  nav_deps.layout_manager = &layout_manager_;
  nav_deps.toast_manager = &toast_manager;
  nav_deps.event_bus = &bus;
  nav_deps.get_current_editor_set = [this]() {
    return &editor_set_;
  };
  nav_deps.get_current_session_id = [this]() {
    return window_manager_.GetActiveSessionId();
  };
  nav_deps.ensure_editor_assets_loaded = [&](EditorType type) {
    if (type == EditorType::kSprite) {
      prepared_sprite = true;
    }
    return absl::OkStatus();
  };
  EditorActivator nav_activator;
  nav_activator.Initialize(nav_deps);

  bus.Publish(JumpToSpriteDirectoryRequestEvent::Create(0x30));
  EXPECT_TRUE(prepared_sprite);
  EXPECT_TRUE(*sprite_editor->active());
  EXPECT_EQ(window_manager_.GetActiveCategory(), "Sprite");
  EXPECT_TRUE(window_manager_.IsWindowOpen(0, "sprite.directory"));
  EXPECT_EQ(sprite_editor->selected_directory_sprite(), 0x30);
  EXPECT_TRUE(toast_manager.GetHistory().empty());

  // Out-of-range sprite IDs warn without changing selection.
  bus.Publish(JumpToSpriteDirectoryRequestEvent::Create(0x1FF));
  EXPECT_EQ(sprite_editor->selected_directory_sprite(), 0x30);
  ASSERT_FALSE(toast_manager.GetHistory().empty());
  EXPECT_EQ(toast_manager.GetHistory().front().type, ToastType::kWarning);

  // Story event jump opens the Story Event Graph panel.
  ASSERT_FALSE(window_manager_.IsWindowOpen(0, "oracle.story_event_graph"));
  bus.Publish(JumpToStoryEventRequestEvent::Create("EV-011"));
  EXPECT_TRUE(window_manager_.IsWindowOpen(0, "oracle.story_event_graph"));
}

}  // namespace
}  // namespace yaze::editor
