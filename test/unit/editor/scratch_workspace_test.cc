#include "app/editor/overworld/scratch_workspace.h"

#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/scratch_space_panel.h"
#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"
#include "app/editor/overworld/ui/tiles/scratch_space.h"
#include "app/editor/registry/content_registry.h"
#include "app/gui/automation/widget_id_registry.h"
#include "test_utils/overworld_model_test_peer.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/gfx/resource/arena.h"
#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {

class OverworldScratchTestPeer {
 public:
  static void Seed(OverworldEditor& e) {
    if (!e.tile_painting_)
      e.InitTilePaintingManager();
    auto& book = e.scratch_workspace_;
    ASSERT_TRUE(book.Stamp({4, 1, {1, 2, 3, 4}}, 0, 0).ok());
    for (int i = 0; i < 2; ++i) {
      ScratchPatternAnnotation a;
      a.name = i ? "Salmon" : "Willow";
      a.x = i * 2;
      a.y = 0;
      a.width = 2;
      a.height = 1;
      ASSERT_TRUE(book.AddPattern(a).ok());
    }
    ASSERT_TRUE(e.RebuildScratchBitmapFromTileData().ok());
  }
  static absl::Status Load(OverworldEditor& editor,
                           const std::filesystem::path& path) {
    const auto status = editor.scratch_workspace_.Load(path);
    if (status.ok()) {
      editor.scratch_path_ = path;
      editor.scratch_initialized_ = true;
    }
    return status;
  }
  static absl::Status Capture(OverworldEditor& editor, const TileBrush& brush) {
    editor.BeginScratchEdit();
    const auto status = editor.scratch_workspace_.Capture(brush, 0x12);
    editor.FinishScratchEdit("Capture scratch test layout");
    return status;
  }
  static absl::Status CopyBrush(OverworldEditor& editor) {
    return editor.LoadScratchToSelection();
  }
  static const ScratchWorkspaceState& State(const OverworldEditor& editor) {
    return editor.scratch_workspace_.state();
  }
  static absl::Status BuildPreview(OverworldEditor& editor) {
    return editor.RebuildScratchBitmapFromTileData();
  }
  static const gfx::Bitmap& Preview(const OverworldEditor& editor) {
    return editor.scratch_bitmap_;
  }
  static absl::Status PrepareUi(OverworldEditor& editor) {
    editor.map_blockset_loaded_ = true;
    editor.tile16_blockset_.tile_size = {16, 16};
    editor.tile16_blockset_.map_size = {8, 2};
    std::vector<uint8_t> pixels(128 * 32);
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 128; ++x)
        pixels[y * 128 + x] = (y / 16) * 8 + x / 16;
    editor.tile16_blockset_.atlas.Create(128, 32, 8, pixels);
    gfx::SnesPalette palette;
    for (int i = 0; i < 16; ++i)
      palette.AddColor(gfx::SnesColor(i * 8, i * 8, i * 8));
    editor.tile16_blockset_.atlas.SetPalette(palette);
    editor.current_tile16_ = 7;
    editor.scratch_canvas_.set_global_scale(1.5f);
    editor.scratch_canvas_.set_scrolling(ImVec2(-16, -8));
    return editor.scratch_workspace_.Resize(4, 2);
  }
  static absl::Status Draw(OverworldEditor& editor) {
    return editor.DrawScratchSpace();
  }
  static ImVec2 CellCenter(OverworldEditor& editor, int x, int y) {
    const auto& canvas = editor.scratch_canvas_;
    const auto origin = canvas.zero_point();
    const auto scroll = canvas.scrolling();
    const float scale = canvas.GetGlobalScale();
    return ImVec2(origin.x + scroll.x + 2 + (x + 0.5f) * 16 * scale,
                  origin.y + scroll.y + 2 + (y + 0.5f) * 16 * scale);
  }
  static int CurrentTile(const OverworldEditor& editor) {
    return editor.current_tile16_;
  }
  static void SetCurrentTile(OverworldEditor& editor, int id) {
    editor.current_tile16_ = id;
  }
  static gfx::Bitmap& Atlas(OverworldEditor& editor) {
    return editor.tile16_blockset_.atlas;
  }
  static const TileBrush* SelectionBrush(const OverworldEditor& editor) {
    return editor.selection_brush();
  }
  static bool ScratchSelecting(const OverworldEditor& editor) {
    return editor.scratch_selecting_;
  }
  static bool ScratchSelectActive(const OverworldEditor& editor) {
    return editor.scratch_select_active_;
  }
  static ImVec2 ScratchSelectMin(const OverworldEditor& editor) {
    return editor.scratch_select_min_;
  }
  static ImVec2 ScratchSelectMax(const OverworldEditor& editor) {
    return editor.scratch_select_max_;
  }
  static void SetCurrentMap(OverworldEditor& editor, int map_id) {
    editor.current_map_ = map_id;
  }
  static void ClearSelectionBrush(OverworldEditor& editor) {
    editor.ClearSelectionBrush();
  }
  static void SetScratchSelectionRect(OverworldEditor& editor, int min_x,
                                      int min_y, int max_x, int max_y) {
    editor.scratch_select_active_ = true;
    editor.scratch_select_min_ =
        ImVec2(static_cast<float>(min_x), static_cast<float>(min_y));
    editor.scratch_select_max_ =
        ImVec2(static_cast<float>(max_x), static_cast<float>(max_y));
  }
  static const gui::Canvas& ScratchCanvas(const OverworldEditor& editor) {
    return editor.scratch_canvas_;
  }
  static const std::filesystem::path& ScratchPath(
      const OverworldEditor& editor) {
    return editor.scratch_path_;
  }
  static bool ScratchDirty(const OverworldEditor& editor) {
    return editor.scratch_space_dirty_;
  }
  static EditingMode CurrentMode(const OverworldEditor& editor) {
    return editor.current_mode;
  }
};

namespace {

TEST(ScratchWorkspaceTest, CaptureKeepsOtherPagesAndCopiesRowMajorBrush) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Stamp({1, 1, {10}}, 0, 0).ok());
  const uint64_t original = workspace.current().id;
  ASSERT_TRUE(workspace.Capture({3, 2, {1, 2, 3, 4, 5, 6}}, 0x23).ok());
  EXPECT_NE(workspace.current().id, original);
  EXPECT_EQ(workspace.state().pages.size(), 2);
  EXPECT_EQ(workspace.current().source_map, 0x23);
  const auto brush = workspace.current().AsBrush();
  EXPECT_EQ(brush.width, 3);
  EXPECT_EQ(brush.height, 2);
  EXPECT_EQ(brush.tile_ids, (std::vector<int>{1, 2, 3, 4, 5, 6}));
  ASSERT_TRUE(workspace.Select(original));
  EXPECT_EQ(workspace.current().tile_data[0][0], 10);
}

TEST(ScratchWorkspaceTest, DuplicateIsIndependentAndUndoDoesNotRecycleIds) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Stamp({1, 1, {22}}, 0, 0).ok());
  const auto before = workspace.state();
  ASSERT_TRUE(workspace.AddPage(true).ok());
  const auto copied_id = workspace.current().id;
  ASSERT_TRUE(workspace.Stamp({1, 1, {33}}, 0, 0).ok());
  EXPECT_EQ(workspace.state().pages.front().tile_data[0][0], 22);
  workspace.Restore(before);
  ASSERT_TRUE(workspace.AddPage().ok());
  EXPECT_GT(workspace.current().id, copied_id);
}

TEST(ScratchWorkspaceTest, RemovingPagePreservesOtherIdsAndUndoRestoresIt) {
  ScratchWorkspace workspace;
  EXPECT_FALSE(workspace.DeletePage().ok());
  ASSERT_TRUE(workspace.AddPage().ok());
  const uint64_t removed = workspace.current().id;
  const auto before = workspace.state();
  ASSERT_TRUE(workspace.DeletePage().ok());
  EXPECT_EQ(workspace.current().id, 1);
  EXPECT_EQ(workspace.state().pages.size(), 1);
  workspace.Restore(before);
  EXPECT_EQ(workspace.current().id, removed);
  EXPECT_EQ(workspace.state().pages.size(), 2);
}

TEST(ScratchWorkspaceTest, StampClipsAtPageEdgeWithoutChangingSourceStride) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Resize(2, 3).ok());
  ASSERT_TRUE(workspace.Stamp({3, 2, {1, 2, 3, 4, 5, 6}}, 1, 1).ok());
  EXPECT_EQ(workspace.current().tile_data[1][1], 1);
  EXPECT_EQ(workspace.current().tile_data[1][2], 4);
  EXPECT_EQ(workspace.current().tile_data[0][2], 0);
  const auto before = workspace.state();
  EXPECT_FALSE(workspace.Stamp({1, 1, {9}}, -1, 1).ok());
  EXPECT_FALSE(workspace.Stamp({2, 2, {9}}, 0, 0).ok());
  EXPECT_TRUE(workspace.state() == before);
}

TEST(ScratchWorkspaceTest, ResizeRoundTripPreservesTemporarilyHiddenCells) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Stamp({1, 1, {0xABC}}, 15, 15).ok());
  ASSERT_TRUE(workspace.Resize(1, 1).ok());
  ASSERT_TRUE(workspace.Rename("Unplaced forest shrine").ok());
  ScratchWorkspace reopened;
  ASSERT_TRUE(reopened.Parse(workspace.Serialize()).ok());
  ASSERT_TRUE(reopened.Resize(16, 16).ok());
  EXPECT_EQ(reopened.current().name, "Unplaced forest shrine");
  EXPECT_EQ(reopened.current().tile_data[15][15], 0xABC);
}

TEST(ScratchWorkspaceTest, ReadsLegacySinglePageWithoutReplacingIt) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace
                  .Parse(R"({"version":1,"name":"Old plan",
    "in_use":true,"width":2,"height":2,"tiles":[[7,8],[9,10]]})")
                  .ok());
  EXPECT_EQ(workspace.current().name, "Old plan");
  EXPECT_EQ(workspace.current().AsBrush().tile_ids,
            (std::vector<int>{7, 8, 9, 10}));
  const auto serialized = nlohmann::json::parse(workspace.Serialize());
  EXPECT_EQ(serialized["version"], 2);
  EXPECT_EQ(serialized["pages"].size(), 1);
}

TEST(ScratchWorkspaceTest, RejectsMalformedDataWithoutChangingWorkspace) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Stamp({1, 1, {13}}, 0, 0).ok());
  const auto before = workspace.state();
  for (const auto* contents :
       {R"({"version":1,"name":55,"width":1,"height":1,"tiles":[[1]]})",
        R"({"version":1,"width":0,"height":1,"tiles":[[1]]})",
        R"({"version":1,"width":2,"height":1,"tiles":[[1]]})",
        R"({"version":1,"width":1,"height":1,"tiles":[[-1]]})",
        R"({"version":1,"width":1,"height":1,"tiles":[[65536]]})",
        R"({"version":1,"width":1,"height":1,"tiles":[["1"]]})",
        R"({"version":7,"tiles":[]})"}) {
    EXPECT_FALSE(workspace.Parse(contents).ok()) << contents;
    EXPECT_TRUE(workspace.state() == before);
  }
  auto valid = nlohmann::json::parse(workspace.Serialize());
  valid["pages"].push_back(valid["pages"][0]);
  EXPECT_FALSE(workspace.Parse(valid.dump()).ok());
  EXPECT_TRUE(workspace.state() == before);
}

TEST(ScratchWorkspaceTest, BoundsPageCreationAndMetadataBeforeMutation) {
  ScratchWorkspace workspace;
  EXPECT_FALSE(workspace.Resize(33, 1).ok());
  EXPECT_FALSE(workspace.Rename("").ok());
  EXPECT_FALSE(workspace.Capture({33, 1, std::vector<int>(33, 1)}, 0).ok());
  EXPECT_EQ(workspace.state().pages.size(), 1);
  for (size_t i = 1; i < ScratchWorkspace::kMaxPages; ++i)
    ASSERT_TRUE(workspace.AddPage().ok());
  const auto before = workspace.state();
  EXPECT_FALSE(workspace.AddPage().ok());
  EXPECT_TRUE(workspace.state() == before);
}

class ScratchWorkspaceFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    static std::atomic<int> sequence{0};
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    directory_ = std::filesystem::temp_directory_path() /
                 ("yaze-scratch-test-" + std::to_string(stamp) + "-" +
                  std::to_string(sequence++));
    ASSERT_TRUE(std::filesystem::create_directory(directory_));
    path_ = directory_ / "ScratchPad.dat";
  }
  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }
  std::string Read() const {
    std::ifstream input(path_, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(input)), {});
  }
  void Write(const std::string& contents) const {
    std::ofstream output(path_, std::ios::binary);
    output << contents;
  }
  std::filesystem::path directory_;
  std::filesystem::path path_;
};

TEST_F(ScratchWorkspaceFileTest, SavesAndReopensMultiplePagesAtomically) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Load(path_).ok());
  ASSERT_TRUE(workspace.Capture({2, 1, {0x88, 0x99}}, 0x10).ok());
  ASSERT_TRUE(workspace.Save(path_).ok());
  ScratchWorkspace reopened;
  ASSERT_TRUE(reopened.Load(path_).ok());
  EXPECT_TRUE(reopened.state() == workspace.state());
  std::vector<std::filesystem::path> artifacts;
  for (const auto& entry : std::filesystem::directory_iterator(directory_)) {
    if (entry.path().filename() != core::kSourceArtifactPublicationLockBasename)
      artifacts.push_back(entry.path().filename());
  }
  EXPECT_EQ(artifacts, (std::vector<std::filesystem::path>{path_.filename()}));
}

TEST_F(ScratchWorkspaceFileTest, FailedLoadCannotOverwriteRecoveryFile) {
  const std::string original = "invalid scratch recovery data";
  Write(original);
  ScratchWorkspace workspace;
  EXPECT_FALSE(workspace.Load(path_).ok());
  ASSERT_TRUE(workspace.AddPage().ok());
  EXPECT_FALSE(workspace.Save(path_).ok());
  EXPECT_EQ(Read(), original);
}

TEST_F(ScratchWorkspaceFileTest, ConcurrentSessionDoesNotOverwriteSavedPages) {
  ScratchWorkspace first;
  ScratchWorkspace second;
  ASSERT_TRUE(first.Load(path_).ok());
  ASSERT_TRUE(second.Load(path_).ok());
  ASSERT_TRUE(second.Capture({1, 1, {9}}, 3).ok());
  ASSERT_TRUE(second.Save(path_).ok());
  const auto other_contents = Read();
  ASSERT_TRUE(first.Capture({1, 1, {5}}, 4).ok());
  EXPECT_EQ(first.Save(path_).code(), absl::StatusCode::kAborted);
  EXPECT_EQ(first.current().tile_data[0][0], 5);
  EXPECT_EQ(Read(), other_contents);
}

TEST_F(ScratchWorkspaceFileTest,
       EditorCopiesRealClipboardAndReplaysUndoHistory) {
  SharedClipboard clipboard;
  EditorDependencies dependencies;
  dependencies.shared_clipboard = &clipboard;
  OverworldEditor editor(nullptr, dependencies);
  ASSERT_TRUE(OverworldScratchTestPeer::Load(editor, path_).ok());
  ASSERT_TRUE(
      OverworldScratchTestPeer::Capture(editor, {3, 2, {1, 2, 3, 4, 5, 6}})
          .ok());
  EXPECT_TRUE(editor.HasPendingProjectDraftChanges());
  ASSERT_TRUE(OverworldScratchTestPeer::CopyBrush(editor).ok());
  EXPECT_TRUE(clipboard.has_overworld_tile16);
  EXPECT_EQ(clipboard.overworld_width, 3);
  EXPECT_EQ(clipboard.overworld_height, 2);
  EXPECT_EQ(clipboard.overworld_tile16_ids,
            (std::vector<int>{1, 2, 3, 4, 5, 6}));
  ASSERT_TRUE(OverworldScratchTestPeer::BuildPreview(editor).ok());
  EXPECT_EQ(OverworldScratchTestPeer::Preview(editor).width(), 48);
  EXPECT_EQ(OverworldScratchTestPeer::Preview(editor).height(), 32);
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(OverworldScratchTestPeer::State(editor).pages.size(), 1);
  EXPECT_FALSE(editor.HasPendingProjectDraftChanges());
  ASSERT_TRUE(editor.Redo().ok());
  EXPECT_EQ(OverworldScratchTestPeer::State(editor).pages.size(), 2);
  ScratchWorkspace reopened;
  ASSERT_TRUE(reopened.Load(path_).ok());
  EXPECT_EQ(reopened.current().AsBrush().tile_ids,
            (std::vector<int>{1, 2, 3, 4, 5, 6}));
}

TEST_F(ScratchWorkspaceFileTest,
       FailedEditorAutosaveProtectsCloseAndNormalSave) {
  OverworldEditor editor(nullptr);
  ASSERT_TRUE(OverworldScratchTestPeer::Load(editor, path_).ok());
  ScratchWorkspace other;
  ASSERT_TRUE(other.Load(path_).ok());
  ASSERT_TRUE(other.Rename("Other session").ok());
  ASSERT_TRUE(other.Save(path_).ok());
  const auto other_contents = Read();
  ASSERT_TRUE(OverworldScratchTestPeer::Capture(editor, {1, 1, {45}}).ok());
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_TRUE(editor.HasPendingProjectDraftChanges());
  EXPECT_EQ(editor.Save().code(), absl::StatusCode::kAborted);
  EXPECT_EQ(Read(), other_contents);
  ASSERT_TRUE(editor.Redo().ok());
  EXPECT_EQ(OverworldScratchTestPeer::State(editor).pages.size(), 2);
  EXPECT_TRUE(editor.HasPendingProjectDraftChanges());
}

class ScratchWorkspaceUiTest : public ScratchWorkspaceFileTest {
 protected:
  float width_ = 1100;
  void click(const char* label) {
    auto& reg = gui::WidgetIdRegistry::Instance();
    auto paths = reg.FindWidgets(std::string("*") + label + "*");
    ASSERT_EQ(paths.size(), 1u) << label;
    const auto w = reg.GetWidgetInfo(paths[0]);
    ASSERT_TRUE(w && w->visible && w->enabled && w->bounds.valid);
    auto b = w->bounds;
    ImVec2 mid((b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2);
    ASSERT_LT(mid.x, 10 + width_);

    Frame(mid);
    Frame(mid, true);
    Frame(mid);
    Frame({-100, -100});
  }
  void SetUp() override {
    ScratchWorkspaceFileTest::SetUp();
    gfx::Arena::Get().ClearTextureQueue();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1200, 1000);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigInputTrickleEventQueue = false;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    editor_ = std::make_unique<OverworldEditor>(nullptr);
    ASSERT_TRUE(OverworldScratchTestPeer::Load(*editor_, path_).ok());
    ASSERT_TRUE(OverworldScratchTestPeer::PrepareUi(*editor_).ok());
    Frame(ImVec2(-100, -100));
    Frame(ImVec2(-100, -100));
  }
  void TearDown() override {
    ContentRegistry::Context::SetEditorWindowContext("Overworld", nullptr);
    gui::WidgetIdRegistry::Instance().Clear();
    gfx::Arena::Get().ClearTextureQueue();
    editor_.reset();
    ImGui::DestroyContext();
    ScratchWorkspaceFileTest::TearDown();
  }
  void Frame(ImVec2 mouse, bool left = false, bool right = false,
             bool middle = false, float wheel = 0.0f, bool ctrl = false,
             bool space = false) {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, right);
    io.AddMouseButtonEvent(ImGuiMouseButton_Middle, middle);
    io.AddKeyEvent(ImGuiMod_Ctrl, ctrl);
    io.AddKeyEvent(ImGuiKey_Space, space);
    if (wheel != 0.0f) {
      io.AddMouseWheelEvent(0.0f, wheel);
    }
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width_, 950), ImGuiCond_Always);
    ImGui::Begin("ScratchMouseHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    EXPECT_TRUE(OverworldScratchTestPeer::Draw(*editor_).ok());
    ImGui::End();
    ImGui::Render();
  }
  void PressKey(ImGuiKey key, const char* text = nullptr) {
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(key, true);
    if (text && *text) {
      io.AddInputCharactersUTF8(text);
    }
    Frame(ImVec2(-100, -100));
    io.AddKeyEvent(key, false);
    Frame(ImVec2(-100, -100));
  }
  std::unique_ptr<OverworldEditor> editor_;
};

TEST_F(ScratchWorkspaceUiTest, TwoBrushesAndExplicitPickPreserveLayout) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  const auto original = Peer::State(*editor_);
  width_ = 375;
  Frame({-100, -100});
  Frame({-100, -100});
  click("Willow");
  ASSERT_NE(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::SelectionBrush(*editor_)->tile_ids, (std::vector<int>{1, 2}));
  click("Salmon");
  ASSERT_NE(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::SelectionBrush(*editor_)->tile_ids, (std::vector<int>{3, 4}));
  editor_->RequestTile16Selection(Peer::CurrentTile(*editor_));
  Frame({-100, -100});
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
  click("ScratchLayoutToggle");
  click("ScratchLayoutToggle");
  click("Willow");
  ASSERT_NE(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::SelectionBrush(*editor_)->tile_ids, (std::vector<int>{1, 2}));
  EXPECT_EQ(Peer::State(*editor_), original);
}

TEST_F(ScratchWorkspaceUiTest, LayoutToolsExpandWithoutEditingThePage) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  const auto saved = Peer::State(*editor_);
  auto& registry = gui::WidgetIdRegistry::Instance();
  const auto visible = [&](const char* name) {
    registry.Clear();
    Frame({-100, -100});
    const auto item =
        registry.GetWidgetInfo(std::string("Overworld/Scratch/button:") + name);
    return item && item->visible && item->bounds.valid;
  };
  width_ = 350;
  Frame({-100, -100});
  click("ScratchLayoutToggle");
  EXPECT_TRUE(visible("UseScratchAsBrush"));
  EXPECT_TRUE(visible("ZoomFit"));
  EXPECT_FALSE(visible("ClearScratchPage"));
  EXPECT_FALSE(visible("Grid8x8"));
  EXPECT_FALSE(visible("ScratchMapLock"));
  click("ScratchPreviewOptions");
  EXPECT_TRUE(visible("ScratchMapLock"));
  click("ScratchPreviewOptions");
  click("ScratchViewOptions");
  EXPECT_TRUE(visible("Grid8x8"));
  click("ScratchViewOptions");
  click("ScratchPageTools");
  EXPECT_TRUE(visible("ClearScratchPage"));
  click("ScratchPageTools");
  width_ = 960;
  Frame({-100, -100});
  EXPECT_FALSE(visible("ClearScratchPage"));
  EXPECT_TRUE(visible("SaveScratchPage"));
  EXPECT_EQ(Peer::State(*editor_), saved);
}

TEST_F(ScratchWorkspaceUiTest, PropertiesKeepPickEscapeAndRevealGraphics) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  zelda3::Overworld world(&rom);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(world, 192);
  zelda3::OverworldModelTestPeer::SetLoaded(world, true);
  MapPropertiesSystem props(&world, &rom);
  OverworldSidebar sidebar(&world, &rom, &props);
  int layer = 0, map = 0, story = 0;
  bool locked = false, bg = false, overlay = false;
  auto& registry = gui::WidgetIdRegistry::Instance();
  auto draw = [&](ImVec2 mouse, bool down) {
    registry.Clear();
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({10, 10});
    ImGui::SetNextWindowSize({330, 940});
    ImGui::Begin("MapPropertiesHost");
    sidebar.Draw(layer, map, locked, story, bg, overlay);
    ImGui::End();
    ImGui::Render();
  };
  auto press = [&](const char* label) {
    const auto paths = registry.FindWidgets(std::string("*") + label);
    ASSERT_EQ(paths.size(), 1u) << label;
    const auto item = registry.GetWidgetInfo(paths.front());
    ASSERT_TRUE(item && item->visible && item->bounds.valid);
    const auto& b = item->bounds;
    const ImVec2 point((b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2);
    draw(point, false);
    draw(point, true);
    draw(point, false);
    draw({-100, -100}, false);
  };
  sidebar.SetTile16SourcePickMode(true);
  draw({-100, -100}, false);
  draw({-100, -100}, false);
  EXPECT_FALSE(registry.GetWidgetInfo("OverworldSidebar/field:AreaGfx"));
  press("StopTile16Pick");
  EXPECT_FALSE(sidebar.tile16_source_pick_mode());
  press("MapGraphics");
  EXPECT_TRUE(registry.GetWidgetInfo("OverworldSidebar/field:AreaGfx"));
  press("MapGraphics");
  EXPECT_FALSE(registry.GetWidgetInfo("OverworldSidebar/field:AreaGfx"));
  EXPECT_EQ(map, 0);
  EXPECT_FALSE(locked || bg || overlay);
}

TEST_F(ScratchWorkspaceUiTest, ResizeSidebarPaintPickAndUndo) {
  width_ = 350;
  Frame({-100, -100});
  Frame({-100, -100});
  click("ScratchLayoutToggle");
  for (float width : {350.f, 425.f, 510.f, 1100.f, 385.f}) {
    SCOPED_TRACE(width);
    width_ = width;
    Frame({-100, -100});
    Frame({-100, -100});
    auto cell = OverworldScratchTestPeer::CellCenter(*editor_, 1, 0);
    ASSERT_GT(cell.x, 10);
    ASSERT_LT(cell.x, 10 + width);
    ASSERT_GT(cell.y, 10);
    ASSERT_LT(cell.y, 960);
    OverworldScratchTestPeer::SetCurrentTile(*editor_, 7);
    Frame(cell);
    Frame(cell, true);
    Frame(cell);
    ASSERT_EQ(
        OverworldScratchTestPeer::State(*editor_).pages.front().tile_data[1][0],
        7);
    OverworldScratchTestPeer::SetCurrentTile(*editor_, 3);
    Frame(cell, false, true);
    Frame(cell);
    EXPECT_EQ(OverworldScratchTestPeer::CurrentTile(*editor_), 7);
    ASSERT_TRUE(editor_->Undo().ok());
    ASSERT_EQ(
        OverworldScratchTestPeer::State(*editor_).pages.front().tile_data[1][0],
        0);
  }
}

TEST_F(ScratchWorkspaceUiTest,
       RealMousePaintDragAndPickUseScrolledScaledCanvas) {
  auto first = OverworldScratchTestPeer::CellCenter(*editor_, 1, 0);
  Frame(first);
  Frame(first, true);
  auto second = OverworldScratchTestPeer::CellCenter(*editor_, 2, 0);
  Frame(second, true);
  Frame(second);
  const auto& page = OverworldScratchTestPeer::State(*editor_).pages.front();
  EXPECT_EQ(page.tile_data[1][0], 7);
  EXPECT_EQ(page.tile_data[2][0], 7);
  EXPECT_EQ(page.tile_data[0][0], 0);
  OverworldScratchTestPeer::SetCurrentTile(*editor_, 3);
  Frame(second, false, true);
  Frame(second);
  EXPECT_EQ(OverworldScratchTestPeer::CurrentTile(*editor_), 7);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(
      OverworldScratchTestPeer::State(*editor_).pages.front().tile_data[1][0],
      0);
  EXPECT_EQ(
      OverworldScratchTestPeer::State(*editor_).pages.front().tile_data[2][0],
      0);
}

TEST_F(ScratchWorkspaceUiTest,
       PixelAndPaletteChangesRefreshWithoutAtlasCreate) {
  ASSERT_TRUE(OverworldScratchTestPeer::Capture(*editor_, {1, 1, {7}}).ok());
  Frame(ImVec2(-100, -100));
  EXPECT_EQ(OverworldScratchTestPeer::Preview(*editor_).vector()[0], 7);
  auto& atlas = OverworldScratchTestPeer::Atlas(*editor_);
  const auto generation = atlas.generation();
  auto pixels = atlas.vector();
  for (int y = 0; y < 16; ++y)
    for (int x = 112; x < 128; ++x)
      pixels[y * 128 + x] = 5;
  atlas.set_data(pixels);
  auto palette = atlas.palette();
  palette[5].set_snes(0x001F);
  atlas.SetPalette(palette);
  ASSERT_EQ(atlas.generation(), generation);
  Frame(ImVec2(-100, -100));
  EXPECT_EQ(OverworldScratchTestPeer::Preview(*editor_).vector()[0], 5);
  EXPECT_EQ(OverworldScratchTestPeer::Preview(*editor_).palette()[5].snes(),
            0x001F);
}

TEST_F(ScratchWorkspaceUiTest, RightClickDragReleasesOutsideCanvasCleanly) {
  auto start = OverworldScratchTestPeer::CellCenter(*editor_, 0, 0);
  Frame(start, false, true);
  EXPECT_TRUE(OverworldScratchTestPeer::ScratchSelecting(*editor_));

  Frame(ImVec2(1500, 1500), false, true);
  EXPECT_TRUE(OverworldScratchTestPeer::ScratchSelecting(*editor_));
  Frame(ImVec2(1500, 1500), false, false);
  EXPECT_FALSE(OverworldScratchTestPeer::ScratchSelecting(*editor_));
  EXPECT_TRUE(OverworldScratchTestPeer::ScratchSelectActive(*editor_));
  EXPECT_EQ(OverworldScratchTestPeer::ScratchSelectMin(*editor_).x, 0);
  EXPECT_EQ(OverworldScratchTestPeer::ScratchSelectMin(*editor_).y, 0);
  EXPECT_EQ(OverworldScratchTestPeer::ScratchSelectMax(*editor_).x, 3);
  EXPECT_EQ(OverworldScratchTestPeer::ScratchSelectMax(*editor_).y, 1);
}

TEST_F(ScratchWorkspaceFileTest, RemovedFileAndNonFileTargetsRemainProtected) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Load(path_).ok());
  ASSERT_TRUE(workspace.Save(path_).ok());
  ASSERT_TRUE(std::filesystem::remove(path_));
  EXPECT_EQ(workspace.Save(path_).code(), absl::StatusCode::kAborted);
  ASSERT_TRUE(std::filesystem::create_directory(path_));
  EXPECT_FALSE(workspace.Load(path_).ok());
  EXPECT_FALSE(workspace.Save(path_).ok());
  EXPECT_TRUE(std::filesystem::is_directory(path_));
}

TEST(ScratchWorkspaceTest, LabelsPatternsAndTile16RoundTripInVersion2) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Rename("Lyra Sea Shoreline").ok());
  ASSERT_TRUE(
      workspace.Stamp({3, 2, {0x024, 0x025, 0x026, 0x034, 0x035, 0x036}}, 2, 1)
          .ok());
  ASSERT_TRUE(workspace
                  .SetPageMetadata(ScratchWorkspace::ParseTagsCsv(
                                       "lyra_sea, sand_grass, lyra_sea"),
                                   "Keep >= 2 tiles between inner sand/grass "
                                   "corners on Crescent Island")
                  .ok());

  ScratchTileLabel tile_lbl;
  tile_lbl.tile_id = 0x024;
  tile_lbl.name = "sand_grass_nw_outer";
  tile_lbl.category = "transition";
  tile_lbl.tags = {"sand", "grass"};
  tile_lbl.notes = "North-west sand to grass outer corner";
  tile_lbl.source_map = 0xA0;
  ASSERT_TRUE(workspace.SetTileLabel(tile_lbl).ok());

  ScratchPatternAnnotation pat;
  pat.name = "crescent_beach_nw_bend";
  pat.role = "corner";
  pat.x = 2;
  pat.y = 1;
  pat.width = 3;
  pat.height = 2;
  pat.tags = {"crescent_island", "shoreline"};
  pat.notes = "Never place inner corner adjacent to water edge";
  auto pat_id = workspace.AddPattern(pat);
  ASSERT_TRUE(pat_id.ok()) << pat_id.status();

  const auto hits = workspace.PatternsAtCell(3, 2);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0]->name, "crescent_beach_nw_bend");

  const auto pat_brush = workspace.current().PatternAsBrush(*hits[0]);
  EXPECT_EQ(pat_brush.width, 3);
  EXPECT_EQ(pat_brush.height, 2);
  EXPECT_EQ(pat_brush.tile_ids,
            (std::vector<int>{0x024, 0x025, 0x026, 0x034, 0x035, 0x036}));

  // Serialize keeps version == 2 and round-trips all metadata cleanly.
  const std::string serialized = workspace.Serialize();
  const auto parsed_json = nlohmann::json::parse(serialized);
  EXPECT_EQ(parsed_json["version"], 2);

  ScratchWorkspace reopened;
  ASSERT_TRUE(reopened.Parse(serialized).ok());
  EXPECT_TRUE(reopened.state() == workspace.state());
  ASSERT_NE(reopened.FindTileLabel(0x024), nullptr);
  EXPECT_EQ(reopened.FindTileLabel(0x024)->name, "sand_grass_nw_outer");
  ASSERT_NE(reopened.FindPattern(*pat_id), nullptr);
  EXPECT_EQ(reopened.FindPattern(*pat_id)->notes,
            "Never place inner corner adjacent to water edge");
}

TEST_F(ScratchWorkspaceFileTest, ExportsAndImportsAgentPatternBook) {
  ScratchWorkspace workspace;
  ASSERT_TRUE(workspace.Rename("Sand Grass Reference").ok());
  ASSERT_TRUE(workspace.Stamp({2, 2, {0x041, 0x042, 0x051, 0x052}}, 0, 0).ok());

  ScratchTileLabel l1;
  l1.tile_id = 0x041;
  l1.name = "sand_grass_tl";
  l1.category = "transition";
  ASSERT_TRUE(workspace.SetTileLabel(l1).ok());

  ScratchPatternAnnotation pat;
  pat.name = "sand_grass_2x2_corner";
  pat.role = "corner";
  pat.x = 0;
  pat.y = 0;
  pat.width = 2;
  pat.height = 2;
  pat.notes = "Canonical 2x2 sand-to-grass corner";
  ASSERT_TRUE(workspace.AddPattern(pat).ok());

  const auto book_path = directory_ / "scratch_patterns.json";
  ASSERT_TRUE(workspace.ExportPatternBook(book_path).ok());

  std::ifstream in(book_path);
  const auto json = nlohmann::json::parse(in);
  EXPECT_EQ(json["schema"], "yaze.overworld_pattern_book.v2");
  EXPECT_EQ(json["tile16_labels"]["0x041"]["name"], "sand_grass_tl");
  ASSERT_EQ(json["sets"].size(), 1u);
  EXPECT_EQ(json["sets"][0]["name"], "Sand Grass Reference");
  ASSERT_EQ(json["patterns"].size(), 1u);
  EXPECT_EQ(json["patterns"][0]["name"], "sand_grass_2x2_corner");
  EXPECT_EQ(json["patterns"][0]["tiles_hex"][0][0], "0x041");
  EXPECT_EQ(json["patterns"][0]["tile_legend"]["0x041"],
            "sand_grass_tl [transition]");

  // Import into a fresh workspace merges labels, layout, and pattern cleanly.
  ScratchWorkspace fresh;
  ASSERT_TRUE(fresh.ImportPatternBook(book_path).ok());
  ASSERT_NE(fresh.FindTileLabel(0x041), nullptr);
  EXPECT_EQ(fresh.FindTileLabel(0x041)->name, "sand_grass_tl");
  bool found_page = false;
  for (const auto& p : fresh.state().pages) {
    if (p.name == "Sand Grass Reference") {
      found_page = true;
      ASSERT_EQ(p.patterns.size(), 1u);
      EXPECT_EQ(p.patterns[0].name, "sand_grass_2x2_corner");
      EXPECT_EQ(p.tile_data[1][1], 0x052);
    }
  }
  EXPECT_TRUE(found_page);
}

TEST(OverworldScratchHelpersTest, PrefsClampRoundTripAndRejectsMalformed) {
  EXPECT_FLOAT_EQ(OverworldScratchPrefs::ClampPageListWidth(80.0f),
                  kMinScratchPageListWidth);
  EXPECT_FLOAT_EQ(OverworldScratchPrefs::ClampPageListWidth(900.0f),
                  kMaxScratchPageListWidth);
  EXPECT_FLOAT_EQ(OverworldScratchPrefs::ClampPageListWidth(
                      std::numeric_limits<float>::quiet_NaN()),
                  kDefaultScratchPageListWidth);
  EXPECT_FLOAT_EQ(OverworldScratchPrefs::ClampZoomScale(0.1f),
                  kMinScratchZoomScale);
  EXPECT_FLOAT_EQ(OverworldScratchPrefs::ClampZoomScale(10.0f),
                  kMaxScratchZoomScale);

  OverworldScratchPrefs prefs;
  prefs.page_list_width = 312.5f;
  prefs.zoom_mode = OverworldScratchZoomMode::k3x;
  prefs.custom_zoom = 3.0f;
  prefs.show_tile16_grid = false;
  prefs.show_tile8_grid = true;
  prefs.details_open = true;

  const std::string json_str = prefs.ToJsonString();
  const auto parsed = OverworldScratchPrefs::FromJsonString(json_str);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(*parsed, prefs);

  EXPECT_FALSE(OverworldScratchPrefs::FromJsonString("not json").ok());
  EXPECT_FALSE(OverworldScratchPrefs::FromJsonString(R"({"version":99})").ok());

  const auto clamped = OverworldScratchPrefs::FromJsonString(
      R"({"version":1,"page_list_width":10,"custom_zoom":99})");
  ASSERT_TRUE(clamped.ok());
  EXPECT_FLOAT_EQ(clamped->page_list_width, kMinScratchPageListWidth);
  EXPECT_FLOAT_EQ(clamped->custom_zoom, kMaxScratchZoomScale);
}

TEST_F(ScratchWorkspaceFileTest, SavesAndLoadsOverworldScratchPrefsAtomically) {
  const auto prefs_path = OverworldScratchPrefs::PrefsPathForScratchFile(path_);
  EXPECT_EQ(prefs_path, directory_ / "overworld_scratch_prefs.json");

  OverworldScratchPrefs prefs;
  prefs.page_list_width = 275.0f;
  prefs.zoom_mode = OverworldScratchZoomMode::k4x;
  prefs.custom_zoom = 4.0f;
  prefs.show_tile16_grid = true;
  prefs.show_tile8_grid = true;
  prefs.details_open = true;
  ASSERT_TRUE(prefs.Save(prefs_path).ok());

  const auto loaded = OverworldScratchPrefs::Load(prefs_path);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(*loaded, prefs);
}

TEST(OverworldScratchHelpersTest, ZoomAspectLockStepAndRawTileDump) {
  // Fit preserves strict 1:1 aspect ratio inside rectangular viewports.
  EXPECT_FLOAT_EQ(ResolveScratchZoomScale(OverworldScratchZoomMode::kFit, 2.0f,
                                          336.0f, 400.0f, 16, 16),
                  1.25f);
  EXPECT_FLOAT_EQ(ResolveScratchZoomScale(OverworldScratchZoomMode::kFit, 2.0f,
                                          800.0f, 272.0f, 16, 16),
                  1.0f);
  EXPECT_FLOAT_EQ(ResolveScratchZoomScale(OverworldScratchZoomMode::k1x, 2.0f,
                                          800.0f, 800.0f, 4, 4),
                  1.0f);
  EXPECT_FLOAT_EQ(ResolveScratchZoomScale(OverworldScratchZoomMode::k2x, 1.0f,
                                          800.0f, 800.0f, 4, 4),
                  2.0f);
  EXPECT_FLOAT_EQ(ResolveScratchZoomScale(OverworldScratchZoomMode::k3x, 1.0f,
                                          800.0f, 800.0f, 4, 4),
                  3.0f);
  EXPECT_FLOAT_EQ(ResolveScratchZoomScale(OverworldScratchZoomMode::k4x, 1.0f,
                                          800.0f, 800.0f, 4, 4),
                  4.0f);

  OverworldScratchZoomMode mode = OverworldScratchZoomMode::kFit;
  EXPECT_FLOAT_EQ(StepScratchZoom(1.0f, 1.0f, &mode), 2.0f);
  EXPECT_EQ(mode, OverworldScratchZoomMode::k2x);
  EXPECT_FLOAT_EQ(StepScratchZoom(2.0f, 1.0f, &mode), 3.0f);
  EXPECT_EQ(mode, OverworldScratchZoomMode::k3x);
  EXPECT_FLOAT_EQ(StepScratchZoom(4.0f, -1.0f, &mode), 3.0f);
  EXPECT_EQ(mode, OverworldScratchZoomMode::k3x);

  EXPECT_EQ(StepScratchPageIndex(0, 3, -1), 0);
  EXPECT_EQ(StepScratchPageIndex(0, 3, 1), 1);
  EXPECT_EQ(StepScratchPageIndex(2, 3, 1), 2);

  ScratchPage page;
  page.width = 3;
  page.height = 2;
  EXPECT_EQ(CountPopulatedScratchSlots(page), 0);
  EXPECT_EQ(FormatScratchPageSlotSummary(page), "3x2 · empty");

  page.in_use = true;
  page.tile_data[0][0] = 0x010;
  page.tile_data[1][0] = 0x011;
  page.tile_data[2][0] = 0x012;
  page.tile_data[0][1] = 0x020;
  page.tile_data[1][1] = 0x021;
  page.tile_data[2][1] = 0x022;
  EXPECT_EQ(CountPopulatedScratchSlots(page), 6);
  EXPECT_EQ(FormatScratchPageSlotSummary(page), "3x2 · 6/6");

  const TileBrush sub = BuildScratchBrushFromRect(page, 1, 0, 2, 1);
  EXPECT_EQ(sub.width, 2);
  EXPECT_EQ(sub.height, 2);
  EXPECT_EQ(sub.tile_ids, (std::vector<int>{0x011, 0x012, 0x021, 0x022}));

  EXPECT_EQ(FormatScratchRawTileIdsDump(page, false, 0, 0, 2, 1),
            "$010 $011 $012\n$020 $021 $022");
  EXPECT_EQ(FormatScratchRawTileIdsDump(page, true, 1, 0, 2, 1),
            "$011 $012\n$021 $022");
}

TEST_F(ScratchWorkspaceUiTest,
       KeyboardPageSwitchAndF2RenamePersistInWorkspace) {
  const uint64_t page1_id =
      OverworldScratchTestPeer::State(*editor_).selected_id;
  ASSERT_TRUE(OverworldScratchTestPeer::Capture(*editor_, {2, 1, {3, 4}}).ok());
  const uint64_t page2_id =
      OverworldScratchTestPeer::State(*editor_).selected_id;
  ASSERT_NE(page1_id, page2_id);

  // Frame to sync focus inside ScratchMouseHost, then Up arrow switches back.
  Frame(ImVec2(-100, -100));
  PressKey(ImGuiKey_UpArrow);
  EXPECT_EQ(OverworldScratchTestPeer::State(*editor_).selected_id, page1_id);

  // Down arrow switches forward to page 2.
  PressKey(ImGuiKey_DownArrow);
  EXPECT_EQ(OverworldScratchTestPeer::State(*editor_).selected_id, page2_id);

  // F2 starts inline rename; typing and Enter commits and persists.
  PressKey(ImGuiKey_F2);
  auto& io = ImGui::GetIO();
  io.AddInputCharactersUTF8("Cliff Corner Kit");
  Frame(ImVec2(-100, -100));
  PressKey(ImGuiKey_Enter);
  const auto& pages = OverworldScratchTestPeer::State(*editor_).pages;
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(pages[1].name, "Cliff Corner Kit");
}

TEST_F(ScratchWorkspaceUiTest,
       CtrlWheelZoomAndSpacePanPreserveTilesAndPersistPrefs) {
  const ImVec2 cell = OverworldScratchTestPeer::CellCenter(*editor_, 1, 0);
  // Ctrl+Wheel over the canvas steps zoom and persists preferences.
  Frame(cell, false, false, false, 1.0f, /*ctrl=*/true);
  Frame(cell);
  const auto prefs = GetOverworldScratchPrefsForTesting(editor_.get());
  EXPECT_NE(prefs.zoom_mode, OverworldScratchZoomMode::kFit);
  EXPECT_FLOAT_EQ(
      OverworldScratchTestPeer::ScratchCanvas(*editor_).GetGlobalScale(),
      ResolveScratchZoomScale(prefs.zoom_mode, prefs.custom_zoom, 800.0f,
                              800.0f, 4, 2));

  // Space+Left-drag and Middle-drag pan without stamping tiles onto cell (1,0).
  Frame(cell, /*left=*/true, false, false, 0.0f, false, /*space=*/true);
  Frame(ImVec2(cell.x + 12.0f, cell.y + 8.0f), /*left=*/true, false, false,
        0.0f, false, /*space=*/true);
  Frame(cell, false, false, false, 0.0f, false, false);
  EXPECT_EQ(
      OverworldScratchTestPeer::State(*editor_).pages.front().tile_data[1][0],
      0);

  Frame(cell, false, false, /*middle=*/true);
  Frame(ImVec2(cell.x - 10.0f, cell.y - 6.0f), false, false, /*middle=*/true);
  Frame(cell);
  EXPECT_EQ(
      OverworldScratchTestPeer::State(*editor_).pages.front().tile_data[1][0],
      0);

  // Explicit Set/Load prefs round-trip alongside ScratchPad.dat.
  OverworldScratchPrefs custom;
  custom.page_list_width = 330.0f;
  custom.zoom_mode = OverworldScratchZoomMode::k3x;
  custom.custom_zoom = 3.0f;
  custom.show_tile16_grid = false;
  custom.show_tile8_grid = true;
  custom.details_open = true;
  const auto prefs_path = OverworldScratchPrefs::PrefsPathForScratchFile(
      OverworldScratchTestPeer::ScratchPath(*editor_));
  ASSERT_TRUE(custom.Save(prefs_path).ok());
  SetOverworldScratchPrefsForTesting(editor_.get(), custom);
  Frame(ImVec2(-100, -100));
  EXPECT_FLOAT_EQ(
      OverworldScratchTestPeer::ScratchCanvas(*editor_).GetGlobalScale(), 3.0f);
  EXPECT_EQ(GetOverworldScratchPrefsForTesting(editor_.get()).page_list_width,
            330.0f);
}

TEST_F(ScratchWorkspaceUiTest,
       MapSwitchRefreshesPaletteAndScratchSpacePanelHandlesContext) {
  ASSERT_TRUE(OverworldScratchTestPeer::Capture(*editor_, {1, 1, {7}}).ok());
  Frame(ImVec2(-100, -100));
  EXPECT_EQ(OverworldScratchTestPeer::Preview(*editor_).vector()[0], 7);

  // Switch active map ID and update atlas palette & tile pixels (simulating
  // an Overworld map switch with a new area palette and Tile16 blockset).
  OverworldScratchTestPeer::SetCurrentMap(*editor_, 0x36);
  auto& atlas = OverworldScratchTestPeer::Atlas(*editor_);
  auto pixels = atlas.vector();
  for (int y = 0; y < 16; ++y) {
    for (int x = 112; x < 128; ++x) {
      pixels[y * 128 + x] = 9;
    }
  }
  atlas.set_data(pixels);
  auto pal = atlas.palette();
  pal[0].set_snes(0x14A5);
  pal[0].set_transparent(true);
  pal[9].set_snes(0x7C1F);
  atlas.SetPalette(pal);

  Frame(ImVec2(-100, -100));
  EXPECT_EQ(OverworldScratchTestPeer::Preview(*editor_).vector()[0], 9);
  EXPECT_EQ(OverworldScratchTestPeer::Preview(*editor_).palette()[0].snes(),
            0x14A5);
  EXPECT_EQ(OverworldScratchTestPeer::Preview(*editor_).palette()[9].snes(),
            0x7C1F);

  // Verify ScratchSpacePanel draws cleanly both with and without Overworld context.
  ScratchSpacePanel panel;
  EXPECT_FLOAT_EQ(panel.GetPreferredWidth(), 620.0f);
  bool open = true;
  ContentRegistry::Context::SetEditorWindowContext("Overworld", nullptr);
  ImGui::NewFrame();
  ImGui::Begin("ScratchPanelHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  panel.Draw(&open);
  ImGui::End();
  ImGui::Render();

  ContentRegistry::Context::SetEditorWindowContext("Overworld", editor_.get());
  ImGui::NewFrame();
  ImGui::Begin("ScratchPanelHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  panel.Draw(&open);
  ImGui::End();
  ImGui::Render();
}

TEST_F(ScratchWorkspaceFileTest,
       PrimaryActionButtonsAndSplitterDragWorkEndToEnd) {
  gfx::Arena::Get().Initialize(nullptr);
  gfx::Arena::Get().ClearTextureQueue();
  gui::WidgetIdRegistry::Instance().Clear();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  absl::Cleanup cleanup = [&] {
    gui::WidgetIdRegistry::Instance().Clear();
    gfx::Arena::Get().ClearTextureQueue();
    gfx::Arena::Get().Initialize(nullptr);
    ImGui::DestroyContext(ctx);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1200, 1000);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigInputTrickleEventQueue = false;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  SharedClipboard clipboard;
  EditorDependencies deps;
  deps.shared_clipboard = &clipboard;
  auto editor = std::make_unique<OverworldEditor>(nullptr, deps);
  editor->Initialize();
  ASSERT_TRUE(OverworldScratchTestPeer::Load(*editor, path_).ok());
  ASSERT_TRUE(OverworldScratchTestPeer::PrepareUi(*editor).ok());

  auto run_frame = [&](ImVec2 mouse, bool left = false) {
    auto& frame_io = ImGui::GetIO();
    frame_io.AddMousePosEvent(mouse.x, mouse.y);
    frame_io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1100, 950), ImGuiCond_Always);
    ImGui::Begin("ScratchWorkflowHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    EXPECT_TRUE(OverworldScratchTestPeer::Draw(*editor).ok());
    ImGui::End();
    ImGui::Render();
  };

  auto click_widget = [&](const std::string& full_path) {
    const auto info =
        gui::WidgetIdRegistry::Instance().GetWidgetInfo(full_path);
    ASSERT_TRUE(info.has_value()) << full_path;
    ASSERT_TRUE(info->bounds.valid) << full_path;
    const ImVec2 center((info->bounds.min_x + info->bounds.max_x) * 0.5f,
                        (info->bounds.min_y + info->bounds.max_y) * 0.5f);
    run_frame(center, false);
    run_frame(center, true);
    run_frame(center, false);
  };

  // Seed an active Overworld brush and warm up widget bounds.
  editor->SetSelectionBrush({3, 2, {1, 2, 3, 4, 5, 6}});
  run_frame(ImVec2(-100, -100));
  run_frame(ImVec2(-100, -100));

  // 1. Click "Capture Map Selection -> Scratch".
  click_widget("Overworld/Scratch/button:CaptureMapToScratch");
  ASSERT_EQ(OverworldScratchTestPeer::State(*editor).pages.size(), 2u);
  EXPECT_EQ(OverworldScratchTestPeer::State(*editor).pages[1].width, 3);
  EXPECT_EQ(OverworldScratchTestPeer::State(*editor).pages[1].height, 2);

  // 2. Select sub-rect (1,0)..(2,1) in Scratch, clear editor brush, then click
  //    "Use Scratch Selection as Brush" and verify TilePaintingManager receives
  //    the exact 2x2 sub-selection.
  OverworldScratchTestPeer::ClearSelectionBrush(*editor);
  EXPECT_EQ(OverworldScratchTestPeer::SelectionBrush(*editor), nullptr);
  OverworldScratchTestPeer::SetScratchSelectionRect(*editor, 1, 0, 2, 1);
  editor->SetEditingMode(EditingMode::MOUSE);
  run_frame(ImVec2(-100, -100));
  click_widget("Overworld/Scratch/button:UseScratchAsBrush");
  const TileBrush* pushed = OverworldScratchTestPeer::SelectionBrush(*editor);
  ASSERT_NE(pushed, nullptr);
  EXPECT_EQ(pushed->width, 2);
  EXPECT_EQ(pushed->height, 2);
  EXPECT_EQ(pushed->tile_ids, (std::vector<int>{2, 3, 5, 6}));
  EXPECT_EQ(OverworldScratchTestPeer::CurrentMode(*editor),
            EditingMode::DRAW_TILE);

  // 3. Click Zoom2x, Grid8x8, DetailsAndSlotSetup, SaveScratchPage, Clear.
  click_widget("Overworld/Scratch/button:ScratchViewOptions");
  click_widget("Overworld/Scratch/button:Zoom2x");
  click_widget("Overworld/Scratch/button:Grid8x8");
  click_widget("Overworld/Scratch/collapsing:DetailsAndSlotSetup");
  click_widget("Overworld/Scratch/button:SaveScratchPage");
  EXPECT_FALSE(OverworldScratchTestPeer::ScratchDirty(*editor));

  const auto prefs_path = OverworldScratchPrefs::PrefsPathForScratchFile(path_);
  const auto saved_prefs = OverworldScratchPrefs::Load(prefs_path);
  ASSERT_TRUE(saved_prefs.ok()) << saved_prefs.status();
  EXPECT_EQ(saved_prefs->zoom_mode, OverworldScratchZoomMode::k2x);
  EXPECT_TRUE(saved_prefs->show_tile8_grid);
  EXPECT_TRUE(saved_prefs->details_open);

  // 4. Drag vertical splitter and verify clamped persistence.
  const auto split_info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
      "Overworld/Scratch/splitter:OverworldScratchPageSplitter");
  ASSERT_TRUE(split_info.has_value());
  ASSERT_TRUE(split_info->bounds.valid);
  const ImVec2 split_pt(
      (split_info->bounds.min_x + split_info->bounds.max_x) * 0.5f,
      (split_info->bounds.min_y + split_info->bounds.max_y) * 0.5f);
  run_frame(split_pt, false);
  run_frame(split_pt, true);
  run_frame(ImVec2(split_pt.x + 90.0f, split_pt.y), true);
  run_frame(ImVec2(split_pt.x + 90.0f, split_pt.y), false);
  const auto after_drag_prefs = OverworldScratchPrefs::Load(prefs_path);
  ASSERT_TRUE(after_drag_prefs.ok());
  EXPECT_GT(after_drag_prefs->page_list_width, kDefaultScratchPageListWidth);
  EXPECT_LE(after_drag_prefs->page_list_width, kMaxScratchPageListWidth);

  // 5. Click ClearScratchPage.
  click_widget("Overworld/Scratch/button:ScratchPageTools");
  click_widget("Overworld/Scratch/button:ClearScratchPage");
  EXPECT_FALSE(OverworldScratchTestPeer::State(*editor).pages[1].in_use);

  editor.reset();
}

TEST(GraphicsScratchViewSafetyTest,
     ShortcutGateBlocksTextInputAndPopupsAndCancelRestoresStrokeWithoutUndo) {
  EXPECT_TRUE(GraphicsScratchView::CanHandleScratchShortcuts(
      /*focused=*/true, /*want_text_input=*/false, /*any_popup=*/false));
  EXPECT_FALSE(GraphicsScratchView::CanHandleScratchShortcuts(
      /*focused=*/false, /*want_text_input=*/false, /*any_popup=*/false));
  EXPECT_FALSE(GraphicsScratchView::CanHandleScratchShortcuts(
      /*focused=*/true, /*want_text_input=*/true, /*any_popup=*/false));
  EXPECT_FALSE(GraphicsScratchView::CanHandleScratchShortcuts(
      /*focused=*/true, /*want_text_input=*/false, /*any_popup=*/true));

  const auto temp_dir =
      std::filesystem::temp_directory_path() /
      ("yaze_gfx_scratch_safety_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(temp_dir);
  absl::Cleanup cleanup_dir = [&] {
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  };

  GraphicsEditorState state;
  UndoManager undo;
  GraphicsScratchView view(&state, &undo,
                           (temp_dir / "scratch_library.json").string());
  ASSERT_TRUE(view.CreateBlankAsset("Alpha", 3, {}, "").ok());
  ASSERT_TRUE(view.CreateBlankAsset("Beta", 3, {}, "").ok());
  ASSERT_EQ(view.library().assets.size(), 2u);
  const uint64_t alpha_id = view.library().assets[0].id;
  const uint64_t beta_id = view.library().assets[1].id;
  ASSERT_TRUE(view.SelectAsset(alpha_id));
  ASSERT_TRUE(view.Flush().ok());
  const size_t undo_before_stroke = undo.UndoStackSize();

  // No active stroke -> CancelActiveStroke is a safe no-op.
  EXPECT_FALSE(view.HasActiveStroke());
  EXPECT_FALSE(view.CancelActiveStroke());

  // Start a stroke, mutate pixels, then cancel -> pixels & clean state restore
  // without pushing an Undo entry.
  ASSERT_TRUE(view.BeginExternalStroke(alpha_id).ok());
  EXPECT_TRUE(view.HasActiveStroke());
  auto* alpha = view.AssetById(alpha_id);
  ASSERT_NE(alpha, nullptr);
  const auto original_pixels = alpha->pixels;
  alpha->pixels[0] = 5;
  alpha->pixels[17] = 6;
  view.NotifyAssetPixelsMutated(alpha_id);
  EXPECT_TRUE(view.IsAssetDirty(alpha_id));

  EXPECT_TRUE(view.CancelActiveStroke());
  EXPECT_FALSE(view.HasActiveStroke());
  EXPECT_FALSE(view.IsAssetDirty(alpha_id));
  EXPECT_EQ(undo.UndoStackSize(), undo_before_stroke);
  ASSERT_NE(view.AssetById(alpha_id), nullptr);
  EXPECT_EQ(view.AssetById(alpha_id)->pixels, original_pixels);

  // Two-step destructive Remove confirmation resets on cancel or asset switch.
  EXPECT_FALSE(view.HasPendingRemoveConfirm());
  view.RequestRemoveConfirm(alpha_id);
  EXPECT_TRUE(view.HasPendingRemoveConfirm());
  view.CancelRemoveConfirm();
  EXPECT_FALSE(view.HasPendingRemoveConfirm());

  view.RequestRemoveConfirm(alpha_id);
  EXPECT_TRUE(view.HasPendingRemoveConfirm());
  ASSERT_TRUE(view.SelectAsset(beta_id));
  EXPECT_FALSE(view.HasPendingRemoveConfirm());
}

}  // namespace
}  // namespace yaze::editor
