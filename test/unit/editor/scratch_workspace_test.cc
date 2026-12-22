#include "app/editor/overworld/scratch_workspace.h"

#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/editor/overworld/formation_binding.h"
#include "app/editor/overworld/formation_destination_check.h"
#include "app/editor/overworld/lyra_shoreline_kit.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/plan_art_panel.h"
#include "app/editor/overworld/panels/scratch_space_panel.h"
#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"
#include "app/editor/overworld/ui/tiles/scratch_space.h"
#include "app/editor/overworld/ui/tiles/sheet_byte.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/automation/widget_id_registry.h"
#include "test_utils/overworld_model_test_peer.h"

#include <array>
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
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {

class OverworldScratchTestPeer {
 public:
  static void ArtMenu(OverworldEditor& editor) {
    if (const auto action = editor.DrawArtPlanMenu())
      editor.DrawScratchPlan(*action);
  }
  static void PlanWindow(OverworldEditor& editor) {
    editor.DrawPlanArtWindow(nullptr);
  }
  static bool PausedForTerrain(const OverworldEditor& editor) {
    return editor.ScratchTerrainPausedPlan();
  }
  static void TagForMatching(OverworldEditor& e) {
    auto& page = e.scratch_workspace_.current();
    page.tags = {"variant:ridge", "map:00"};
    page.lock_preview_map = false;
    page.source_map = -1;
  }
  static void LockVariant(OverworldEditor& e) {
    auto& page = e.scratch_workspace_.current();
    page.source_map = 0;
    page.lock_preview_map = true;
  }
  static void ExpectCaptureRefusal(OverworldEditor& e) {
    EXPECT_TRUE(absl::IsFailedPrecondition(e.SaveCurrentSelectionToScratch()));
    EXPECT_TRUE(absl::IsFailedPrecondition(
        e.SaveCurrentSelectionIntoActiveScratchPage()));
  }
  static void SwapFirstPair(OverworldEditor& editor) {
    auto& tiles = editor.scratch_workspace_.current().tile_data;
    std::swap(tiles[0][0], tiles[1][0]);
  }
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
  static absl::Status AddStamp(OverworldEditor& editor, int column) {
    ScratchPatternAnnotation stamp;
    stamp.name = "Shoreline bend " + std::to_string(column);
    stamp.x = column;
    stamp.y = 0;
    stamp.width = 1;
    stamp.height = 2;
    return editor.scratch_workspace_.AddPattern(stamp).status();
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
  static float CanvasTop(OverworldEditor& editor) {
    return editor.scratch_canvas_.zero_point().y;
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

TEST(ScratchWorkspaceTest, FitSummaryWordsCheckWithoutChangingPlaceability) {
  formation::Check check;
  EXPECT_FALSE(formation::SummarizeFit(check).fits);  // Not ok: error text.
  check.ok = true;
  check.dest_screen = 0x2A;
  check.width = 2;
  check.height = 1;
  formation::CellCheck good;
  good.result = formation::CellResult::kVerified;
  formation::CellCheck bad;
  bad.dx = 1;
  bad.tile16 = 0x1A5;
  bad.result = formation::CellResult::kBlocked;
  bad.reason = "TL terrain differs";
  check.cells = {good, bad};
  check.verified = 1;
  check.blocked = 1;
  check.first_failure = 1;
  ASSERT_FALSE(check.placeable());
  auto fit = formation::SummarizeFit(check);
  EXPECT_FALSE(fit.fits);
  EXPECT_NE(fit.text.find("Does not fit $2A"), std::string::npos) << fit.text;
  EXPECT_NE(fit.text.find("cell (1,0) Tile16 $1A5: TL terrain differs"),
            std::string::npos)
      << fit.text;
  EXPECT_NE(fit.text.find("paint it manually"), std::string::npos);
  check.cells[1].result = formation::CellResult::kUnresolved;
  check.blocked = 0;
  check.unresolved = 1;
  fit = formation::SummarizeFit(check);
  EXPECT_NE(fit.text.find("Build donor + destination"), std::string::npos);
  check.cells[1].result = formation::CellResult::kVerified;
  check.verified = 2;
  check.unresolved = 0;
  check.first_failure = -1;
  ASSERT_TRUE(check.placeable());
  fit = formation::SummarizeFit(check);
  EXPECT_TRUE(fit.fits);
  EXPECT_NE(fit.text.find("Fits $2A: all 2 cells"), std::string::npos);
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
  float height_ = 950;
  float host_x_ = 10;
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
  bool show_art_menu_ = false;
  bool show_plan_art_window_ = false;
  float plan_width_ = 560.0f;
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
    ImGui::SetNextWindowPos(ImVec2(host_x_, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width_, height_), ImGuiCond_Always);
    ImGui::Begin("ScratchMouseHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    EXPECT_TRUE(OverworldScratchTestPeer::Draw(*editor_).ok());
    ImGui::End();
    if (show_art_menu_) {
      ImGui::SetNextWindowPos(ImVec2(925, 10));
      ImGui::SetNextWindowSize(ImVec2(250, 145));
      ImGui::Begin("Overworld menu");
      OverworldScratchTestPeer::ArtMenu(*editor_);
      ImGui::End();
    }
    if (show_plan_art_window_) {
      ImGui::SetNextWindowPos(ImVec2(400, 170), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(plan_width_, 480), ImGuiCond_Always);
      ImGui::Begin("PlanArtHost", nullptr,
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
      OverworldScratchTestPeer::PlanWindow(*editor_);
      ImGui::End();
    }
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

TEST_F(ScratchWorkspaceUiTest, ArtCatalogRoundTripPreservesBrushBook) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  const auto original = Peer::State(*editor_);
  project::YazeProject project;
  project.filepath = (directory_ / "fixture.yaze").string();
  editor_->SetProjectContextProvider([&] { return &project; });
  absl::Cleanup detach = [&] {
    editor_->SetProjectContextProvider({});
  };
  ImGui::GetStyle().FontScaleMain = 1.15f;
  ImGui::GetIO().DisplaySize = ImVec2(1800, 1000);
  const auto draw = [&](ImVec2 mouse, bool down = false) {
    gui::WidgetIdRegistry::Instance().Clear();
    Frame(mouse, down);
  };
  show_art_menu_ = true;
  show_plan_art_window_ = true;
  const auto press = [&](const char* label, const char* expected_window) {
    draw({-100, -100});
    draw({-100, -100});
    std::vector<ImVec2> hits;
    const auto widgets = gui::WidgetIdRegistry::Instance().GetAllWidgets();
    for (const auto& [_, widget] : widgets) {
      if (widget.window_name == "Overworld menu") {
        EXPECT_NE(widget.label, "Art Catalog");
      }
      if (widget.window_name == "ScratchMouseHost") {
        EXPECT_NE(widget.label, "Back to Scratch");
      }
      if (widget.label != label || !widget.visible || !widget.enabled ||
          !widget.bounds.valid)
        continue;
      EXPECT_EQ(widget.window_name, expected_window);
      const auto& b = widget.bounds;
      if (std::string(expected_window) == "Overworld menu") {
        EXPECT_GE(b.min_x, 925.f);
        EXPECT_LE(b.max_x, 1175.f);
      } else if (std::string(expected_window) == "PlanArtHost") {
        EXPECT_GE(b.min_x, 400.f);
        EXPECT_LE(b.max_x, 400.f + plan_width_);
      }
      hits.emplace_back((b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2);
    }
    ASSERT_EQ(hits.size(), 1u) << label;
    draw(hits.front());
    draw(hits.front(), true);
    draw(hits.front());
    draw({-100, -100});
  };
  WorkspaceWindowManager wm;
  ToastManager notices;
  EditorDependencies deps;
  deps.toast_manager = &notices;
  editor_->SetDependencies(deps);
  absl::Cleanup reset = [&] {
    editor_->SetDependencies({});
  };
  const auto saved_path = project.filepath;
  project.filepath.clear();
  width_ = 375.f;
  plan_width_ = 320.f;
  ASSERT_NO_FATAL_FAILURE(press("Plan Art", "Overworld menu"));
  EXPECT_FALSE(editor_->PlanningArt());
  EXPECT_EQ(Peer::State(*editor_), original);
  ASSERT_EQ(notices.pending_count(), 1u);
  EXPECT_EQ(notices.GetPendingToast(0)->message,
            "Open or save a project before starting Plan Art.");
  project.filepath = saved_path;
  // A failed pop-out must not steal canvas input or change the brush book.
  ASSERT_NO_FATAL_FAILURE(press("Plan Art", "Overworld menu"));
  ASSERT_FALSE(editor_->PlanningArt());
  EXPECT_EQ(Peer::State(*editor_), original);
  ASSERT_EQ(notices.pending_count(), 2u);
  EXPECT_EQ(notices.GetPendingToast(1)->message,
            "Plan Art could not open. Terrain editing is still active.");

  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  wm.SetActiveCategory("Overworld", false);
  wm.RegisterWindowContent(std::make_unique<PlanArtPanel>());
  ContentRegistry::Context::SetEditorWindowContext("Overworld", editor_.get());
  deps.window_manager = &wm;
  editor_->SetDependencies(deps);
  for (float width : {320.f, 900.f}) {
    SCOPED_TRACE(width);
    // Arm a different brush before each trip. A preserved book alone
    // cannot tell us which pattern the next terrain stroke will stamp.
    width_ = 375.f;
    plan_width_ = width;
    draw({-100, -100});
    draw({-100, -100});
    const bool first = width == 320.f;
    ASSERT_NO_FATAL_FAILURE(
        click(first ? "ScratchBrush Willow" : "ScratchBrush Salmon"));
    const std::vector<int> expected =
        first ? std::vector<int>{1, 2} : std::vector<int>{3, 4};
    const auto check_brush = [&]() {
      const auto* brush = Peer::SelectionBrush(*editor_);
      ASSERT_NE(brush, nullptr);
      EXPECT_EQ(brush->width, 2);
      EXPECT_EQ(brush->height, 1);
      EXPECT_EQ(brush->tile_ids, expected);
      EXPECT_EQ(Peer::State(*editor_), original);
    };
    ASSERT_NO_FATAL_FAILURE(check_brush());
    ASSERT_FALSE(editor_->PlanningArt());
    ASSERT_NO_FATAL_FAILURE(press("Plan Art", "Overworld menu"));
    ASSERT_TRUE(editor_->PlanningArt());
    ASSERT_TRUE(wm.IsWindowOpen(0, "overworld.plan_art"));
    // Independent Plan Art window offers an explicit Return to Terrain without
    // taking over Scratch or discarding the brush book.
    ASSERT_NO_FATAL_FAILURE(press("Return to Terrain", "PlanArtHost"));
    EXPECT_FALSE(editor_->PlanningArt());
    EXPECT_TRUE(Peer::PausedForTerrain(*editor_));
    ASSERT_NO_FATAL_FAILURE(check_brush());
    ASSERT_NO_FATAL_FAILURE(press("Resume Plan Art", "PlanArtHost"));
    ASSERT_TRUE(editor_->PlanningArt());
    EXPECT_FALSE(Peer::PausedForTerrain(*editor_));
    ASSERT_NO_FATAL_FAILURE(check_brush());
    // Scratch remains visible beside Plan Art: choosing a Scratch brush is an
    // explicit terrain action that leaves Plan Art and keeps the brush book.
    draw({-100, -100});
    draw({-100, -100});
    ASSERT_TRUE(editor_->PlanningArt());
    editor_->SetEditingMode(EditingMode::MOUSE);
    ASSERT_NO_FATAL_FAILURE(
        click(first ? "ScratchBrush Willow" : "ScratchBrush Salmon"));
    ASSERT_FALSE(editor_->PlanningArt());
    EXPECT_EQ(Peer::CurrentMode(*editor_), EditingMode::DRAW_TILE);
    ASSERT_NO_FATAL_FAILURE(check_brush());
    ASSERT_NO_FATAL_FAILURE(press("Plan Art", "Overworld menu"));
    ASSERT_TRUE(editor_->PlanningArt());
    ASSERT_NO_FATAL_FAILURE(check_brush());
    ASSERT_NO_FATAL_FAILURE(press("Plan Art", "Overworld menu"));
    EXPECT_FALSE(editor_->PlanningArt());
    ASSERT_NO_FATAL_FAILURE(check_brush());
    editor_->RequestTile16Selection(Peer::CurrentTile(*editor_));
    draw({-100, -100});
    EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
    EXPECT_EQ(Peer::State(*editor_), original);
  }
}

TEST_F(ScratchWorkspaceUiTest,
       PlanArtPanelLifecycleSeparatesFromScratchAndPreservesState) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  const auto original = Peer::State(*editor_);
  project::YazeProject project;
  project.filepath = (directory_ / "fixture.yaze").string();
  editor_->SetProjectContextProvider([&] { return &project; });
  absl::Cleanup detach = [&] {
    editor_->SetProjectContextProvider({});
  };

  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);
  wm.SetActiveCategory("Overworld", false);
  auto plan_panel = std::make_unique<PlanArtPanel>();
  EXPECT_EQ(plan_panel->GetId(), "overworld.plan_art");
  EXPECT_EQ(plan_panel->GetDisplayName(), "Plan Art");
  EXPECT_EQ(plan_panel->GetEditorCategory(), "Overworld");
  EXPECT_FALSE(plan_panel->IsVisibleByDefault());
  EXPECT_EQ(plan_panel->GetPresentationPolicy().role,
            WindowPresentationRole::kOptionalPopOut);
  wm.RegisterWindowContent(std::move(plan_panel));
  wm.RegisterWindowContent(std::make_unique<ScratchSpacePanel>());

  ContentRegistry::Context::SetEditorWindowContext("Overworld", editor_.get());
  EditorDependencies deps;
  deps.window_manager = &wm;
  editor_->SetDependencies(deps);
  absl::Cleanup reset = [&] {
    editor_->SetDependencies({});
  };

  ASSERT_FALSE(wm.IsWindowOpen(0, "overworld.plan_art"));
  ASSERT_FALSE(wm.IsWindowOpen(0, "overworld.scratch"));
  ASSERT_FALSE(editor_->PlanningArt());

  // Opening the independent Plan Art window activates Plan Art via OnOpen
  // without opening or taking over Scratch.
  ASSERT_TRUE(wm.OpenWindow(0, "overworld.plan_art"));
  EXPECT_TRUE(wm.IsWindowOpen(0, "overworld.plan_art"));
  EXPECT_FALSE(wm.IsWindowOpen(0, "overworld.scratch"));
  EXPECT_TRUE(editor_->PlanningArt());

  // Closing the Plan Art window hands canvas input back to terrain via OnClose
  // while leaving Scratch state untouched.
  ASSERT_TRUE(wm.CloseWindow(0, "overworld.plan_art"));
  EXPECT_FALSE(wm.IsWindowOpen(0, "overworld.plan_art"));
  EXPECT_FALSE(editor_->PlanningArt());
  EXPECT_EQ(Peer::State(*editor_), original);

  // Single Overworld "Plan Art" menu entry opens overworld.plan_art (never
  // overworld.scratch) and toggling it again closes overworld.plan_art.
  width_ = 375.f;
  show_art_menu_ = true;
  const auto toggle_menu = [&]() {
    gui::WidgetIdRegistry::Instance().Clear();
    Frame({-100, -100});
    Frame({-100, -100});
    ImVec2 target{-1, -1};
    for (const auto& [_, widget] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (widget.window_name != "Overworld menu")
        continue;
      EXPECT_NE(widget.label, "Art Catalog");
      if (widget.label == "Plan Art" && widget.visible && widget.enabled &&
          widget.bounds.valid) {
        target = {(widget.bounds.min_x + widget.bounds.max_x) * 0.5f,
                  (widget.bounds.min_y + widget.bounds.max_y) * 0.5f};
      }
    }
    ASSERT_GE(target.x, 0.0f);
    Frame(target);
    Frame(target, true);
    Frame(target);
    Frame({-100, -100});
  };

  ASSERT_NO_FATAL_FAILURE(toggle_menu());
  EXPECT_TRUE(editor_->PlanningArt());
  EXPECT_TRUE(wm.IsWindowOpen(0, "overworld.plan_art"));
  EXPECT_FALSE(wm.IsWindowOpen(0, "overworld.scratch"));

  ASSERT_NO_FATAL_FAILURE(toggle_menu());
  EXPECT_FALSE(editor_->PlanningArt());
  EXPECT_FALSE(wm.IsWindowOpen(0, "overworld.plan_art"));
  EXPECT_FALSE(wm.IsWindowOpen(0, "overworld.scratch"));
  EXPECT_EQ(Peer::State(*editor_), original);
}

TEST_F(ScratchWorkspaceUiTest, CompactStampFitIsReachableWithoutScrolling) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  const auto original = Peer::State(*editor_);
  ImGui::GetStyle().FontScaleMain = 1.15f;
  width_ = 425;
  ImGui::GetStyle().FramePadding.y = 8.0f;
  ImGui::GetStyle().ItemSpacing.y = 7.0f;
  auto& registry = gui::WidgetIdRegistry::Instance();
  const auto settle = [&]() {
    Frame({-100, -100});
    registry.Clear();
    Frame({-100, -100});
  };
  settle();
  ASSERT_NO_FATAL_FAILURE(click("ScratchLayoutToggle"));
  settle();
  // Reproduce the 1100 x 800 dock with 195 px below the brush tools.
  height_ = Peer::CanvasTop(*editor_) - 10 + 195;
  settle();
  const auto paths = registry.FindWidgets("*Check fit*");
  ASSERT_EQ(paths.size(), 1u);
  const auto fit = registry.GetWidgetInfo(paths.front());
  ASSERT_TRUE(fit && fit->visible && fit->enabled && fit->bounds.valid);
  EXPECT_LE(fit->bounds.max_y, 10 + height_);
  ASSERT_NO_FATAL_FAILURE(click("Check fit"));
  EXPECT_EQ(Peer::State(*editor_), original);
}

TEST_F(ScratchWorkspaceUiTest, UnlockedVariantNeedsExplicitManualChoice) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  Peer::TagForMatching(*editor_);
  const auto original = Peer::State(*editor_);
  width_ = 375;
  Frame({-100, -100});
  Frame({-100, -100});
  click("ScratchBrush Willow");
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
  const auto check_without_painting = [&]() {
    click("ScratchLayoutToggle");
    click("Check fit");
    click("Stamp Willow");
    EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
    EXPECT_FALSE(editor_->verified_formation_active());
    click("Check fit");
    click("ScratchLayoutToggle");
  };
  check_without_painting();
  click("ScratchBrush Willow");
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
  click("Match destination");
  check_without_painting();
  click("ScratchBrush Willow");
  ASSERT_NE(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::SelectionBrush(*editor_)->tile_ids, (std::vector<int>{1, 2}));
  click("Match destination");
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::State(*editor_), original);
  // Once locked, the card arms a family. Its seed is not a map selection.
  Peer::LockVariant(*editor_);
  const auto locked = Peer::State(*editor_);
  Frame({-100, -100});
  check_without_painting();
  click("ScratchBrush Willow");
  ASSERT_TRUE(editor_->verified_formation_active());
  const auto capture_enabled = [&](bool enabled) {
    auto& reg = gui::WidgetIdRegistry::Instance();
    auto paths = reg.FindWidgets("*CaptureMapToScratch*");
    ASSERT_EQ(paths.size(), 1u);
    auto button = reg.GetWidgetInfo(paths.front());
    ASSERT_TRUE(button && button->visible && button->bounds.valid);
    EXPECT_EQ(button->enabled, enabled);
  };
  capture_enabled(false);
  Peer::ExpectCaptureRefusal(*editor_);
  EXPECT_EQ(Peer::State(*editor_), locked);
  EXPECT_TRUE(editor_->verified_formation_active());
  click("Match destination");
  click("ScratchBrush Willow");
  ASSERT_FALSE(editor_->verified_formation_active());
  capture_enabled(true);
  EXPECT_EQ(Peer::State(*editor_), locked);
}

TEST_F(ScratchWorkspaceUiTest, TwoBrushesAndExplicitPickPreserveLayout) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  const auto original = Peer::State(*editor_);
  width_ = 375;
  Frame({-100, -100});
  Frame({-100, -100});
  click("ScratchBrush Willow");
  ASSERT_NE(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::SelectionBrush(*editor_)->tile_ids, (std::vector<int>{1, 2}));
  click("ScratchBrush Salmon");
  ASSERT_NE(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::SelectionBrush(*editor_)->tile_ids, (std::vector<int>{3, 4}));
  editor_->RequestTile16Selection(Peer::CurrentTile(*editor_));
  Frame({-100, -100});
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
  click("ScratchLayoutToggle");
  click("ScratchLayoutToggle");
  click("ScratchBrush Willow");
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

TEST_F(ScratchWorkspaceUiTest, SheetWheelChangesByteWithoutMovingParent) {
  uint8_t value = 2;
  ImVec2 point(-100, -100);
  auto frame = [&](float wheel) {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(point.x, point.y);
    if (wheel)
      io.AddMouseWheelEvent(0, wheel);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({10, 10});
    ImGui::SetNextWindowSize({365, 180});
    ImGui::Begin("SheetHost");
    SheetByte("##Slot", &value, 2, 60);
    const auto pos = ImGui::GetItemRectMin();
    point = {pos.x + 10, pos.y + 5};
    ImGui::Dummy({10, 800});
    const float scroll = ImGui::GetScrollY();
    ImGui::End();
    ImGui::Render();
    return scroll;
  };
  frame(0);
  frame(0);
  EXPECT_EQ(frame(-1), 0);
  EXPECT_EQ(value, 1);
  EXPECT_EQ(frame(-1), 0);
  EXPECT_EQ(value, 0);
  EXPECT_EQ(frame(-1), 0);
  EXPECT_EQ(value, 0);
  EXPECT_EQ(frame(1), 0);
  EXPECT_EQ(value, 1);
  point.x += 180;
  frame(0);
  point.x += 180;
  EXPECT_GT(frame(-1), 0);
  EXPECT_EQ(value, 1);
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
  EXPECT_TRUE(registry.GetWidgetInfo("OverworldSidebar/field:Music0"));
  press("StopTile16Pick");
  EXPECT_FALSE(sidebar.tile16_source_pick_mode());
  press("MapGraphics");
  EXPECT_TRUE(registry.GetWidgetInfo("OverworldSidebar/field:AreaGfx"));
  press("MapArea");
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

TEST_F(ScratchWorkspaceUiTest, EscapeAndHiddenReleaseCancelScratchPick) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  width_ = 375;
  Frame({-100, -100});
  Frame({-100, -100});
  click("ScratchLayoutToggle");
  const auto before = Peer::State(*editor_);
  const auto start = Peer::CellCenter(*editor_, 1, 0);
  const auto end = Peer::CellCenter(*editor_, 2, 0);
  Frame(start);
  Frame(start, false, true);
  ASSERT_TRUE(Peer::ScratchSelecting(*editor_));
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  Frame(end, false, true);
  EXPECT_FALSE(Peer::ScratchSelecting(*editor_));
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  Frame(end);
  EXPECT_FALSE(Peer::ScratchSelectActive(*editor_));
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);

  Frame(start, false, true);
  ASSERT_TRUE(Peer::ScratchSelecting(*editor_));
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
  ImGui::NewFrame();  // Another dock tab is visible at release.
  ImGui::Render();
  Frame(end);
  EXPECT_FALSE(Peer::ScratchSelecting(*editor_));
  EXPECT_FALSE(Peer::ScratchSelectActive(*editor_));
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::CurrentTile(*editor_), 7);
  EXPECT_EQ(Peer::State(*editor_), before);

  // A stationary pointer must not turn into a drag when the dock moves.
  Frame(start, false, true);
  ASSERT_TRUE(Peer::ScratchSelecting(*editor_));
  host_x_ += end.x - start.x;
  Frame(start);
  EXPECT_FALSE(Peer::ScratchSelecting(*editor_));
  EXPECT_FALSE(Peer::ScratchSelectActive(*editor_));
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::CurrentTile(*editor_), 7);
  host_x_ = 10;
  Frame(start);
  Frame(start, false, true);
  ASSERT_TRUE(Peer::ScratchSelecting(*editor_));
  Peer::SwapFirstPair(*editor_);
  Frame(start);
  EXPECT_EQ(Peer::CurrentTile(*editor_), 7);
  EXPECT_FALSE(Peer::ScratchSelecting(*editor_));
  Peer::SwapFirstPair(*editor_);
  Frame(start);
  Frame(start, false, true);
  ASSERT_TRUE(Peer::ScratchSelecting(*editor_));
  Peer::SetCurrentMap(*editor_, 0x36);
  Frame(start);
  EXPECT_EQ(Peer::CurrentTile(*editor_), 7);
  EXPECT_FALSE(Peer::ScratchSelecting(*editor_));
  EXPECT_EQ(Peer::State(*editor_), before);

  // A new pick still samples the tile, even at compact width.
  Frame(start);
  Frame(start, false, true);
  Frame(start);
  EXPECT_EQ(Peer::CurrentTile(*editor_), 2);
  EXPECT_EQ(Peer::State(*editor_), before);
}

TEST_F(ScratchWorkspaceUiTest, CaptureDuringPickDoesNotSampleNewLayout) {
  using Peer = OverworldScratchTestPeer;
  Peer::Seed(*editor_);
  Frame({-100, -100});
  const auto start = Peer::CellCenter(*editor_, 1, 0);
  Frame(start);
  Frame(start, false, true);
  ASSERT_TRUE(Peer::ScratchSelecting(*editor_));
  ASSERT_TRUE(Peer::Capture(*editor_, {4, 2, {5, 6, 7, 8, 1, 2, 3, 4}}).ok());
  const auto captured = Peer::State(*editor_);
  Frame(start);
  EXPECT_FALSE(Peer::ScratchSelecting(*editor_));
  EXPECT_FALSE(Peer::ScratchSelectActive(*editor_));
  EXPECT_EQ(Peer::SelectionBrush(*editor_), nullptr);
  EXPECT_EQ(Peer::CurrentTile(*editor_), 7);
  EXPECT_EQ(Peer::State(*editor_), captured);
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

  float host_width = 375.0f;
  float clip_bottom = 0.0f;
  auto run_frame = [&](ImVec2 mouse, bool left = false) {
    auto& frame_io = ImGui::GetIO();
    frame_io.AddMousePosEvent(mouse.x, mouse.y);
    frame_io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(host_width, 950), ImGuiCond_Always);
    ImGui::Begin("ScratchWorkflowHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    clip_bottom = ImGui::GetWindowDrawList()->GetClipRectMax().y;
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

  // Returning to Tile16 must leave the explicit copy and captured page alone.
  ASSERT_TRUE(OverworldScratchTestPeer::CopyBrush(*editor).ok());
  const auto captured = OverworldScratchTestPeer::State(*editor);
  editor->RequestTile16Selection(
      OverworldScratchTestPeer::CurrentTile(*editor));
  run_frame(ImVec2(-100, -100));
  EXPECT_EQ(OverworldScratchTestPeer::SelectionBrush(*editor), nullptr);
  EXPECT_EQ(OverworldScratchTestPeer::State(*editor), captured);
  EXPECT_TRUE(clipboard.has_overworld_tile16);
  EXPECT_EQ(clipboard.overworld_tile16_ids,
            (std::vector<int>{1, 2, 3, 4, 5, 6}));
  host_width = 1100.0f;
  run_frame(ImVec2(-100, -100));
  run_frame(ImVec2(-100, -100));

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
  EXPECT_FALSE(GetOverworldScratchPrefsForTesting(editor.get()).details_open);
  constexpr auto kDetails = "Overworld/Scratch/collapsing:DetailsAndSlotSetup";
  auto check_header = [&] {
    const auto details =
        gui::WidgetIdRegistry::Instance().GetWidgetInfo(kDetails);
    ASSERT_TRUE(details.has_value());
    ASSERT_TRUE(details->bounds.valid);
    EXPECT_LE(details->bounds.max_y, clip_bottom);
  };
  check_header();
  click_widget(kDetails);
  EXPECT_TRUE(GetOverworldScratchPrefsForTesting(editor.get()).details_open);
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

  // The wrapped stamp strip and brush label also need room above Details.
  run_frame(ImVec2(-100, -100));
  click_widget(kDetails);
  ASSERT_FALSE(GetOverworldScratchPrefsForTesting(editor.get()).details_open);
  for (int column = 0; column < 3; ++column) {
    ASSERT_TRUE(OverworldScratchTestPeer::AddStamp(*editor, column).ok());
  }
  host_width = 535.0f;
  run_frame(ImVec2(-100, -100));
  run_frame(ImVec2(-100, -100));
  check_header();
  click_widget(kDetails);
  EXPECT_TRUE(GetOverworldScratchPrefsForTesting(editor.get()).details_open);
  host_width = 1100.0f;
  run_frame(ImVec2(-100, -100));
  run_frame(ImVec2(-100, -100));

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

// --- 4bpp preview draft isolation (synthetic; no ROM, no ImGui frame) ---

std::filesystem::path MakePreviewTempDir(const std::string& tag) {
  const auto dir =
      std::filesystem::temp_directory_path() /
      ("yaze_gfx_scratch_preview_" + tag + "_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  return dir;
}

std::array<uint8_t, 64> PreviewTile(uint8_t value) {
  std::array<uint8_t, 64> tile{};
  tile.fill(value);
  return tile;
}

// Paints one pixel of a preview asset the way the pixel editor does.
void PaintPreviewPixel(GraphicsScratchView& view, uint64_t id, size_t index,
                       uint8_t value) {
  ASSERT_TRUE(view.BeginExternalStroke(id).ok());
  auto* asset = view.AssetById(id);
  ASSERT_NE(asset, nullptr);
  asset->pixels[index] = value;
  view.NotifyAssetPixelsMutated(id);
  view.EndExternalStroke();
}

using PreviewIdentity = GraphicsScratchView::PreviewIdentity;
using PreviewOpenState = GraphicsScratchView::PreviewOpenState;

TEST(GraphicsScratchPreviewDraftTest,
     TwoSourcesWithSameCharacterKeepIndependentDrafts) {
  const auto temp_dir = MakePreviewTempDir("two_sources");
  absl::Cleanup cleanup_dir = [&] {
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  };
  GraphicsEditorState state;
  UndoManager undo;
  GraphicsScratchView view(&state, &undo, (temp_dir / "lib.json").string());

  const PreviewIdentity parent_a{/*parent_id=*/1, /*rom_generation=*/1, 0x20};
  const PreviewIdentity parent_b{/*parent_id=*/2, /*rom_generation=*/1, 0x20};
  const std::string same_name = "4bpp Preview $020";
  PreviewOpenState open_state = PreviewOpenState::kRefreshed;

  auto a = view.OpenPreviewTargetAsset(parent_a, same_name, 0, PreviewTile(3),
                                       {}, &open_state);
  ASSERT_TRUE(a.ok());
  EXPECT_EQ(open_state, PreviewOpenState::kSeeded);
  PaintPreviewPixel(view, *a, 0, 15);
  ASSERT_EQ(view.AssetById(*a)->pixels[0], 15);

  // Same character and display name, different parent: separate asset, and
  // the first draft is not overwritten by the second source's seed.
  auto b = view.OpenPreviewTargetAsset(parent_b, same_name, 0, PreviewTile(12),
                                       {}, &open_state);
  ASSERT_TRUE(b.ok());
  EXPECT_NE(*a, *b);
  EXPECT_EQ(open_state, PreviewOpenState::kSeeded);
  EXPECT_EQ(view.AssetById(*a)->pixels[0], 15);
  EXPECT_EQ(view.AssetById(*b)->pixels[0], 12);
  ASSERT_TRUE(view.PreviewIdentityFor(*a).has_value());
  EXPECT_EQ(view.PreviewIdentityFor(*a)->parent_id, 1);
  EXPECT_EQ(view.PreviewIdentityFor(*b)->parent_id, 2);

  // A new ROM generation is a new source too.
  const PreviewIdentity parent_a_reload{1, /*rom_generation=*/2, 0x20};
  auto c = view.OpenPreviewTargetAsset(parent_a_reload, same_name, 0,
                                       PreviewTile(3), {}, &open_state);
  ASSERT_TRUE(c.ok());
  EXPECT_NE(*a, *c);
  EXPECT_NE(*b, *c);

  // Re-opening source A with an unchanged source keeps the draft ahead and
  // asks the owner to re-send it; it is never overwritten.
  auto a_again = view.OpenPreviewTargetAsset(parent_a, same_name, 0,
                                             PreviewTile(3), {}, &open_state);
  ASSERT_TRUE(a_again.ok());
  EXPECT_EQ(*a_again, *a);
  EXPECT_EQ(open_state, PreviewOpenState::kDraftKept);
  EXPECT_EQ(view.AssetById(*a)->pixels[0], 15);
  EXPECT_TRUE(view.IsAssetDirty(*a));

  // Both sides changed: draft kept, conflict reported.
  auto conflict = view.OpenPreviewTargetAsset(parent_a, same_name, 0,
                                              PreviewTile(7), {}, &open_state);
  ASSERT_TRUE(conflict.ok());
  EXPECT_EQ(open_state, PreviewOpenState::kConflict);
  EXPECT_EQ(view.AssetById(*a)->pixels[0], 15);

  // Once the owner confirms the source holds the draft, it is in sync again.
  auto committed = PreviewTile(3);
  committed[0] = 15;
  view.NoteSourcePreviewTile(*a, 0, committed);
  auto synced = view.OpenPreviewTargetAsset(parent_a, same_name, 0, committed,
                                            {}, &open_state);
  ASSERT_TRUE(synced.ok());
  EXPECT_EQ(open_state, PreviewOpenState::kRefreshed);
}

TEST(GraphicsScratchPreviewDraftTest,
     UndoWithSecondPreviewOpenOnlyTouchesTheEditedPreview) {
  const auto temp_dir = MakePreviewTempDir("undo");
  absl::Cleanup cleanup_dir = [&] {
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  };
  GraphicsEditorState state;
  UndoManager undo;
  GraphicsScratchView view(&state, &undo, (temp_dir / "lib.json").string());

  const PreviewIdentity parent_a{1, 1, 0x20};
  const PreviewIdentity parent_b{2, 1, 0x20};
  auto a = view.OpenPreviewTargetAsset(parent_a, "4bpp Preview $020", 0,
                                       PreviewTile(3), {});
  ASSERT_TRUE(a.ok());
  PaintPreviewPixel(view, *a, 0, 15);

  // Second preview opened after the edit was recorded.
  auto b = view.OpenPreviewTargetAsset(parent_b, "4bpp Preview $020", 0,
                                       PreviewTile(12), {});
  ASSERT_TRUE(b.ok());
  ASSERT_EQ(view.library().assets.size(), 2u);

  std::vector<uint64_t> mutated;
  view.SetAssetMutatedCallback(
      [&mutated](uint64_t id) { mutated.push_back(id); });

  ASSERT_TRUE(undo.Undo().ok());
  // First preview rolled back; the second asset and its draft survive.
  ASSERT_EQ(view.library().assets.size(), 2u);
  ASSERT_NE(view.AssetById(*a), nullptr);
  ASSERT_NE(view.AssetById(*b), nullptr);
  EXPECT_EQ(view.AssetById(*a)->pixels[0], 3);
  EXPECT_EQ(view.AssetById(*b)->pixels[0], 12);
  // The notification names only the edited asset; the owner can see it is
  // bound to a different source than the active one and must not send it.
  ASSERT_EQ(mutated.size(), 1u);
  EXPECT_EQ(mutated[0], *a);
  EXPECT_EQ(view.PreviewIdentityFor(mutated[0])->parent_id, 1);
  EXPECT_NE(view.PreviewIdentityFor(mutated[0])->parent_id,
            view.PreviewIdentityFor(*b)->parent_id);

  ASSERT_TRUE(undo.Redo().ok());
  ASSERT_EQ(view.library().assets.size(), 2u);
  EXPECT_EQ(view.AssetById(*a)->pixels[0], 15);
  EXPECT_EQ(view.AssetById(*b)->pixels[0], 12);

  // Undo again, then re-open source A: the rolled-back draft is rebound and
  // matches the source, not another preview's pixels.
  ASSERT_TRUE(undo.Undo().ok());
  PreviewOpenState open_state = PreviewOpenState::kSeeded;
  auto a_again = view.OpenPreviewTargetAsset(parent_a, "4bpp Preview $020", 0,
                                             PreviewTile(3), {}, &open_state);
  ASSERT_TRUE(a_again.ok());
  EXPECT_EQ(*a_again, *a);
  EXPECT_EQ(open_state, PreviewOpenState::kRefreshed);
  EXPECT_EQ(view.AssetById(*a)->pixels[0], 3);
}

TEST(GraphicsScratchPreviewDraftTest, CleanReopenRefreshesWithoutMarkingDirty) {
  const auto temp_dir = MakePreviewTempDir("clean_reopen");
  absl::Cleanup cleanup_dir = [&] {
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  };
  GraphicsEditorState state;
  UndoManager undo;
  GraphicsScratchView view(&state, &undo, (temp_dir / "lib.json").string());

  const PreviewIdentity source{4, 1, 0x31};
  const PreviewIdentity other{5, 1, 0x31};
  PreviewOpenState open_state = PreviewOpenState::kConflict;
  auto id = view.OpenPreviewTargetAsset(
      source, "4bpp Preview $031", 0, PreviewTile(3),
      gfx::SnesPalette(std::vector<uint16_t>{0x0000, 0x001F}), &open_state);
  ASSERT_TRUE(id.ok());
  EXPECT_FALSE(view.IsAssetDirty(*id));
  const auto original_palette = view.AssetById(*id)->palette;

  // Source changed and nothing was drafted: the clean preview follows it,
  // including its palette, and stays clean.
  auto again = view.OpenPreviewTargetAsset(
      source, "renamed display label", 0, PreviewTile(5),
      gfx::SnesPalette(std::vector<uint16_t>{0x0000, 0x03E0}), &open_state);
  ASSERT_TRUE(again.ok());
  EXPECT_EQ(*again, *id);
  EXPECT_EQ(open_state, PreviewOpenState::kRefreshed);
  EXPECT_EQ(view.AssetById(*id)->pixels[0], 5);
  EXPECT_NE(view.AssetById(*id)->palette, original_palette);
  EXPECT_FALSE(view.IsAssetDirty(*id));
  EXPECT_EQ(view.library().assets.size(), 1u);

  // Another tile of the same source seeds without disturbing tile 0.
  auto tile1 = view.OpenPreviewTargetAsset(source, "x", 1, PreviewTile(6), {},
                                           &open_state);
  ASSERT_TRUE(tile1.ok());
  EXPECT_EQ(*tile1, *id);
  EXPECT_EQ(open_state, PreviewOpenState::kSeeded);
  EXPECT_EQ(view.AssetById(*id)->pixels[0], 5);
  EXPECT_EQ(view.AssetById(*id)->pixels[8], 6);

  // A different source never has its palette rewritten by the first one.
  auto other_id = view.OpenPreviewTargetAsset(
      other, "4bpp Preview $031", 0, PreviewTile(9),
      gfx::SnesPalette(std::vector<uint16_t>{0x0000, 0x7C00}), &open_state);
  ASSERT_TRUE(other_id.ok());
  EXPECT_NE(*other_id, *id);
  EXPECT_NE(view.AssetById(*other_id)->palette, view.AssetById(*id)->palette);
  EXPECT_FALSE(view.IsAssetDirty(*other_id));
}

TEST(GraphicsScratchPreviewDraftTest,
     OrdinaryFlushSkipsPreviewsAndOrdinaryHistoryKeepsThem) {
  const auto temp_dir = MakePreviewTempDir("flush");
  absl::Cleanup cleanup_dir = [&] {
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  };
  const std::string path = (temp_dir / "lib.json").string();
  GraphicsEditorState state;
  UndoManager undo;
  GraphicsScratchView view(&state, &undo, path);

  ASSERT_TRUE(view.CreateBlankAsset("Alpha", 3, {}, "").ok());
  const PreviewIdentity parent_a{1, 1, 0x20};
  const PreviewIdentity parent_b{2, 1, 0x20};
  auto a = view.OpenPreviewTargetAsset(parent_a, "4bpp Preview $020", 0,
                                       PreviewTile(3), {});
  ASSERT_TRUE(a.ok());
  PaintPreviewPixel(view, *a, 0, 15);
  // Preview edits alone never dirty the saved library.
  EXPECT_TRUE(view.Flush().ok());
  auto b = view.OpenPreviewTargetAsset(parent_b, "4bpp Preview $020", 0,
                                       PreviewTile(12), {});
  ASSERT_TRUE(b.ok());

  // An ordinary multi-asset edit creates and flushes a second asset.
  ASSERT_TRUE(view.CreateBlankAsset("Beta", 3, {}, "").ok());
  ASSERT_EQ(view.library().assets.size(), 4u);
  ASSERT_TRUE(view.Flush().ok());
  // Drafts stay dirty after the flush; the clean preview stays clean.
  EXPECT_TRUE(view.IsAssetDirty(*a));
  EXPECT_FALSE(view.IsAssetDirty(*b));

  {
    GraphicsEditorState state2;
    UndoManager undo2;
    GraphicsScratchView reloaded(&state2, &undo2, path);
    ASSERT_EQ(reloaded.library().assets.size(), 2u);
    EXPECT_EQ(reloaded.library().assets[0].name, "Alpha");
    EXPECT_EQ(reloaded.library().assets[1].name, "Beta");
  }

  // Undoing the ordinary creation keeps both live previews and their drafts;
  // Redo restores Beta without duplicating or dropping them.
  ASSERT_TRUE(undo.Undo().ok());
  ASSERT_EQ(view.library().assets.size(), 3u);
  ASSERT_NE(view.AssetById(*a), nullptr);
  ASSERT_NE(view.AssetById(*b), nullptr);
  EXPECT_EQ(view.AssetById(*a)->pixels[0], 15);
  EXPECT_EQ(view.AssetById(*b)->pixels[0], 12);
  ASSERT_TRUE(undo.Redo().ok());
  ASSERT_EQ(view.library().assets.size(), 4u);
  EXPECT_EQ(view.AssetById(*a)->pixels[0], 15);
  EXPECT_EQ(view.AssetById(*b)->pixels[0], 12);
  ASSERT_TRUE(view.Flush().ok());
  {
    GraphicsEditorState state3;
    UndoManager undo3;
    GraphicsScratchView reloaded(&state3, &undo3, path);
    EXPECT_EQ(reloaded.library().assets.size(), 2u);
  }
}

TEST(GraphicsScratchPreviewDraftTest, MalformedLibraryIsNeverTreatedAsValid) {
  const auto temp_dir = MakePreviewTempDir("malformed");
  absl::Cleanup cleanup_dir = [&] {
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  };
  const auto path = temp_dir / "lib.json";
  const std::string garbage = "{ this is not a scratch library";
  {
    std::ofstream out(path, std::ios::binary);
    out << garbage;
  }
  GraphicsEditorState state;
  UndoManager undo;
  GraphicsScratchView view(&state, &undo, path.string());

  auto id = view.OpenPreviewTargetAsset(
      PreviewIdentity{1, 1, 0x20}, "4bpp Preview $020", 0, PreviewTile(3), {});
  EXPECT_FALSE(id.ok());
  EXPECT_TRUE(view.library().assets.empty());
  EXPECT_TRUE(view.Flush().ok());

  // The unreadable file is left exactly as it was.
  std::ifstream in(path, std::ios::binary);
  const std::string after((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
  EXPECT_EQ(after, garbage);
}
// ---------------------------------------------------------------------------
// Lyra common shoreline kit unit tests (pure physical-page snapshots,
// destination-palette pixel matching, spatial collision/priority/hazard
// invariants, animation safety, semantic variant table, and placement bridge).
// ---------------------------------------------------------------------------

gfx::SnesPalette MakeTestShorelinePalette(uint16_t seed) {
  gfx::SnesPalette pal;
  pal.AddColor(gfx::SnesColor(static_cast<uint16_t>(0x0000)));
  for (int i = 1; i < 128; ++i) {
    const uint16_t r = static_cast<uint16_t>((i * 7 + seed * 3) & 0x1F);
    const uint16_t g = static_cast<uint16_t>((i * 11 + seed * 5 + 3) & 0x1F);
    const uint16_t b = static_cast<uint16_t>((i * 13 + seed * 7 + 7) & 0x1F);
    uint16_t bgr = static_cast<uint16_t>((b << 10) | (g << 5) | r);
    if (bgr == 0)
      bgr = 0x0421;
    pal.AddColor(gfx::SnesColor(bgr));
  }
  return pal;
}

std::array<uint8_t, 256> MakeShorelinePattern(uint8_t pal_row,
                                              uint8_t salt = 0) {
  std::array<uint8_t, 256> px{};
  const uint8_t base = static_cast<uint8_t>(pal_row * 16);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x) {
      // Top half: non-uniform shoreline water pattern; bottom half: bank/cliff.
      // Keep pixel (0,0) transparent (index 0) to exercise transparency checks.
      if (x == 0 && y == 0) {
        px[static_cast<size_t>(y * 16 + x)] = base;
        continue;
      }
      const uint8_t nibble =
          static_cast<uint8_t>(1 + ((x * 3 + y * 5 + salt) % 6));
      px[static_cast<size_t>(y * 16 + x)] = static_cast<uint8_t>(base + nibble);
    }
  }
  return px;
}

std::string EncodeHex4bppTile8(const std::array<uint8_t, 64>& nibbles) {
  std::array<uint8_t, 32> bytes{};
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      const uint8_t v = nibbles[static_cast<size_t>(y * 8 + x)] & 0x0F;
      for (int plane = 0; plane < 4; ++plane) {
        if ((v >> plane) & 1) {
          const size_t offset =
              static_cast<size_t>((plane / 2) * 16 + y * 2 + (plane % 2));
          bytes[offset] |= static_cast<uint8_t>(1u << (7 - x));
        }
      }
    }
  }
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (uint8_t b : bytes) {
    out.push_back(kHex[(b >> 4) & 0x0F]);
    out.push_back(kHex[b & 0x0F]);
  }
  return out;
}

std::array<uint8_t, 64> FlipTile8NibblesX(
    const std::array<uint8_t, 64>& nibbles) {
  std::array<uint8_t, 64> out{};
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      out[static_cast<size_t>(y * 8 + (7 - x))] =
          nibbles[static_cast<size_t>(y * 8 + x)];
    }
  }
  return out;
}

sea_zora::EffectiveAnimation MakeEffectiveAnimation(
    sea_zora::AnimationKind kind = sea_zora::AnimationKind::kStatic,
    int frame_count = 1, bool frames_differ = false,
    std::vector<std::string> frame_bytes = {}) {
  sea_zora::EffectiveAnimation anim;
  anim.kind = kind;
  anim.frame_count = frame_count;
  anim.frames_differ = frames_differ;
  anim.frame_bytes = std::move(frame_bytes);
  return anim;
}

lyra_shoreline::PhysicalTileRecord MakePhysicalTile(
    int screen, int tile16_id, const gfx::SnesPalette& palette,
    const std::array<uint8_t, 256>& indices,
    const std::array<uint8_t, 4>& tile_types,
    const std::array<bool, 4>& priority,
    sea_zora::SourceClass cls = sea_zora::SourceClass::kResident4bpp,
    int drawn_palette = 2, bool flip_x = false,
    const sea_zora::EffectiveAnimation& anim = MakeEffectiveAnimation(),
    bool external_hazard = false) {
  lyra_shoreline::PhysicalTileRecord rec;
  rec.tile16_id = tile16_id;
  rec.resolved = true;
  rec.has_collision = true;
  rec.tile_types = tile_types;
  rec.has_pixels = true;
  rec.blockset_indices = indices;

  rec.resolution.screen = screen;
  rec.resolution.built = true;
  for (int q = 0; q < 4; ++q) {
    auto& qs = rec.resolution.quadrants[q];
    qs.cls = cls;
    qs.basis = (cls == sea_zora::SourceClass::kResident4bpp)
                   ? sea_zora::DrawBasis::kDisplayOverride
                   : sea_zora::DrawBasis::kOperand;
    qs.drawn_tile8 = 0x100 + q;
    qs.drawn_palette = drawn_palette;
    qs.flip_x = flip_x;
    qs.flip_y = false;
    qs.priority = priority[q];
    qs.sheet = (cls == sea_zora::SourceClass::kResident4bpp) ? -1 : 0x05;
    qs.slot_character = q;
    qs.animation = anim;
    if (cls == sea_zora::SourceClass::kResident4bpp) {
      qs.resident.resolved = true;
      qs.resident.resource_id = "test_shore_sheet";
      qs.resident.resource_tile = static_cast<size_t>(q);
    }
    rec.resolution.signature[q] =
        absl::StrFormat("tile_%03X_q%d_%s_p%d", tile16_id, q,
                        priority[q] ? "hi" : "lo", drawn_palette);
  }
  lyra_shoreline::FinalizePhysicalTileRecord(&rec, palette, external_hazard);
  return rec;
}

lyra_shoreline::PhysicalPageSnapshot MakePageSnapshot(
    int screen, int parent_map, const gfx::SnesPalette& palette,
    std::vector<lyra_shoreline::PhysicalTileRecord> tiles) {
  lyra_shoreline::PhysicalPageSnapshot snap;
  snap.screen = screen;
  snap.parent_map = parent_map;
  snap.built = true;
  snap.palette = palette;
  snap.tiles = std::move(tiles);
  return snap;
}

lyra_shoreline::SemanticVariantEntry MakeValidVariantEntry(
    int src_screen, int dst_screen,
    const lyra_shoreline::PhysicalTileRecord& src,
    const lyra_shoreline::PhysicalTileRecord& dst,
    const std::string& revision = "rev-2026-01") {
  lyra_shoreline::SemanticVariantEntry e;
  e.variant_id = absl::StrFormat("var_%02X_%02X_%03X_%03X", src_screen,
                                 dst_screen, src.tile16_id, dst.tile16_id);
  e.region_id = "test_coral_island";
  e.source_screen = src_screen;
  e.dest_screen = dst_screen;
  e.source_tile16 = src.tile16_id;
  e.dest_tile16 = dst.tile16_id;
  e.hand_verified = true;
  e.verified_by = "coast_author";
  e.verified_revision = revision;
  e.source_role = lyra_shoreline::ShorelineDirectionalRole::kEdgeNorth;
  e.dest_role = lyra_shoreline::ShorelineDirectionalRole::kEdgeNorth;
  e.source_cliff_depth = lyra_shoreline::ShorelineCliffDepth::kLowBank;
  e.dest_cliff_depth = lyra_shoreline::ShorelineCliffDepth::kLowBank;
  const auto water_depth =
      lyra_shoreline::DeriveWaterDepthFromTileTypes(src.tile_types);
  e.source_water_depth = water_depth;
  e.dest_water_depth = water_depth;
  e.expected_collision_types = src.tile_types;
  e.expected_priority = src.PriorityArray();
  e.source_fingerprint = src.live_fingerprint;
  e.dest_fingerprint = dst.live_fingerprint;
  e.allow_different_colors = true;
  e.notes = "Hand-verified alternate-palette shoreline bank.";
  return e;
}

TEST(LyraShorelineKitTest,
     PrefersIdenticalIdWhenSafeAndRetainsTransparentHoles) {
  namespace ls = lyra_shoreline;
  const auto src_pal = MakeTestShorelinePalette(1);
  const auto dst_pal = MakeTestShorelinePalette(7);
  const std::array<uint8_t, 4> coast_col = {0x08, 0x08, 0x00, 0x00};
  const std::array<bool, 4> coast_pri = {false, false, true, true};

  const auto pat0 = MakeShorelinePattern(2, 0);
  const auto pat1 = MakeShorelinePattern(2, 2);
  const auto pat2 = MakeShorelinePattern(2, 4);

  auto src_page = MakePageSnapshot(
      0x10, 0x10, src_pal,
      {
          MakePhysicalTile(0x10, 0x120, src_pal, pat0, coast_col, coast_pri),
          MakePhysicalTile(0x10, 0x121, src_pal, pat1, coast_col, coast_pri),
          MakePhysicalTile(0x10, 0x122, src_pal, pat2, coast_col, coast_pri),
      });

  // Destination has identical IDs AND lower-numbered local duplicates.
  // Identical IDs must be preferred when safe.
  auto dst_page = MakePageSnapshot(
      0x22, 0x22, dst_pal,
      {
          MakePhysicalTile(0x22, 0x050, dst_pal, pat0, coast_col, coast_pri),
          MakePhysicalTile(0x22, 0x120, dst_pal, pat0, coast_col, coast_pri),
          MakePhysicalTile(0x22, 0x121, dst_pal, pat1, coast_col, coast_pri),
          MakePhysicalTile(0x22, 0x122, dst_pal, pat2, coast_col, coast_pri),
      });

  zelda3::TileBrush brush;
  brush.width = 2;
  brush.height = 2;
  brush.tile_ids = {0x120, zelda3::TileBrush::kTransparentTile, 0x121, 0x122};

  const auto res = ls::RemapShorelineBrush(src_page, dst_page, brush);
  ASSERT_TRUE(res.ok) << res.error;
  EXPECT_TRUE(res.placeable());
  EXPECT_EQ(res.identical_count, 3);
  EXPECT_EQ(res.remapped_local_count, 0);
  EXPECT_EQ(res.semantic_variant_count, 0);
  EXPECT_EQ(res.transparent_count, 1);
  EXPECT_EQ(res.remapped_brush.width, 2);
  EXPECT_EQ(res.remapped_brush.height, 2);
  EXPECT_EQ(res.remapped_brush.tile_ids,
            (std::vector<int>{0x120, zelda3::TileBrush::kTransparentTile, 0x121,
                              0x122}));
  EXPECT_EQ(res.cells[1].match_kind, ls::ShorelineMatchKind::kTransparent);
  EXPECT_EQ(res.cells[1].dest_tile16, zelda3::TileBrush::kTransparentTile);
}

TEST(LyraShorelineKitTest,
     RemapsToSafeLocalEquivalentViaDestinationPaletteAndTieBreaks) {
  namespace ls = lyra_shoreline;
  const auto src_pal = MakeTestShorelinePalette(2);
  auto dst_pal = MakeTestShorelinePalette(11);
  // Make palette row 5 carry identical BGR555 colors to palette row 2 on dest
  // so we can test rendered-color equivalence vs exact-index tie-breaking.
  for (int i = 1; i < 16; ++i) {
    dst_pal.UpdateColor(static_cast<size_t>(5 * 16 + i),
                        dst_pal[static_cast<size_t>(2 * 16 + i)]);
  }

  const std::array<uint8_t, 4> coast_col = {0x08, 0x08, 0x01, 0x01};
  const std::array<bool, 4> coast_pri = {false, false, true, false};
  const auto pat_row2 = MakeShorelinePattern(2, 1);
  const auto pat_row5_same_colors = MakeShorelinePattern(5, 1);
  const auto wrong_art = MakeShorelinePattern(3, 5);

  auto src_page = MakePageSnapshot(
      0x11, 0x10, src_pal,
      {MakePhysicalTile(0x11, 0x140, src_pal, pat_row2, coast_col, coast_pri)});

  // On destination:
  //  - 0x140 (identical ID) has wrong art -> unsafe.
  //  - 0x180 has identical rendered colors via row 5 (non-exact index).
  //  - 0x245 and 0x240 both match exact indices + source class; tie-breaker
  //    must deterministically choose lowest Tile16 ID (0x240).
  auto dst_page = MakePageSnapshot(
      0x25, 0x24, dst_pal,
      {
          MakePhysicalTile(0x25, 0x140, dst_pal, wrong_art, coast_col,
                           coast_pri),
          MakePhysicalTile(0x25, 0x180, dst_pal, pat_row5_same_colors,
                           coast_col, coast_pri,
                           sea_zora::SourceClass::kResident4bpp, 5),
          MakePhysicalTile(0x25, 0x245, dst_pal, pat_row2, coast_col,
                           coast_pri),
          MakePhysicalTile(0x25, 0x240, dst_pal, pat_row2, coast_col,
                           coast_pri),
      });

  zelda3::TileBrush brush;
  brush.width = 2;
  brush.height = 1;
  brush.tile_ids = {zelda3::TileBrush::kTransparentTile, 0x140};

  const auto res = ls::RemapShorelineBrush(src_page, dst_page, brush);
  ASSERT_TRUE(res.ok) << res.error;
  EXPECT_TRUE(res.placeable());
  EXPECT_EQ(res.identical_count, 0);
  EXPECT_EQ(res.remapped_local_count, 1);
  EXPECT_EQ(res.transparent_count, 1);
  EXPECT_EQ(res.remapped_brush.tile_ids,
            (std::vector<int>{zelda3::TileBrush::kTransparentTile, 0x240}));
  EXPECT_EQ(res.cells[1].match_kind, ls::ShorelineMatchKind::kLocalEquivalent);
  EXPECT_EQ(res.cells[1].dest_tile16, 0x240);

  // If 0x240 and 0x245 are forbidden/pinned, rendered-color match 0x180 still
  // succeeds deterministically.
  ls::ShorelineRemapOptions opts;
  opts.forbidden_dest_tile16_ids = {0x240, 0x245};
  const auto fallback_local =
      ls::RemapShorelineBrush(src_page, dst_page, brush, opts);
  ASSERT_TRUE(fallback_local.ok) << fallback_local.error;
  EXPECT_EQ(fallback_local.remapped_brush.tile_ids,
            (std::vector<int>{zelda3::TileBrush::kTransparentTile, 0x180}));
}

TEST(LyraShorelineKitTest,
     RefusesSpatialCollisionPriorityAndHazardsWithoutRawFallback) {
  namespace ls = lyra_shoreline;
  const auto src_pal = MakeTestShorelinePalette(3);
  const auto dst_pal = MakeTestShorelinePalette(4);

  const std::array<uint8_t, 4> north_edge = {0x08, 0x08, 0x00, 0x00};
  const std::array<uint8_t, 4> south_edge = {0x00, 0x00, 0x08, 0x08};
  const std::array<bool, 4> pri_ok = {false, false, true, false};
  const std::array<bool, 4> pri_bad = {false, false, false, false};

  const auto pat_ok = MakeShorelinePattern(2, 0);
  const auto pat_test = MakeShorelinePattern(2, 3);

  auto src_page = MakePageSnapshot(
      0x10, 0x10, src_pal,
      {
          MakePhysicalTile(0x10, 0x100, src_pal, pat_ok, north_edge, pri_ok),
          MakePhysicalTile(0x10, 0x101, src_pal, pat_test, north_edge, pri_ok),
      });

  zelda3::TileBrush brush;
  brush.width = 2;
  brush.height = 1;
  brush.tile_ids = {0x100, 0x101};

  const auto expect_blocked_no_raw_fallback =
      [&](const ls::PhysicalPageSnapshot& dst_page,
          const ls::ShorelineRemapOptions& opts, const char* label) {
        const auto res =
            ls::RemapShorelineBrush(src_page, dst_page, brush, opts);
        EXPECT_FALSE(res.ok) << label;
        EXPECT_FALSE(res.placeable()) << label;
        EXPECT_TRUE(res.remapped_brush.tile_ids.empty()) << label;
        EXPECT_EQ(res.identical_count, 1) << label;
        EXPECT_EQ(res.blocked_count, 1) << label;
        ASSERT_EQ(res.cells.size(), 2u) << label;
        EXPECT_EQ(res.cells[1].match_kind, ls::ShorelineMatchKind::kBlocked)
            << label;
        EXPECT_EQ(res.cells[1].dest_tile16, zelda3::TileBrush::kTransparentTile)
            << label;
      };

  // 1. Swapped spatial collision quadrants (north vs south bank).
  expect_blocked_no_raw_fallback(
      MakePageSnapshot(
          0x20, 0x20, dst_pal,
          {MakePhysicalTile(0x20, 0x100, dst_pal, pat_ok, north_edge, pri_ok),
           MakePhysicalTile(0x20, 0x101, dst_pal, pat_test, south_edge,
                            pri_ok)}),
      {}, "swapped collision quadrants");

  // 2. Single-quadrant priority mismatch.
  expect_blocked_no_raw_fallback(
      MakePageSnapshot(
          0x20, 0x20, dst_pal,
          {MakePhysicalTile(0x20, 0x100, dst_pal, pat_ok, north_edge, pri_ok),
           MakePhysicalTile(0x20, 0x101, dst_pal, pat_test, north_edge,
                            pri_bad)}),
      {}, "priority bit mismatch");

  // 3. Blocking hazards: $64 portal, $65 Minish-only, $20 pit, $50 interactive.
  const std::vector<std::pair<const char*, std::array<uint8_t, 4>>>
      hazard_cases = {
          {"portal $64", {0x08, 0x08, 0x64, 0x00}},
          {"minish $65", {0x08, 0x08, 0x65, 0x00}},
          {"pit $20", {0x08, 0x08, 0x20, 0x00}},
          {"interactive $50", {0x08, 0x08, 0x50, 0x00}},
      };
  for (const auto& [name, haz_col] : hazard_cases) {
    expect_blocked_no_raw_fallback(
        MakePageSnapshot(
            0x20, 0x20, dst_pal,
            {MakePhysicalTile(0x20, 0x100, dst_pal, pat_ok, north_edge, pri_ok),
             MakePhysicalTile(0x20, 0x101, dst_pal, pat_test, haz_col,
                              pri_ok)}),
        {}, name);
  }

  // 4. External hazard flag and forbidden/pinned destination Tile16 ID.
  expect_blocked_no_raw_fallback(
      MakePageSnapshot(
          0x20, 0x20, dst_pal,
          {MakePhysicalTile(0x20, 0x100, dst_pal, pat_ok, north_edge, pri_ok),
           MakePhysicalTile(0x20, 0x101, dst_pal, pat_test, north_edge, pri_ok,
                            sea_zora::SourceClass::kResident4bpp, 2, false,
                            MakeEffectiveAnimation(),
                            /*external_hazard=*/true)}),
      {}, "external hazard");

  ls::ShorelineRemapOptions pin_opts;
  pin_opts.forbidden_dest_tile16_ids = {0x101};
  expect_blocked_no_raw_fallback(
      MakePageSnapshot(
          0x20, 0x20, dst_pal,
          {MakePhysicalTile(0x20, 0x100, dst_pal, pat_ok, north_edge, pri_ok),
           MakePhysicalTile(0x20, 0x101, dst_pal, pat_test, north_edge,
                            pri_ok)}),
      pin_opts, "forbidden/pinned destination Tile16");
}

TEST(LyraShorelineKitTest,
     EnforcesAnimationSafetyIncludingFlipCompensatedProjectFrames) {
  namespace ls = lyra_shoreline;
  const auto src_pal = MakeTestShorelinePalette(5);
  const auto dst_pal = MakeTestShorelinePalette(6);
  const std::array<uint8_t, 4> water_col = {0x08, 0x08, 0x08, 0x08};
  const std::array<bool, 4> water_pri = {false, false, false, false};
  const auto pat = MakeShorelinePattern(2, 2);

  std::array<uint8_t, 64> f0{}, f1{}, f1_drift{};
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      const size_t idx = static_cast<size_t>(y * 8 + x);
      f0[idx] = static_cast<uint8_t>(1 + ((x + y) % 5));
      f1[idx] = static_cast<uint8_t>(2 + ((x * 2 + y) % 5));
      f1_drift[idx] = static_cast<uint8_t>(3 + ((x + y * 3) % 5));
    }
  }
  const sea_zora::EffectiveAnimation src_anim =
      MakeEffectiveAnimation(sea_zora::AnimationKind::kProjectFrames, 2, true,
                             {EncodeHex4bppTile8(f0), EncodeHex4bppTile8(f1)});
  const sea_zora::EffectiveAnimation flipped_dst_anim =
      MakeEffectiveAnimation(sea_zora::AnimationKind::kProjectFrames, 2, true,
                             {EncodeHex4bppTile8(FlipTile8NibblesX(f0)),
                              EncodeHex4bppTile8(FlipTile8NibblesX(f1))});
  const sea_zora::EffectiveAnimation drifted_dst_anim = MakeEffectiveAnimation(
      sea_zora::AnimationKind::kProjectFrames, 2, true,
      {EncodeHex4bppTile8(f0), EncodeHex4bppTile8(f1_drift)});

  auto src_page = MakePageSnapshot(
      0x10, 0x10, src_pal,
      {MakePhysicalTile(0x10, 0x190, src_pal, pat, water_col, water_pri,
                        sea_zora::SourceClass::kResident4bpp, 2,
                        /*flip_x=*/false, src_anim)});

  zelda3::TileBrush brush;
  brush.width = 1;
  brush.height = 1;
  brush.tile_ids = {0x190};

  // 1. Frame-1 drift (even when frame 0 matches) must be refused.
  auto drifted_page = MakePageSnapshot(
      0x21, 0x21, dst_pal,
      {MakePhysicalTile(0x21, 0x190, dst_pal, pat, water_col, water_pri,
                        sea_zora::SourceClass::kResident4bpp, 2,
                        /*flip_x=*/false, drifted_dst_anim)});
  const auto drifted_res =
      ls::RemapShorelineBrush(src_page, drifted_page, brush);
  EXPECT_FALSE(drifted_res.ok);
  EXPECT_TRUE(drifted_res.remapped_brush.tile_ids.empty());

  // 2. Static destination tile replacing animated source must be refused.
  auto static_page = MakePageSnapshot(
      0x21, 0x21, dst_pal,
      {MakePhysicalTile(0x21, 0x190, dst_pal, pat, water_col, water_pri)});
  const auto static_res = ls::RemapShorelineBrush(src_page, static_page, brush);
  EXPECT_FALSE(static_res.ok);

  // 3. Flip-compensated local equivalent (dest flip_x = true with horizontally
  //    mirrored 4bpp frame bytes) produces identical rendered frames -> safe.
  auto flip_ok_page = MakePageSnapshot(
      0x21, 0x21, dst_pal,
      {MakePhysicalTile(0x21, 0x210, dst_pal, pat, water_col, water_pri,
                        sea_zora::SourceClass::kResident4bpp, 2,
                        /*flip_x=*/true, flipped_dst_anim)});
  const auto flip_res = ls::RemapShorelineBrush(src_page, flip_ok_page, brush);
  ASSERT_TRUE(flip_res.ok) << flip_res.error;
  EXPECT_EQ(flip_res.remapped_local_count, 1);
  EXPECT_EQ(flip_res.remapped_brush.tile_ids, (std::vector<int>{0x210}));
}

TEST(LyraShorelineKitTest,
     AcceptsFreshHandVerifiedSemanticVariantAndRoundTripsJson) {
  namespace ls = lyra_shoreline;
  const auto src_pal = MakeTestShorelinePalette(1);
  const auto dst_pal = MakeTestShorelinePalette(13);
  const std::array<uint8_t, 4> north_bank = {0x08, 0x08, 0x00, 0x00};
  const std::array<bool, 4> bank_pri = {false, false, true, true};

  // Source uses palette row 2; destination regional shoreline uses palette row
  // 6 (intentionally different colors) at a different local Tile16 ID.
  const auto src_tile = MakePhysicalTile(
      0x10, 0x130, src_pal, MakeShorelinePattern(2, 0), north_bank, bank_pri,
      sea_zora::SourceClass::kResident4bpp, 2);
  const auto dst_variant_tile = MakePhysicalTile(
      0x33, 0x275, dst_pal, MakeShorelinePattern(6, 4), north_bank, bank_pri,
      sea_zora::SourceClass::kResident4bpp, 6);

  const auto src_page = MakePageSnapshot(0x10, 0x10, src_pal, {src_tile});
  const auto dst_page =
      MakePageSnapshot(0x33, 0x33, dst_pal, {dst_variant_tile});

  zelda3::TileBrush brush;
  brush.width = 1;
  brush.height = 1;
  brush.tile_ids = {0x130};

  // Without semantic variant table, different-color regional tile fails closed.
  const auto without_table = ls::RemapShorelineBrush(src_page, dst_page, brush);
  EXPECT_FALSE(without_table.ok);
  EXPECT_TRUE(without_table.remapped_brush.tile_ids.empty());

  // Build explicit hand-verified semantic variant table and round-trip JSON.
  ls::SemanticVariantTable table;
  table.revision = "coast-rev-4";
  table.entries.push_back(MakeValidVariantEntry(
      0x10, 0x33, src_tile, dst_variant_tile, "coast-rev-4"));
  const std::string json_text = ls::SerializeSemanticVariantTableJson(table);
  const auto parsed = ls::ParseSemanticVariantTableJson(json_text);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->entries.size(), 1u);
  EXPECT_EQ(parsed->entries[0], table.entries[0]);

  ls::ShorelineRemapOptions opts;
  opts.variant_table = &(*parsed);
  opts.expected_variant_revision = "coast-rev-4";

  const auto with_table =
      ls::RemapShorelineBrush(src_page, dst_page, brush, opts);
  ASSERT_TRUE(with_table.ok) << with_table.error;
  EXPECT_TRUE(with_table.placeable());
  EXPECT_EQ(with_table.semantic_variant_count, 1);
  EXPECT_EQ(with_table.remapped_brush.tile_ids, (std::vector<int>{0x275}));
  EXPECT_EQ(with_table.cells[0].match_kind,
            ls::ShorelineMatchKind::kSemanticVariant);
  EXPECT_EQ(with_table.cells[0].matched_variant_id,
            table.entries[0].variant_id);
  EXPECT_EQ(with_table.cells[0].matched_role, "edge_north");
}

TEST(LyraShorelineKitTest,
     RefusesIncompleteStaleAmbiguousAndUnsafeSemanticVariants) {
  namespace ls = lyra_shoreline;
  const auto src_pal = MakeTestShorelinePalette(2);
  const auto dst_pal = MakeTestShorelinePalette(14);
  const std::array<uint8_t, 4> north_bank = {0x08, 0x08, 0x00, 0x00};
  const std::array<bool, 4> bank_pri = {false, false, true, true};

  const auto src_tile = MakePhysicalTile(
      0x10, 0x131, src_pal, MakeShorelinePattern(2, 1), north_bank, bank_pri,
      sea_zora::SourceClass::kResident4bpp, 2);
  const auto dst_tile = MakePhysicalTile(
      0x34, 0x280, dst_pal, MakeShorelinePattern(6, 5), north_bank, bank_pri,
      sea_zora::SourceClass::kResident4bpp, 6);

  const auto src_page = MakePageSnapshot(0x10, 0x10, src_pal, {src_tile});
  const auto dst_page = MakePageSnapshot(0x34, 0x34, dst_pal, {dst_tile});
  zelda3::TileBrush brush;
  brush.width = 1;
  brush.height = 1;
  brush.tile_ids = {0x131};

  const auto expect_rejected = [&](const ls::SemanticVariantTable& tbl,
                                   ls::VariantRejectionReason expected_reason,
                                   const ls::PhysicalPageSnapshot& sp,
                                   const ls::PhysicalPageSnapshot& dp,
                                   std::optional<std::string> exp_rev = "rev-1",
                                   std::set<int> forbidden = {}) {
    ls::ShorelineRemapOptions opts;
    opts.variant_table = &tbl;
    opts.expected_variant_revision = std::move(exp_rev);
    opts.forbidden_dest_tile16_ids = std::move(forbidden);
    const auto res = ls::RemapShorelineBrush(sp, dp, brush, opts);
    EXPECT_FALSE(res.ok) << ls::VariantRejectionReasonName(expected_reason);
    EXPECT_TRUE(res.remapped_brush.tile_ids.empty());
    ASSERT_EQ(res.cells.size(), 1u);
    EXPECT_EQ(res.cells[0].match_kind, ls::ShorelineMatchKind::kBlocked);
    EXPECT_EQ(res.cells[0].dest_tile16, zelda3::TileBrush::kTransparentTile);
    EXPECT_EQ(res.cells[0].variant_rejection, expected_reason)
        << res.cells[0].reason;
  };

  const auto base_entry =
      MakeValidVariantEntry(0x10, 0x34, src_tile, dst_tile, "rev-1");

  // 1. Incomplete (missing expected_priority).
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.expected_priority.reset();
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kIncomplete, src_page,
                    dst_page);
  }
  // 2. Not hand_verified.
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.hand_verified = false;
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kNotHandVerified, src_page,
                    dst_page);
  }
  // 3. Stale revision tag.
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-old";
    auto e = base_entry;
    e.verified_revision = "rev-old";
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kStaleRevision, src_page,
                    dst_page, "rev-new");
  }
  // 4. Stale source fingerprint after source tile pixel edit.
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    tbl.entries.push_back(base_entry);
    auto edited_src_px = src_tile.blockset_indices;
    edited_src_px[17] ^= 1;
    const auto edited_src =
        MakePhysicalTile(0x10, 0x131, src_pal, edited_src_px, north_bank,
                         bank_pri, sea_zora::SourceClass::kResident4bpp, 2);
    expect_rejected(tbl, ls::VariantRejectionReason::kStaleSourceFingerprint,
                    MakePageSnapshot(0x10, 0x10, src_pal, {edited_src}),
                    dst_page);
  }
  // 5. Stale dest fingerprint after destination palette edit.
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    tbl.entries.push_back(base_entry);
    auto edited_pal = dst_pal;
    edited_pal.UpdateColor(6 * 16 + 1,
                           gfx::SnesColor(static_cast<uint16_t>(0x7FFF)));
    const auto edited_dst = MakePhysicalTile(
        0x34, 0x280, edited_pal, dst_tile.blockset_indices, north_bank,
        bank_pri, sea_zora::SourceClass::kResident4bpp, 6);
    expect_rejected(tbl, ls::VariantRejectionReason::kStaleDestFingerprint,
                    src_page,
                    MakePageSnapshot(0x34, 0x34, edited_pal, {edited_dst}));
  }
  // 6. Directional role mismatch.
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.dest_role = ls::ShorelineDirectionalRole::kEdgeSouth;
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kRoleMismatch, src_page,
                    dst_page);
  }
  // 7. Cliff depth mismatch.
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.dest_cliff_depth = ls::ShorelineCliffDepth::kTallCliff;
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kCliffDepthMismatch,
                    src_page, dst_page);
  }
  // 8. Water depth disagrees with live collision ($08 deep vs declared shallow).
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.source_water_depth = ls::ShorelineWaterDepth::kShallowWater;
    e.dest_water_depth = ls::ShorelineWaterDepth::kShallowWater;
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kWaterDepthMismatch,
                    src_page, dst_page);
  }
  // 9. Collision mismatch against live destination tile.
  {
    const std::array<uint8_t, 4> diff_col = {0x08, 0x01, 0x00, 0x00};
    const auto bad_dst = MakePhysicalTile(
        0x34, 0x280, dst_pal, dst_tile.blockset_indices, diff_col, bank_pri,
        sea_zora::SourceClass::kResident4bpp, 6);
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.dest_fingerprint = bad_dst.live_fingerprint;
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kCollisionMismatch,
                    src_page, MakePageSnapshot(0x34, 0x34, dst_pal, {bad_dst}));
  }
  // 10. Priority mismatch against live destination tile.
  {
    const std::array<bool, 4> diff_pri = {false, false, false, true};
    const auto bad_dst = MakePhysicalTile(
        0x34, 0x280, dst_pal, dst_tile.blockset_indices, north_bank, diff_pri,
        sea_zora::SourceClass::kResident4bpp, 6);
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.dest_fingerprint = bad_dst.live_fingerprint;
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kPriorityMismatch,
                    src_page, MakePageSnapshot(0x34, 0x34, dst_pal, {bad_dst}));
  }
  // 11. Hazard unsafe (pinned/forbidden target or $64/$65 hazard).
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    tbl.entries.push_back(base_entry);
    expect_rejected(tbl, ls::VariantRejectionReason::kHazardUnsafe, src_page,
                    dst_page, "rev-1", /*forbidden=*/{0x280});
  }
  // 12. Animation unsafe (static source mapped to animated dest variant).
  {
    const sea_zora::EffectiveAnimation anim =
        MakeEffectiveAnimation(sea_zora::AnimationKind::kNativeSheet, 3, true);
    const auto anim_dst = MakePhysicalTile(
        0x34, 0x280, dst_pal, dst_tile.blockset_indices, north_bank, bank_pri,
        sea_zora::SourceClass::kAnimated, 6, false, anim);
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.dest_fingerprint = anim_dst.live_fingerprint;
    tbl.entries.push_back(e);
    expect_rejected(tbl, ls::VariantRejectionReason::kAnimationUnsafe, src_page,
                    MakePageSnapshot(0x34, 0x34, dst_pal, {anim_dst}));
  }
  // 13. Color mismatch when allow_different_colors == false.
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e = base_entry;
    e.allow_different_colors = false;
    tbl.entries.push_back(e);
    expect_rejected(tbl,
                    ls::VariantRejectionReason::kColorMismatchWhenDisallowed,
                    src_page, dst_page);
  }
  // 14. Ambiguous duplicate entries for same (source_screen, dest_screen, tile).
  {
    ls::SemanticVariantTable tbl;
    tbl.revision = "rev-1";
    auto e1 = base_entry;
    e1.variant_id = "dup_a";
    auto e2 = base_entry;
    e2.variant_id = "dup_b";
    tbl.entries.push_back(e1);
    tbl.entries.push_back(e2);
    expect_rejected(tbl, ls::VariantRejectionReason::kAmbiguousDuplicate,
                    src_page, dst_page);
  }
  // 15. Strict JSON validation rejects malformed schema and non-string enums.
  EXPECT_FALSE(
      ls::ParseSemanticVariantTableJson(R"({"schema":"wrong","version":1})")
          .ok());
  EXPECT_FALSE(
      ls::ParseSemanticVariantTableJson(
          R"({"schema":"yaze.lyra_shoreline_variants.v1","version":1,"revision":"r1","entries":[{"variant_id":"v1","source_role":42}]})")
          .ok());
}

TEST(LyraShorelineKitTest, LiveFailClosedControlsAndEvaluatePlacementBridge) {
  namespace ls = lyra_shoreline;

  // 1. Live Overworld overload fails closed when Overworld is unloaded.
  zelda3::Overworld unloaded_ow(nullptr);
  zelda3::TileBrush brush;
  brush.width = 1;
  brush.height = 1;
  brush.tile_ids = {0x120};
  const auto unloaded_res =
      ls::RemapShorelineBrush(unloaded_ow, brush, 0x10, 0x22);
  EXPECT_FALSE(unloaded_res.ok);
  EXPECT_TRUE(unloaded_res.remapped_brush.tile_ids.empty());

  // 2. Dirty graphics flag fails closed even when snapshots otherwise match.
  const auto src_pal = MakeTestShorelinePalette(1);
  const auto dst_pal = MakeTestShorelinePalette(8);
  const std::array<uint8_t, 4> col = {0x08, 0x08, 0x00, 0x00};
  const std::array<bool, 4> pri = {false, false, true, false};
  const auto pat = MakeShorelinePattern(2, 0);
  const auto src_page =
      MakePageSnapshot(0x10, 0x10, src_pal,
                       {MakePhysicalTile(0x10, 0x120, src_pal, pat, col, pri)});
  const auto dst_page_v1 =
      MakePageSnapshot(0x22, 0x22, dst_pal,
                       {MakePhysicalTile(0x22, 0x240, dst_pal, pat, col, pri)});

  ls::ShorelineRemapOptions dirty_opts;
  dirty_opts.graphics_dirty = true;
  const auto dirty_res =
      ls::RemapShorelineBrush(src_page, dst_page_v1, brush, dirty_opts);
  EXPECT_FALSE(dirty_res.ok);
  EXPECT_TRUE(dirty_res.remapped_brush.tile_ids.empty());

  // 3. Bridge into formation::EvaluatePlacement via ToVerifiedPlacementCheck.
  const auto armed_remap =
      ls::RemapShorelineBrush(src_page, dst_page_v1, brush);
  ASSERT_TRUE(armed_remap.ok) << armed_remap.error;
  ASSERT_EQ(armed_remap.remapped_brush.tile_ids, (std::vector<int>{0x240}));

  const auto eval_at_anchor = [&](const ls::PhysicalPageSnapshot& live_dst) {
    formation::PlacementRequest req;
    req.source_screen = 0x10;
    req.dest_screen = 0x22;
    req.brush = &armed_remap.remapped_brush;
    req.anchor_x = 10;
    req.anchor_y = 10;
    req.width = armed_remap.remapped_brush.width;
    req.height = armed_remap.remapped_brush.height;
    req.screen_of = [](int gx, int gy) -> std::optional<int> {
      if (gx < 0 || gy < 0 || gx >= 32 || gy >= 32)
        return std::nullopt;
      return 0x22;
    };
    req.tile_at = [](int, int) -> std::optional<int> {
      return 0x000;
    };
    req.fresh = true;
    req.check_override = [&](bool /*fresh*/) {
      const auto live_remap =
          ls::RemapShorelineBrush(src_page, live_dst, brush);
      return ls::ToVerifiedPlacementCheck(live_remap,
                                          armed_remap.remapped_brush);
    };
    return formation::EvaluatePlacement(req);
  };

  // Unchanged destination page -> placement allowed with stable fingerprint.
  const auto ok_verdict = eval_at_anchor(dst_page_v1);
  EXPECT_TRUE(ok_verdict.allowed) << ok_verdict.headline;
  EXPECT_NE(ok_verdict.fingerprint, 0u);

  // Destination local catalog drifts (0x240 replaced by 0x241) -> stale armed
  // brush is refused by ToVerifiedPlacementCheck + EvaluatePlacement.
  const auto dst_page_v2 =
      MakePageSnapshot(0x22, 0x22, dst_pal,
                       {MakePhysicalTile(0x22, 0x241, dst_pal, pat, col, pri)});
  const auto stale_verdict = eval_at_anchor(dst_page_v2);
  EXPECT_FALSE(stale_verdict.allowed);
  EXPECT_NE(stale_verdict.headline.find("stale"), std::string::npos)
      << stale_verdict.headline;
}

}  // namespace
}  // namespace yaze::editor
