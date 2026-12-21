#include "app/editor/overworld/entity/entity_workbench.h"
#include "app/editor/overworld/entity/exit_door_draw.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/registry/content_registry.h"
#include "app/gui/automation/widget_id_registry.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string_view>
#include <tuple>
#include <vector>
#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/editor/overworld/plan_art_review.h"
#include "app/editor/overworld/plan_art_store.h"
#include "app/editor/overworld/plan_art_stroke.h"
#include "app/gui/canvas/canvas_types.h"
#include "app/gui/core/drag_drop.h"
#include "core/proposal_queue.h"

#include <gtest/gtest.h>

#include "app/editor/overworld/canvas/overworld_canvas_renderer.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"
#include "test_utils/overworld_model_test_peer.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_map.h"

#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/painter_sheet_study.h"
#include "app/gui/automation/widget_id_registry.h"
namespace yaze::editor {

class OverworldEditorStateTestPeer {
 public:
  static auto ReturnCursor(const OverworldEditor& e) {
    return e.GraphicsReturnCursor();
  }
  static bool Planning(const OverworldEditor& e) { return e.PlanningArt(); }
  static MinishTerrain* OpenMinish(OverworldEditor& e) {
    e.EnterMinish();
    return e.minish_.get();
  }
  static void CloseMinish(OverworldEditor& e) { e.LeaveMinish(); }
  static bool ScratchCatalog(OverworldEditor& e) {
    return e.DrawScratchCatalog();
  }
  static void PlanWindow(OverworldEditor& e) { e.DrawPlanArtWindow(nullptr); }
  static void SeedTerrainHistory(OverworldEditor& e) {
    auto& cell = e.overworld_.GetMapTiles(0)[42][3];
    e.CreateUndoPoint(1, 0, 42, 3, cell);
    cell = 0x123;
    e.FinalizePaintOperation();
  }
  static bool CopiesEmpty(const OverworldEditor& e) {
    return e.catalog_drop_.stroke_copies.empty();
  }
  static size_t CopyCount(const OverworldEditor& e) {
    return e.catalog_drop_.stroke_copies.size();
  }
  static bool PlacementOpen(const OverworldEditor& e) {
    return e.catalog_drop_.active;
  }
  static void OpenPlanReview(OverworldEditor& e, plan_art::Review pending) {
    ASSERT_TRUE(e.catalog_drop_.sketch);
    e.catalog_drop_.active = true;
    e.catalog_drop_.BindPlanReview(std::move(pending));
  }
  static void SurfaceCanvas(OverworldEditor& e, const gui::CanvasRuntime& canvas,
                            const plan_art::SurfacePlane& plane) {
    e.DrawSurfacePlanCanvas(canvas, plane);
  }
  static void PlanTools(OverworldEditor& e,
                        const plan_art::Surface* target = nullptr) {
    gui::WidgetIdRegistry::Instance().Clear();
    // A map frame checks bindings without submitting any controls, even
    // during a drag, source change, failed save or narrow-pane recovery.
    const auto cursor = ImGui::GetCursorScreenPos();
    const auto vertices = ImGui::GetWindowDrawList()->VtxBuffer.Size;
    e.SyncArtPlan(target);
    EXPECT_EQ(ImGui::GetCursorScreenPos().x, cursor.x);
    EXPECT_EQ(ImGui::GetCursorScreenPos().y, cursor.y);
    EXPECT_EQ(ImGui::GetWindowDrawList()->VtxBuffer.Size, vertices);
    EXPECT_TRUE(gui::WidgetIdRegistry::Instance().GetAllWidgets().empty());
    if (const auto action = e.DrawArtPlanMenu())
      e.DrawArtPlanTools(target, *action);
    e.DrawArtPlanTools(target);
  }
  static ImVec2 PlanControl(const char* label) {
    for (const auto& [key, widget] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (widget.window_name != "Plan tools" || widget.label != label ||
          !widget.visible || !widget.enabled || !widget.bounds.valid)
        continue;
      const auto& b = widget.bounds;
      const auto* host = ImGui::FindWindowByName("Plan tools");
      if (!host)
        break;
      EXPECT_GE(b.min_x, host->InnerClipRect.Min.x) << label;
      EXPECT_LE(b.max_x, host->InnerClipRect.Max.x) << label;
      EXPECT_GE(b.min_y, host->InnerClipRect.Min.y) << label;
      EXPECT_LE(b.max_y, host->InnerClipRect.Max.y) << label;
      return {(b.min_x + b.max_x) * .5f, (b.min_y + b.max_y) * .5f};
    }
    ADD_FAILURE() << "No visible, enabled Plan Art control: " << label;
    return {-1, -1};
  }
  static absl::Status Sketch(OverworldEditor& e,
                             const gui::CatalogArtDragPayload& p,
                             const OverworldContextTarget& t, bool move) {
    return e.SketchAt(p, t, move);
  }
  static int PlanPixels(OverworldEditor& e, bool hover = false,
                        float scale = 1.f, ImVec2 origin = {0, 0},
                        int pane_world = 0) {
    if (!e.PlanningArt())
      return 0;
    gui::CanvasRuntime canvas;
    canvas.hovered = hover;
    canvas.draw_list = ImGui::GetWindowDrawList();
    canvas.canvas_sz = ImVec2(4096, 4096);
    canvas.canvas_p0 = origin;
    canvas.scale = scale;
    return DrawPlan(e, canvas, pane_world);
  }
  static int DrawPlan(OverworldEditor& e, const gui::CanvasRuntime& canvas,
                      int pane_world = 0) {
    const int count = canvas.draw_list->VtxBuffer.Size;
    // Mirror DrawSplitPane's world scope for the catalog receiver.
    const int saved = e.current_world_;
    e.current_world_ = pane_world;
    e.DrawArtPlanCanvas(
        canvas, OverworldCanvasLayout(OverworldCanvasLayoutMode::kSingleWorld),
        pane_world);
    e.current_world_ = saved;
    return canvas.draw_list->VtxBuffer.Size - count;
  }
  static void StartItemDrag(OverworldEditor& editor,
                            zelda3::OverworldItem& item) {
    editor.SetCurrentEntity(&item);
    editor.dragged_entity_ = &item;
    editor.is_dragging_entity_ = true;
    editor.drag_item_snapshot_ = editor.CaptureItemUndoSnapshot();
  }
  static EditingMode CurrentMode(const OverworldEditor& editor) {
    return editor.current_mode;
  }
  static bool AutomationSetTile(OverworldEditor& editor, int x, int y,
                                int tile_id) {
    return editor.AutomationSetTile(x, y, tile_id);
  }
  static int AutomationGetTile(OverworldEditor& editor, int x, int y) {
    return editor.AutomationGetTile(x, y);
  }
  static absl::Status PlaceBrushAt(OverworldEditor& editor,
                                   const TileBrush& brush, int x, int y) {
    return editor.tile_painting_->PlaceBrushAt(brush, x, y);
  }
  static void InitEditorPaintingForTest(OverworldEditor& editor) {
    zelda3::OverworldModelTestPeer::SetLoaded(editor.overworld_, true);
    auto& tiles = *editor.overworld_.mutable_map_tiles();
    tiles.light_world.assign(256, std::vector<uint16_t>(256, 0));
    tiles.dark_world.assign(256, std::vector<uint16_t>(256, 0));
    tiles.special_world.assign(256, std::vector<uint16_t>(256, 0));
    editor.InitTilePaintingManager();
  }
  static void InitCanvasNavigationForTest(OverworldEditor& editor) {
    editor.InitCanvasNavigationManager();
  }
  static void AttachGameData(OverworldEditor& editor, zelda3::GameData* gd) {
    editor.game_data_ = gd;
    for (int id = 0; id < editor.overworld_.materialized_map_count(); ++id) {
      if (auto* map = editor.overworld_.mutable_overworld_map(id)) {
        map->SetGameData(gd);
      }
    }
  }
  static void SeedGraphicsCache(OverworldEditor& editor, int map_id) {
    auto bmp = std::make_unique<gfx::Bitmap>();
    bmp->Create(128, 32, 8, std::vector<uint8_t>(128 * 32, 1));
    editor.current_graphics_set_[map_id] = std::move(bmp);
  }
  static bool HasGraphicsCache(const OverworldEditor& editor, int map_id) {
    return editor.current_graphics_set_.contains(map_id);
  }
  static void ForceRefresh(OverworldEditor& editor, int map_id) {
    editor.ForceRefreshGraphics(map_id);
  }
  static zelda3::Overworld& World(OverworldEditor& editor) {
    return editor.overworld_;
  }
  static auto& PreviewBaseline(OverworldEditor& editor) {
    return editor.graphics_preview_baseline_;
  }
  static void DisableRefreshOnMap(OverworldEditor& editor, int map) {
    editor.current_map_ = map;
    editor.map_refresh_.reset();
  }
  static int CurrentMap(const OverworldEditor& editor) {
    return editor.current_map_;
  }
};

namespace {

TEST(OverworldEditorStateTest, PlanArtStrokeSpacingBacktrackAndSeams) {
  plan_art::Stroke path(1, 4, 6, 2, 3);
  ASSERT_TRUE(path.Sample(1, 4, 6));
  ASSERT_TRUE(path.Sample(1, 12, 6));
  ASSERT_TRUE(path.Sample(1, 4, 6));
  ASSERT_TRUE(path.Sample(1, 0, 0));
  EXPECT_FALSE(path.Sample(2, 0, 0));
  EXPECT_FALSE(path.Sample(1, 0, 31));
  const std::vector<std::pair<int, int>> expected{
      {4, 6}, {6, 6}, {8, 6}, {10, 6}, {12, 6}, {2, 3}, {0, 0}};
  EXPECT_EQ(path.stamps(), expected);
  plan_art::Stroke tile(0, 0, 0, 1, 1);
  ASSERT_TRUE(tile.Sample(0, 31, 31));
  EXPECT_EQ(tile.stamps().size(), 32u);
}

// Give retained writers and fresh readers a real editor ROM pointer without
// opening a cartridge. Compare the complete buffer as well as the dirty bit.
namespace {
struct PlanArtRomControl {
  Rom rom;
  std::vector<uint8_t> original;

  void Load() {
    original.assign(0x200000, 0);
    original.front() = 0x31;
    original[0x100000] = 0x72;
    original.back() = 0x93;
    ASSERT_TRUE(rom.LoadFromData(original).ok());
    ASSERT_TRUE(rom.is_loaded());
    ASSERT_FALSE(rom.dirty());
    ASSERT_TRUE(rom.vector() == original);
  }

  void Check(const OverworldEditor& editor, bool record = true) const {
    EXPECT_EQ(editor.rom(), &rom);
    EXPECT_TRUE(rom.is_loaded());
    EXPECT_FALSE(rom.dirty());
    EXPECT_TRUE(rom.vector() == original);
    const auto& bytes = rom.vector();
    if (!record || bytes.empty())
      return;
    ::testing::Test::RecordProperty(
        "plan_art_fixture_rom_sha256",
        core::ComputeSourceArtifactSha256(std::string_view(
            reinterpret_cast<const char*>(bytes.data()), bytes.size())));
  }
};
}  // namespace

TEST(OverworldEditorStateTest, GraphicsReturnRejectsReplacedSelection) {
  using Peer = OverworldEditorStateTestPeer;
  Rom rom;
  OverworldEditor editor(&rom);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(Peer::World(editor), 128);
  Peer::InitEditorPaintingForTest(editor);
  const auto cursor = [&] { return Peer::ReturnCursor(editor); };
  editor.set_current_map(0);
  editor.set_current_tile16(editor.tile16_editor().current_tile16());
  const auto start = cursor();
  ASSERT_EQ(start.map, 0);
  EXPECT_TRUE(start.StillCurrent(cursor()));
  EXPECT_TRUE(start.CanReturn(1, 7, false, false));
  EXPECT_FALSE(start.CanReturn(1, 7, true, false));
  EXPECT_FALSE(start.CanReturn(1, 7, false, true));
  EXPECT_TRUE(start.CanReturn(0, start.tile, true, false));

  editor.set_current_map(1);
  ASSERT_EQ(cursor().map, 1);
  editor.set_current_map(0);
  ASSERT_EQ(cursor().map, start.map);
  EXPECT_FALSE(start.StillCurrent(cursor()));
  const auto back = cursor();
  editor.set_current_tile16(start.tile + 1);
  editor.set_current_tile16(start.tile);
  EXPECT_FALSE(back.StillCurrent(cursor()));

  const auto empty = cursor();
  const TileBrush stamp{2, 1, {3, 4}};
  editor.SetSelectionBrush(stamp);
  const auto first = cursor();
  ASSERT_NE(first.active_brush, 0u);
  EXPECT_TRUE(first.StillCurrent(cursor()));
  EXPECT_FALSE(first.CanReturn(1, 7, false, false));
  editor.SetSelectionBrush(stamp);
  EXPECT_FALSE(first.StillCurrent(cursor()));
  ASSERT_NE(editor.selection_brush(), nullptr);
  EXPECT_EQ(editor.selection_brush()->tile_ids, stamp.tile_ids);
  const auto reloaded = cursor();
  editor.SetSelectionBrush(TileBrush{1, 2, {3, 4}});
  EXPECT_FALSE(reloaded.StillCurrent(cursor()));
  ASSERT_NE(editor.selection_brush(), nullptr);
  EXPECT_EQ(editor.selection_brush()->height, 2);
  editor.ClearSelectionBrush();
  EXPECT_EQ(cursor().active_brush, 0u);
  EXPECT_FALSE(empty.StillCurrent(cursor()));
}

TEST(OverworldEditorStateTest, MinishMenuFollowsTerrainHistory) {
  using Peer = OverworldEditorStateTestPeer;
  project::YazeProject project;
  project.name = "Draft";
  project.filepath = "draft.yaze";
  ASSERT_TRUE(project.hack_manifest.LoadFromString(
      R"({"manifest_version":3,"hack_name":"Oracle of Secrets"})").ok());
  project::ApplyCapabilityTier(project::ProjectCapabilityTier::kYazeExpanded,
                               &project.feature_flags);
  PlanArtRomControl control;
  ASSERT_NO_FATAL_FAILURE(control.Load());
  auto data = std::make_unique<zelda3::GameData>();
  OverworldEditor editor(&control.rom);
  editor.SetProjectContextProvider([&] { return &project; });
  auto& model = Peer::World(editor);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(model, 128);
  Peer::InitEditorPaintingForTest(editor);
  Peer::AttachGameData(editor, data.get());
  auto* draft = Peer::OpenMinish(editor);
  ASSERT_TRUE(editor.IsMinishWorldActive());
  ASSERT_NE(draft, nullptr);
  draft->Create({});
  ASSERT_TRUE(editor.CanUndo());
  EXPECT_EQ(editor.GetUndoDescription(), "Create Minish page");
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(draft->page(), nullptr);
  ASSERT_TRUE(editor.CanRedo());
  EXPECT_EQ(editor.GetRedoDescription(), "Create Minish page");
  ASSERT_TRUE(editor.Redo().ok());
  ASSERT_NE(draft->page(), nullptr);
  draft->Paint(0, 0, {1, 1, {33}});
  EXPECT_EQ(editor.GetUndoDescription(), "Paint Minish terrain");
  ASSERT_TRUE(editor.Undo().ok());
  ASSERT_TRUE(editor.CanRedo());
  draft->Paint(0, 0, {1, 1, {34}});
  EXPECT_FALSE(editor.CanRedo());
  EXPECT_TRUE(editor.GetRedoDescription().empty());
  ASSERT_TRUE(editor.Undo().ok());
  ASSERT_TRUE(editor.Undo().ok());
  Peer::CloseMinish(editor);
  EXPECT_FALSE(editor.CanRedo());
  Peer::SeedTerrainHistory(editor);
  ASSERT_TRUE(editor.CanUndo());
  const auto ordinary = editor.GetUndoDescription();
  ASSERT_EQ(Peer::OpenMinish(editor), draft);
  EXPECT_FALSE(editor.CanUndo());
  EXPECT_TRUE(editor.GetUndoDescription().empty());
  EXPECT_TRUE(editor.CanRedo());
  Peer::CloseMinish(editor);
  EXPECT_TRUE(editor.CanUndo());
  EXPECT_EQ(editor.GetUndoDescription(), ordinary);
  EXPECT_EQ(model.GetMapTiles(0)[42][3], 0x123);
  control.Check(editor, false);
}

TEST(OverworldEditorStateTest, PlanArtSurfaceDropCompareAndSwitch) {
  const char* source = std::getenv("YAZE_TEST_PLAN_ART_CATALOG");
  if (!source || !*source)
    GTEST_SKIP() << "No private gate catalog";
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() /
      ("yaze-surface-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directory(root));
  struct Cleanup {
    fs::path root;
    ImGuiContext* previous;
    ImGuiContext* context;
    ~Cleanup() {
      ImGui::DestroyContext(context);
      ImGui::SetCurrentContext(previous);
      std::error_code ec;
      fs::remove_all(root, ec);
    }
  } cleanup{root, ImGui::GetCurrentContext(), ImGui::CreateContext()};
  ImGui::SetCurrentContext(cleanup.context);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {1600, 900};
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures |
                     ImGuiBackendFlags_RendererHasVtxOffset;
  io.ConfigInputTrickleEventQueue = false;
  ImGui::GetStyle().FontScaleMain = 1.15f;
  project::YazeProject project;
  project.filepath = (root / "project.yaze").string();
  project.art_catalog_file = source;
  PlanArtRomControl control;
  ASSERT_NO_FATAL_FAILURE(control.Load());
  OverworldEditor editor(&control.rom);
  editor.SetProjectContextProvider([&] { return &project; });
  using Peer = OverworldEditorStateTestPeer;
  auto& model = Peer::World(editor);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(model, 160);
  Peer::InitEditorPaintingForTest(editor);
  const auto grid = model.GetMapTiles(0);
  using Kind = plan_art::Surface::Kind;
  // One fixture directory for each independent process pair. Only the
  // writer creates output. The reader works on a throwaway copy.
  const auto* output = std::getenv("YAZE_TEST_SURFACE_RETAIN");
  const auto* input = std::getenv("YAZE_TEST_SURFACE_REOPEN");
  const auto* external = std::getenv("YAZE_TEST_SURFACE_SHELF");
  ASSERT_FALSE(input && output);
  const bool paired = input || output;
  if (paired) {
    ASSERT_TRUE(external && fs::is_regular_file(external));
    ASSERT_TRUE(fs::path(external).is_absolute());
    ASSERT_TRUE(fs::path(input ? input : output).is_absolute());
    if (output)
      ASSERT_TRUE(fs::create_directory(output));
  }
  const bool collision = std::getenv("YAZE_TEST_SAME_ID") != nullptr;
  const bool minish_pair = std::getenv("YAZE_TEST_MINISH_PAIR") != nullptr;
  ASSERT_FALSE(collision && minish_pair);
  const bool with_playable = collision || minish_pair;
  if (with_playable)
    ASSERT_TRUE(paired);
  for (int page : {0xc0, collision ? 0x94 : 0x04}) {
    if ((collision && page == 0xc0) || (minish_pair && page != 0xc0))
      continue;
    const int gx = page % 8 * 32 + 3;
    const int gy = page % 64 / 8 * 32 + 2;
    if (collision)
      model.GetMapTiles(2).at(gx).at(gy) = 0x123;
    const auto special = model.GetMapTiles(2);
    const auto* which = std::getenv("YAZE_TEST_SURFACE_TARGET");
    if (input) {
      ASSERT_TRUE(which && (std::string_view(which) == "minish" ||
                            std::string_view(which) == "overlay"));
      if (std::string_view(which) != (page == 0xc0 ? "minish" : "overlay"))
        continue;
    }
    const float width = page == 0xc0 ? 320.f : 900.f;
    plan_art::SurfacePlane plane{
        {page == 0xc0 ? Kind::kMinish : Kind::kRelocated, page, page,
         false, false, std::string(64, 'a')},
        std::vector<int>(1024, 17), 4, {8, 23}};
    plane.tiles[2 * 32 + 3] = 101;
    const auto tiles = plane.tiles;
    const auto dark = model.GetMapTiles(1);
    const auto check_terrain = [&]() {
      EXPECT_EQ(plane.tiles, tiles);
      EXPECT_EQ(model.GetMapTiles(0), grid);
      EXPECT_EQ(model.GetMapTiles(1), dark);
      EXPECT_EQ(model.GetMapTiles(2), special);
      control.Check(editor, false);
    };
    const std::string key = page == 0xc0 ? "minish" : "overlay";
    const auto filename = key + ".json";
    plan_art::Store saved;
    const auto reload = [&]() {
      return saved.LoadSurface(root, core::ProposalQueueDirectory(project),
                               plane.target).ok();
    };
    ASSERT_TRUE(reload());
    ASSERT_EQ(saved.revision(), 0u);
    if (input) {
      ASSERT_TRUE(fs::create_directories(saved.path().parent_path()));
      ASSERT_TRUE(fs::copy_file(fs::path(input) / filename, saved.path()));
      ASSERT_TRUE(reload());
    }
    const CatalogTileBrowserState* drag_shelf = nullptr;
    std::string ink;
    constexpr char garden[] =
        "mc.extra.sprites-seph-mc-style-minish-garden.p00_1";
    constexpr char second[] =
        "mc.gh.github-minish-pack-data-tilesets-out.p00_2";
    bool ordinary = false;
    bool light_control = minish_pair;
    const auto frame = [&](ImVec2 mouse, bool down) {
      io.AddMousePosEvent(mouse.x, mouse.y);
      io.AddMouseButtonEvent(0, down);
      ImGui::NewFrame();
      ImGui::SetNextWindowPos({0, 0});
      ImGui::SetNextWindowSize({width, 800});
      ImGui::Begin("Plan tools", nullptr, ImGuiWindowFlags_NoDecoration);
      Peer::PlanTools(editor, ordinary ? nullptr : &plane.target);
      ImGui::End();
      ImGui::SetNextWindowPos({920, 0});
      ImGui::SetNextWindowSize({650, 800});
      ImGui::Begin("Surface", nullptr, ImGuiWindowFlags_NoDecoration);
      ImGui::Button("Drag Crop", {128, 32});
      gui::BeginCatalogArtDragSource(
          drag_shelf ? external : source, drag_shelf ? second : garden,
          drag_shelf ? 0 : 16, 0, drag_shelf ? 32 : 16, 16,
          drag_shelf ? 3 : 4, drag_shelf);
      ImGui::SetCursorScreenPos({940, 100});
      ImGui::InvisibleButton("Drawing target", {512, 512});
      gui::CanvasRuntime canvas;
      canvas.canvas_p0 = {940, 100};
      canvas.scrolling = {-16, -16};
      canvas.canvas_sz = {512, 512};
      canvas.scale = 1.f;
      canvas.draw_list = ImGui::GetWindowDrawList();
      const int start = canvas.draw_list->VtxBuffer.Size;
      if (ordinary && light_control) {
        canvas.canvas_sz = {4096, 4096};
        canvas.hovered = ImGui::IsItemHovered();
        if (Peer::Planning(editor))
          Peer::DrawPlan(editor, canvas, 0);
      } else if (ordinary && collision) {
        canvas.scrolling.x -= (page % 8) * 512.f;
        canvas.scrolling.y -= (page % 64 / 8) * 512.f;
        canvas.canvas_sz = {4096, 4096};
        canvas.hovered = ImGui::IsItemHovered();
        // SyncArtPlan pauses the previous document on a target switch.
        // Match the normal and split renderers before accessing its sketch.
        if (Peer::Planning(editor))
          Peer::DrawPlan(editor, canvas, 2);
      } else if (ordinary)
        editor.AcceptCatalogArtDrop(canvas, OverworldCanvasLayout(
            OverworldCanvasLayoutMode::kSingleWorld));
      else
        Peer::SurfaceCanvas(editor, canvas, plane);
      const int count = canvas.draw_list->VtxBuffer.Size - start;
      ink.clear();
      for (int i = start; i < start + count; ++i) {
        const auto& vertex = canvas.draw_list->VtxBuffer[i];
        if (((vertex.col >> IM_COL32_A_SHIFT) & 255) != 192)
          continue;
        ink.append(reinterpret_cast<const char*>(&vertex.pos.x), sizeof(float));
        ink.append(reinterpret_cast<const char*>(&vertex.pos.y), sizeof(float));
        ink.append(reinterpret_cast<const char*>(&vertex.col), sizeof(ImU32));
      }
      ImGui::End();
      ImGui::Render();
      return count;
    };
    const ImVec2 button{960, 22}, site{980, 124};
    const auto click = [&](const char* label) {
      frame(button, false);
      const auto pos = Peer::PlanControl(label);
      frame(pos, true);
      frame(pos, false);
    };
    frame(button, false);
    click("Plan Art");
    ASSERT_TRUE(Peer::Planning(editor));
    const auto start_drag = [&]() {
      frame(button, false);
      frame(button, true);
      frame(site, true);
      return frame(site, true);
    };
    // Pair $94 with its relocated layer or $00 with Minish $C0 at shared
    // coordinates. Save a distinct crop on the playable screen, then check
    // both files in a fresh process with the other document present.
    const auto check_playable = [&]() {
      plan_art::Store playable;
      const auto reload_playable = [&]() {
        return playable.Load(root, core::ProposalQueueDirectory(project)).ok();
      };
      ASSERT_TRUE(reload_playable());
      ASSERT_NE(playable.path(), saved.path());
      ASSERT_TRUE(saved.CheckSaved(4).ok());
      if (input) {
        fs::create_directories(playable.path().parent_path());
        ASSERT_TRUE(fs::copy_file(fs::path(input) / "playable.json",
                                  playable.path()));
      }
      ordinary = true;
      frame(button, false);
      if (!Peer::Planning(editor))
        click("Plan Art");
      ASSERT_TRUE(Peer::Planning(editor));
      if (output) {
        ASSERT_GT(start_drag(), 0);
        frame(site, false);
        frame(button, false);
        ASSERT_TRUE(reload_playable());
        ASSERT_EQ(playable.placements().size(), 1u);
        click("Undo sketch");
        ASSERT_TRUE(reload_playable());
        ASSERT_TRUE(playable.placements().empty());
        click("Redo sketch");
      }
      frame(button, false);
      ASSERT_TRUE(reload_playable());
      ASSERT_EQ(playable.placements().size(), 1u);
      const auto& mark = playable.placements().front();
      EXPECT_FALSE(mark.surface.has_value());
      EXPECT_EQ(mark.map_id, minish_pair ? 0 : page);
      EXPECT_EQ(mark.x, 3);
      EXPECT_EQ(mark.y, 2);
      EXPECT_EQ(mark.asset_id, garden);
      EXPECT_EQ(mark.before, std::vector<int>{minish_pair ? 0 : 0x123});
      ASSERT_FALSE(ink.empty());
      RecordProperty("playable_ink", core::ComputeSourceArtifactSha256(ink));
      const auto hash = playable.SavedDigest(playable.revision());
      ASSERT_TRUE(hash.ok());
      RecordProperty("playable_plan", *hash);
      EXPECT_TRUE(saved.CheckSaved(4).ok());
      EXPECT_EQ(model.GetMapTiles(2), special);
      EXPECT_EQ(plane.tiles, tiles);
      if (output)
        ASSERT_TRUE(fs::copy_file(playable.path(),
                                  fs::path(output) / "playable.json"));
      ordinary = false;
      frame(button, false);
      if (!Peer::Planning(editor))
        click("Plan Art");
      frame(button, false);
      EXPECT_TRUE(Peer::Planning(editor));
      EXPECT_TRUE(playable.CheckSaved(playable.revision()).ok());
      EXPECT_TRUE(saved.CheckSaved(4).ok());
      control.Check(editor, false);
    };
    const auto evidence = [&]() {
      ASSERT_EQ(saved.placements().size(), 2u);
      ASSERT_EQ(saved.revision(), 4u);
      const auto& lower = saved.placements()[0];
      const auto& upper = saved.placements()[1];
      EXPECT_EQ(lower.asset_id, garden);
      EXPECT_EQ(upper.asset_id, second);
      EXPECT_EQ(upper.catalog_path, external);
      EXPECT_NE(lower.id, upper.id);
      EXPECT_EQ(lower.before, std::vector<int>{101});
      EXPECT_EQ(upper.before, (std::vector<int>{101, 17}));
      for (const auto& row : saved.placements()) {
        EXPECT_EQ(row.surface, plane.target);
        EXPECT_EQ(row.x, 3);
        EXPECT_EQ(row.y, 2);
        EXPECT_EQ(row.palette, plane.palette);
        EXPECT_EQ(row.sheets, plane.sheets);
      }
      const auto digest = saved.SavedDigest(4);
      ASSERT_TRUE(digest.ok());
      ASSERT_FALSE(ink.empty());
      // Validate the receipt against this specific saved drawing on both
      // sides of a process boundary. The on-screen label alone is ambiguous.
      const auto brief = saved.SurfaceBrief(plane);
      ASSERT_TRUE(brief.ok()) << brief.status();
      const auto receipt = nlohmann::json::parse(*brief, nullptr, false);
      const nlohmann::json expected = {
          {"schema", "yaze.surface_brief.v1"},
          {"revision", 4},
          {"count", 2},
          {"plan_sha256", *digest},
          {"surface", plane.target.Identity()},
          {"palette", 4},
          {"sheets", {8, 23}},
          // 1024 cells of 17 with 101 at row 2, column 3.
          {"tiles_sha256",
           "25303ef3ef80ca1ad02bd1f6ffc9f320d0a2179b4f40b63d73f1f0c9a2a9096f"}};
      ASSERT_EQ(receipt, expected);
      auto other = plane;
      other.tiles[2 * 32 + 3] = 0x123;  // playable $94 control
      EXPECT_FALSE(saved.SurfaceBrief(other).ok());
      other = plane;
      other.target.source_sha256[0] = 'b';
      EXPECT_FALSE(saved.SurfaceBrief(other).ok());
      RecordProperty(key + "_plan", *digest);
      RecordProperty(key + "_ink", core::ComputeSourceArtifactSha256(ink));
      RecordProperty(key + "_vertices", static_cast<int>(ink.size() / 12));
      check_terrain();
    };
    if (input) {
      frame(button, false);
      if (with_playable) {
        ASSERT_NO_FATAL_FAILURE(check_playable());
      }
      const auto disconnected = ink;
      ASSERT_FALSE(disconnected.empty());
      CatalogTileBrowserState browser;
      ASSERT_TRUE(LoadCatalogTileBrowser(browser, source).ok());
      frame(button, false);
      EXPECT_EQ(ink, disconnected);
      ASSERT_TRUE(LoadCatalogTileBrowser(browser, external).ok());
      frame(button, false);
      EXPECT_GT(ink.size(), disconnected.size());
      RecordProperty(key + "_disconnected",
                     static_cast<int>(disconnected.size() / 12));
      ASSERT_NO_FATAL_FAILURE(evidence());
      const auto reconnected = ink;
      click("Original map");
      EXPECT_TRUE(ink.empty());
      check_terrain();
      click("Original map");
      EXPECT_EQ(ink, reconnected);
      EXPECT_TRUE(saved.CheckSaved(4).ok());
      check_terrain();
      // The browser is process-wide. Reopen only one target per process.
      return;
    }
    ASSERT_GT(start_drag(), 0);
    frame(site, false);
    ASSERT_TRUE(reload());
    ASSERT_EQ(saved.placements().size(), 1u);
    const auto row = saved.placements().front();
    EXPECT_EQ(row.surface, plane.target);
    EXPECT_EQ(row.x, 3);
    EXPECT_EQ(row.y, 2);
    EXPECT_EQ(row.before, std::vector<int>{101});
    click("Original map");
    EXPECT_EQ(frame(button, false), 0);
    click("Original map");
    EXPECT_GT(frame(button, false), 0);
    click("Undo sketch");
    ASSERT_TRUE(reload());
    EXPECT_TRUE(saved.placements().empty());
    click("Redo sketch");
    ASSERT_TRUE(reload());
    ASSERT_EQ(saved.placements().size(), 1u);
    EXPECT_EQ(saved.placements().front(), row);
    if (output) {
      CatalogTileBrowserState browser;
      ASSERT_TRUE(LoadCatalogTileBrowser(browser, external).ok());
      drag_shelf = &browser;
      ASSERT_GT(start_drag(), 0);
      frame(site, false);
      frame(button, false);
      ASSERT_TRUE(reload());
      ASSERT_NO_FATAL_FAILURE(evidence());
      ASSERT_TRUE(fs::copy_file(saved.path(), fs::path(output) / filename));
      drag_shelf = nullptr;
      if (with_playable) {
        ASSERT_NO_FATAL_FAILURE(check_playable());
        ASSERT_NO_FATAL_FAILURE(evidence());
        return;
      }
    }
    auto revision = saved.revision();
    ASSERT_TRUE(editor.SketchHistoryAvailable(false, &plane.target));
    ASSERT_TRUE(saved.CheckSaved(revision).ok());
    ASSERT_GT(start_drag(), 0);
    ASSERT_NE(ImGui::GetDragDropPayload(), nullptr);
    EXPECT_FALSE(editor.SketchHistoryAvailable(false, &plane.target));
    // Same destination, changed source while dragging. No terrain fallback,
    // publication or loss of history. Restoring it must require a fresh drag.
    plane.target.source_sha256[0] = 'b';
    EXPECT_EQ(frame(site, true), 0);
    EXPECT_TRUE(Peer::Planning(editor));
    plane.target.source_sha256[0] = 'a';
    frame(site, true);
    frame(site, true);
    frame(site, false);
    EXPECT_FALSE(Peer::PlacementOpen(editor));
    ASSERT_TRUE(saved.CheckSaved(revision).ok());
    check_terrain();
    // A rejected drag can survive mouse release until the next EndFrame.
    // Check the toolbar in the frame that actually sees the payload.
    const bool pending_drag = ImGui::GetDragDropPayload() != nullptr;
    EXPECT_EQ(editor.SketchHistoryAvailable(false, &plane.target),
              !pending_drag);
    ASSERT_GT(frame(button, false), 0);
    ASSERT_FALSE(ink.empty());
    const auto restored_ink = ink;
    int undo_controls = 0;
    for (const auto& [_, widget] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (widget.window_name == "Plan tools" && widget.label == "Undo sketch" &&
          widget.visible && widget.bounds.valid) {
        ++undo_controls;
        EXPECT_EQ(widget.enabled, !pending_drag);
      }
    }
    ASSERT_EQ(undo_controls, 1);
    ASSERT_TRUE(saved.CheckSaved(revision).ok());
    ASSERT_EQ(ImGui::GetDragDropPayload(), nullptr);
    ASSERT_TRUE(editor.SketchHistoryAvailable(false, &plane.target));
    EXPECT_GT(frame(button, false), 0);
    EXPECT_GT(Peer::PlanControl("Undo sketch").x, 0);
    EXPECT_EQ(ink, restored_ink);
    EXPECT_TRUE(saved.CheckSaved(revision).ok());
    check_terrain();
    ASSERT_GT(start_drag(), 0);
    ordinary = true;
    frame(site, true);
    frame(site, false);
    EXPECT_FALSE(Peer::Planning(editor));
    EXPECT_FALSE(Peer::PlacementOpen(editor));
    EXPECT_TRUE(saved.CheckSaved(revision).ok());
    if (!paired) {
      // Return to the same saved surface after a cancelled cross-map drag.
      ordinary = false;
      click("Plan Art");
      ASSERT_TRUE(editor.SketchHistoryAvailable(false, &plane.target));
      click("Undo sketch");
      ASSERT_TRUE(reload());
      ASSERT_TRUE(saved.placements().empty());
      ordinary = true;
      frame(button, false);
      EXPECT_FALSE(editor.SketchHistoryAvailable(true));
      ordinary = false;
      click("Plan Art");
      ASSERT_TRUE(editor.SketchHistoryAvailable(true, &plane.target));
      click("Redo sketch");
      ASSERT_TRUE(reload());
      ASSERT_EQ(saved.placements().size(), 1u);
      EXPECT_EQ(saved.placements().front(), row);
      EXPECT_EQ(plane.tiles, tiles);
      EXPECT_EQ(model.GetMapTiles(0), grid);
      ordinary = true;
      frame(button, false);
      if (page == 0xc0) {
        // M1. Give $00 its own undoable stroke at the same local cell
        // as $C0. Switching back must restore the Minish history.
        light_control = true;
        frame(button, false);
        if (!Peer::Planning(editor))
          click("Plan Art");
        ASSERT_TRUE(Peer::Planning(editor));
        ASSERT_GT(start_drag(), 0);
        frame(site, false);
        frame(button, false);
        plan_art::Store light;
        ASSERT_TRUE(light.Load(root, core::ProposalQueueDirectory(project)).ok());
        ASSERT_NE(light.path(), saved.path());
        ASSERT_EQ(light.placements().size(), 1u);
        const auto& stamp = light.placements().front();
        ASSERT_FALSE(stamp.surface.has_value());
        EXPECT_EQ(stamp.map_id, 0);
        EXPECT_EQ(stamp.x, row.x);
        EXPECT_EQ(stamp.y, row.y);
        EXPECT_EQ(stamp.asset_id, row.asset_id);
        EXPECT_EQ(stamp.asset_sha256, row.asset_sha256);
        EXPECT_EQ(stamp.src_x, row.src_x);
        EXPECT_EQ(stamp.src_y, row.src_y);
        EXPECT_EQ(stamp.before, std::vector<int>{0});
        ASSERT_TRUE(saved.CheckSaved(saved.revision()).ok());
        ASSERT_TRUE(editor.SketchHistoryAvailable(false));
        ordinary = false;
        click("Plan Art");
        ASSERT_TRUE(editor.SketchHistoryAvailable(false, &plane.target));
        click("Undo sketch");
        ASSERT_TRUE(reload());
        ASSERT_TRUE(saved.placements().empty());
        ASSERT_TRUE(light.CheckSaved(light.revision()).ok());
        check_terrain();
        click("Redo sketch");
        ASSERT_TRUE(reload());
        ASSERT_EQ(saved.placements().size(), 1u);
        EXPECT_EQ(saved.placements().front(), row);
        ASSERT_TRUE(light.CheckSaved(light.revision()).ok());
        check_terrain();
        ordinary = true;
        frame(button, false);
        // Returning from Minish must restore the playable history, too.
        if (!Peer::Planning(editor))
          click("Plan Art");
        ASSERT_TRUE(Peer::Planning(editor));
        ASSERT_TRUE(editor.SketchHistoryAvailable(false));
        ASSERT_FALSE(editor.SketchHistoryAvailable(true));
        const auto playable_stamp = stamp;
        click("Undo sketch");
        plan_art::Store after_undo;
        ASSERT_TRUE(after_undo.Load(root, core::ProposalQueueDirectory(project)).ok());
        ASSERT_TRUE(after_undo.placements().empty());
        ASSERT_TRUE(saved.CheckSaved(saved.revision()).ok());
        ASSERT_TRUE(editor.SketchHistoryAvailable(true));
        check_terrain();
        click("Redo sketch");
        plan_art::Store after_redo;
        ASSERT_TRUE(after_redo.Load(root, core::ProposalQueueDirectory(project)).ok());
        ASSERT_EQ(after_redo.placements().size(), 1u);
        EXPECT_EQ(after_redo.placements().front(), playable_stamp);
        EXPECT_TRUE(editor.SketchHistoryAvailable(false));
        EXPECT_FALSE(editor.SketchHistoryAvailable(true));
        ASSERT_TRUE(saved.CheckSaved(saved.revision()).ok());
        check_terrain();
        light_control = false;

        // A save by another editor can preserve both revision and
        // decoded placements. The previous session must not undo it.
        std::ofstream replacement(saved.path(), std::ios::binary | std::ios::app);
        replacement << ' ';
        replacement.close();
        ASSERT_TRUE(replacement.good());
        EXPECT_FALSE(saved.CheckSaved(saved.revision()).ok());
        ordinary = false;
        click("Plan Art");
        ASSERT_TRUE(Peer::Planning(editor));
        EXPECT_FALSE(editor.SketchHistoryAvailable(false, &plane.target));
        EXPECT_FALSE(editor.StepSketchHistory(false, &plane.target).ok());
        ASSERT_TRUE(reload());
        ASSERT_EQ(saved.placements().size(), 1u);
        EXPECT_EQ(saved.placements().front(), row);
        ordinary = true;
        frame(button, false);
      }
      // Reopen on a changed binding after the original holder was dropped.
      revision = saved.revision();
      const auto archive = saved.OriginalPath();
      const auto before = saved.SavedDigest(revision);
      ASSERT_TRUE(before.ok());
      ordinary = false;
      plane.target.source_sha256[0] = 'c';
      plane.palette = 7;
      click("Plan Art");
      EXPECT_TRUE(ink.empty());
      EXPECT_FALSE(editor.SketchHistoryAvailable(false, &plane.target));
      click("Preview saved drawing");
      ASSERT_FALSE(ink.empty());
      EXPECT_TRUE(saved.CheckSaved(revision).ok());
      EXPECT_FALSE(fs::exists(archive));
      click("Save on this source");
      ASSERT_TRUE(reload());
      EXPECT_EQ(saved.revision(), revision + 1);
      ASSERT_EQ(saved.placements().size(), 1u);
      EXPECT_EQ(saved.placements().front().id, row.id);
      EXPECT_EQ(saved.placements().front().palette, 7);
      const auto original = core::ComputeSourceArtifactFileSha256(archive);
      ASSERT_TRUE(original.ok());
      EXPECT_EQ(*original, *before);
      frame(button, false);
      EXPECT_FALSE(ink.empty());
      click("Plan Art");
    }
    check_terrain();
  }
}

// Optional private check. The catalog is read only. All proposal data lives
// under the unique test directory, separate from the source and ROM.
TEST(OverworldEditorStateTest, PlanArtPhysicalPageRetainsGardenPaletteAndMap) {
  std::string clipboard;
  float recovery_y = 0;
  float pane_width = 960;
  float canvas_top = 0;
  const char* source = std::getenv("YAZE_TEST_PLAN_ART_CATALOG");
  if (!source || !*source)
    GTEST_SKIP() << "No private gate catalog";
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze-garden-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directory(root));
  struct Cleanup {
    fs::path root;
    ImGuiContext* context;
    ~Cleanup() {
      ImGui::DestroyContext(context);
      std::error_code ec;
      fs::remove_all(root, ec);
    }
  } cleanup{root, ImGui::CreateContext()};
  ImGui::SetCurrentContext(cleanup.context);
  // Route both clipboard operations to this private context only.
  auto& platform = ImGui::GetPlatformIO();
  platform.Platform_ClipboardUserData = &clipboard;
  platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* value) {
    *static_cast<std::string*>(
        ImGui::GetPlatformIO().Platform_ClipboardUserData) = value ? value : "";
  };
  platform.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* {
    return static_cast<std::string*>(
               ImGui::GetPlatformIO().Platform_ClipboardUserData)
        ->c_str();
  };
  auto& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1024, 768);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  // The three simulated pane passes share one ImDrawList. Four garden
  // stamps alone can exceed 65,535 vertices in that list.
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
  io.ConfigInputTrickleEventQueue = false;
  project::YazeProject project;
  project.filepath = (root / "project.yaze").string();
  project.art_catalog_file = source;
  // A separate invocation may reopen the exact post-Redo bytes in a
  // different project-local proposal folder. Never modify the input.
  const char* final_input = std::getenv("YAZE_TEST_REOPEN_DRAWING");
  const char* final_output = std::getenv("YAZE_TEST_RETAIN_DRAWING");
  const char* extra = std::getenv("YAZE_TEST_RECONNECT_DIR");
  ASSERT_FALSE(extra && !(final_input || final_output));
  const fs::path shelf_dir = extra ? fs::path(extra) : root;
  if (extra) {
    ASSERT_TRUE(shelf_dir.is_absolute());
    ASSERT_EQ(shelf_dir.parent_path(),
              fs::path(final_input ? final_input : final_output).parent_path());
    ASSERT_EQ(shelf_dir.filename(), "reconnect");
    if (final_output) {
      ASSERT_TRUE(fs::create_directory(shelf_dir));
    }
    ASSERT_FALSE(fs::is_symlink(shelf_dir));
  }
  const char* reopen = std::getenv("YAZE_TEST_REOPEN_GARDEN");
  const char* retain = std::getenv("YAZE_TEST_RETAIN_GARDEN");
  ASSERT_FALSE(final_input && reopen);
  if (final_input)
    reopen = final_input;
  ASSERT_FALSE(final_output && (!retain || reopen));
  ASSERT_FALSE(reopen && retain);
  if (reopen || retain)
    project.planning.proposals_dir = "review/drawings";
  if (reopen) {
    const auto folder = root / "review/drawings/plan-art";
    ASSERT_TRUE(fs::create_directories(folder));
    ASSERT_TRUE(fs::copy_file(reopen, folder / "placements.json"));
  }
  // Preserve the no-ROM suite pass alongside the retained file passes.
  PlanArtRomControl control;
  const bool with_rom = retain || reopen;
  if (with_rom) {
    ASSERT_NO_FATAL_FAILURE(control.Load());
  }
  OverworldEditor editor(with_rom ? &control.rom : nullptr);
  editor.SetProjectContextProvider([&] { return &project; });
  using Peer = OverworldEditorStateTestPeer;
  auto& model = Peer::World(editor);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(model, 128);
  Peer::InitEditorPaintingForTest(editor);
  auto& grid = model.GetMapTiles(0);
  grid[34][3] = 0x123;
  // Distinct corners prove page-local coordinates and row-major capture.
  grid[42][20] = 0x245;
  grid[49][21] = 0x246;
  grid[50][20] = 0x347;
  grid[57][21] = 0x348;
  const auto original = grid;
  const auto initial_dark = model.GetMapTiles(1);
  const auto initial_special = model.GetMapTiles(2);

  std::string paint_vertices;
  ImGuiID remove_id = 0;
  ImGuiID brush_id = 0, move_id = 0, details_id = 0;
  bool ready_outline = false, refused_outline = false;
  ImGuiID undo_sketch_id = 0, redo_sketch_id = 0;
  ImVec2 canvas_origin;
  bool capture_layers = false;
  bool measured_viewport = false;
  std::string* tool_log = nullptr;
  ImGuiID layer_picker_id = 0;
  float plan_scroll_x = 1024.f;
  float plan_scale = 2.f;
  bool active_pane_first = false;
  int active_world = 0;
  bool canvas_hovered = false;
  std::vector<std::tuple<float, float, ImU32>> viewport_art;
  const auto frame = [&](bool down, float x = 22, float y = 18,
                         bool hover = false) {
    io.AddMousePosEvent(x, y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({pane_width, 720});
    ImGui::Begin("Plan tools", nullptr, ImGuiWindowFlags_NoDecoration);
    if (tool_log)
      ImGui::LogToBuffer();
    Peer::PlanTools(editor);
    if (tool_log) {
      *tool_log = ImGui::GetCurrentContext()->LogBuffer.c_str();
      ImGui::LogFinish();
    }
    remove_id = ImGui::GetID("Remove");
    brush_id = ImGui::GetID("Brush");
    move_id = ImGui::GetID("Move");
    details_id = ImGui::GetID("Details");
    layer_picker_id = ImGui::GetID("##planned");
    undo_sketch_id = ImGui::GetID("Undo sketch");
    redo_sketch_id = ImGui::GetID("Redo sketch");
    canvas_origin = ImGui::GetCursorScreenPos();
    canvas_top = canvas_origin.y;
    const auto* host = ImGui::GetCurrentWindow();
    EXPECT_LE(host->DC.CursorMaxPos.x, host->WorkRect.Max.x + 1.f);
    recovery_y = ImGui::GetItemRectMin().y + ImGui::GetFrameHeight() / 2;
    if (measured_viewport) {
      // Match the overworld's oversized item clipped by its scrolled child.
      // The toolbar determines the child origin, not the physical map origin.
      ImGui::SetNextWindowContentSize({8192, 8192});
      ImGui::SetNextWindowScroll({plan_scroll_x, 256});
      ImGui::BeginChild("Plan pane", {0, 0}, ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoScrollbar);
      ImGui::InvisibleButton(
          "Plan viewport", {8192, 8192},
          ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
      gui::CanvasRuntime canvas;
      canvas.draw_list = ImGui::GetWindowDrawList();
      canvas.canvas_p0 = ImGui::GetItemRectMin();
      canvas.scale = plan_scale;
      canvas.canvas_sz = {4096, 4096};
      EXPECT_EQ(canvas.canvas_p0.x, canvas_origin.x - plan_scroll_x);
      EXPECT_EQ(canvas.canvas_p0.y, canvas_origin.y - 256);
      canvas_hovered = canvas.hovered = ImGui::IsItemHovered();
      const auto& vertices = canvas.draw_list->VtxBuffer;
      const int first = vertices.Size;
      const int drawn = Peer::DrawPlan(editor, canvas);
      viewport_art.clear();
      for (int i = first; i < vertices.Size; ++i) {
        const auto& v = vertices[i];
        if (((v.col >> IM_COL32_A_SHIFT) & 255) == 192)
          viewport_art.emplace_back(v.pos.x, v.pos.y, v.col);
      }
      ImGui::EndChild();
      ImGui::End();
      ImGui::Render();
      return drawn;
    }
    // Exercise both split render orders. The other visible canvas has no
    // mouse focus and must leave the active stroke alone.
    if (!active_pane_first) {
      ImGui::PushID("other pane");
      Peer::PlanPixels(editor, false);
      ImGui::PopID();
    }
    const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
    const int first_vertex = vertices.Size;
    // Keep physical page 1 in view when the simulated pane is narrow.
    const auto drawn = Peer::PlanPixels(
        editor, hover, 1.f, ImVec2(pane_width < 600.f ? -512.f : 0.f, 0),
        active_world);
    paint_vertices.clear();
    ready_outline = refused_outline = false;
    for (int i = first_vertex; i < vertices.Size; ++i) {
      ready_outline |= vertices[i].col == IM_COL32(128, 255, 203, 255);
      refused_outline |= vertices[i].col == IM_COL32(255, 80, 80, 255);
    }
    if (reopen || retain || capture_layers) {
      for (int i = first_vertex; i < vertices.Size; ++i) {
        const auto& v = vertices[i];
        // The selected outline is session state. Compare the ordered
        // indexed artwork alone, including screen positions and colors.
        if (((v.col >> IM_COL32_A_SHIFT) & 255) != 192)
          continue;
        paint_vertices.append(reinterpret_cast<const char*>(&v.pos.x),
                              sizeof(float));
        paint_vertices.append(reinterpret_cast<const char*>(&v.pos.y),
                              sizeof(float));
        paint_vertices.append(reinterpret_cast<const char*>(&v.col),
                              sizeof(v.col));
      }
    }
    ImGui::PushID("other pane");
    Peer::PlanPixels(editor, false);
    ImGui::PopID();
    ImGui::End();
    ImGui::Render();
    return drawn;
  };
  frame(false);
  frame(false);
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  // This later checkpoint includes the reviewed seed, real catalog payload,
  // five small stamps on page 1 and the separate zoomed stamp on page $24.
  auto check_drawing = [&](const plan_art::Store& plan) {
    ASSERT_EQ(plan.revision(), 13u);
    const auto& rows = plan.placements();
    ASSERT_EQ(rows.size(), 12u);
    EXPECT_EQ(rows[4].state, "blocked");
    EXPECT_EQ(rows[4].reason, "Check the source palette");
    for (int i = 6; i < 12; ++i) {
      const auto& row = rows[i];
      EXPECT_EQ(row.map_id, i == 11 ? 0x24 : 1);
      EXPECT_EQ(row.x, i == 11 ? 17 : i - 3);
      EXPECT_EQ(row.y, i == 11 ? 7 : 14);
      EXPECT_EQ(
          row.asset_sha256,
          "47ae1123f3c18e625247428101fefe87966570e5100c85493d1e938af906fcfc");
    }
    for (int zoom : {1, 2}) {
      ImGui::NewFrame();
      ImGui::SetNextWindowPos({0, 0});
      ImGui::SetNextWindowSize({960, 720});
      ImGui::Begin("Drawing readback", nullptr, ImGuiWindowFlags_NoDecoration);
      const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
      const int start = vertices.Size;
      const float pan = zoom == 2 ? -4096.f : 0.f;
      Peer::PlanPixels(editor, false, static_cast<float>(zoom), {pan, pan});
      std::string pixels;
      for (int i = start; i < vertices.Size; ++i) {
        const auto& v = vertices[i];
        if (((v.col >> IM_COL32_A_SHIFT) & 255) != 192)
          continue;
        pixels.append(reinterpret_cast<const char*>(&v.pos.x), sizeof(float));
        pixels.append(reinterpret_cast<const char*>(&v.pos.y), sizeof(float));
        pixels.append(reinterpret_cast<const char*>(&v.col), sizeof(v.col));
      }
      ImGui::End();
      ImGui::Render();
      EXPECT_EQ(pixels.size(), (zoom == 1 ? 44564u : 508u) * 12u);
      const auto sha = core::ComputeSourceArtifactSha256(pixels);
      EXPECT_EQ(sha, zoom == 1 ? "b74f6d0dabd1fa415da64fdd9a23cab2faf6e0fbbfdea"
                                 "e18e5e9dc132ee2a882"
                               : "6ec357a3d8242c5f5e6076a0683e9409c209b7bf126c8"
                                 "b93ae3cfc923a96fbf9");
      RecordProperty(zoom == 1 ? "drawing_1x" : "drawing_2x", sha);
    }
    const auto bytes = plan_art::detail::Read(plan.path());
    ASSERT_TRUE(bytes.ok() && bytes->has_value());
    RecordProperty("drawing_sha256",
                   core::ComputeSourceArtifactSha256(**bytes));
    EXPECT_TRUE(plan.CheckSaved(13).ok());
  };
  // This optional second document is independent of the revision 13 export.
  const auto check_reconnect = [&](const plan_art::Store& plan,
                                   const std::string& disconnected) {
    ASSERT_EQ(plan.revision(), 28u);
    ASSERT_EQ(plan.placements().size(), 29u);
    for (size_t i : {27u, 28u}) {
      EXPECT_EQ(plan.placements()[i].catalog_path,
                (shelf_dir / "drag.catalog.json").string());
    }
    const auto bytes = plan_art::detail::Read(plan.path());
    ASSERT_TRUE(bytes.ok() && bytes->has_value());
    EXPECT_EQ(disconnected.size(), 51940u * 12);
    EXPECT_EQ(paint_vertices.size(), 52024u * 12);
    const auto before = core::ComputeSourceArtifactSha256(disconnected);
    const auto after = core::ComputeSourceArtifactSha256(paint_vertices);
    EXPECT_EQ(
        before,
        "6cc57ab2850b24bd1339e272e529c94fc6def69c9abf48efa3ec84c38303f4c5");
    EXPECT_EQ(
        after,
        "594c77583dc94858d2a8ea9e388fc174548e71d5fc9da1cbb1037385d5880c80");
    EXPECT_TRUE(plan.CheckSaved(28).ok());
    RecordProperty("reconnect_plan",
                   core::ComputeSourceArtifactSha256(**bytes));
    RecordProperty("reconnect_before", before);
    RecordProperty("reconnect_after", after);
  };
  if (reopen) {
    plan_art::Store cold;
    ASSERT_TRUE(cold.Load(root, core::ProposalQueueDirectory(project)).ok());
    ASSERT_EQ(cold.path(),
              fs::canonical(root) / "review/drawings/plan-art/placements.json");
    ASSERT_EQ(cold.revision(), final_input ? 13u : 7u);
    ASSERT_EQ(cold.placements().size(), final_input ? 12u : 4u);
    const auto input = plan_art::detail::Read(reopen);
    const auto disk = plan_art::detail::Read(cold.path());
    ASSERT_TRUE(input.ok() && disk.ok() && input->has_value());
    ASSERT_EQ(*input, *disk);
    if (final_input)
      check_drawing(cold);
    ASSERT_FALSE(paint_vertices.empty());
    RecordProperty("cold_plan_sha256",
                   core::ComputeSourceArtifactSha256(**input));
    RecordProperty("paint_vertices_sha256",
                   core::ComputeSourceArtifactSha256(paint_vertices));
    if (extra) {
      const auto retained = shelf_dir / "placements.json";
      const auto folder = root / "review/reconnected/plan-art";
      ASSERT_TRUE(fs::create_directories(folder));
      ASSERT_TRUE(fs::copy_file(retained, folder / "placements.json"));
      project.planning.proposals_dir = "review/reconnected";
      frame(false);
      // Let the new plan host acquire hover before pressing its checkbox.
      frame(false);
      ASSERT_FALSE(Peer::Planning(editor));
      frame(true);
      frame(false);
      ASSERT_TRUE(Peer::Planning(editor));
      frame(false);
      const auto missing_art = paint_vertices;
      plan_art::Store second;
      ASSERT_TRUE(
          second.Load(root, core::ProposalQueueDirectory(project)).ok());
      ASSERT_TRUE(second.CheckSaved(28).ok());
      CatalogTileBrowserState browser;
      ASSERT_TRUE(LoadCatalogTileBrowser(
                      browser, (shelf_dir / "drag.catalog.json").string())
                      .ok());
      frame(false);
      ASSERT_NO_FATAL_FAILURE(check_reconnect(second, missing_art));
      EXPECT_FALSE(Peer::PlacementOpen(editor));
      EXPECT_TRUE(cold.CheckSaved(13).ok());
      EXPECT_TRUE(clipboard.empty());
    }
    EXPECT_EQ(grid, original);
    EXPECT_FALSE(editor.HasPendingProjectDraftChanges());
    EXPECT_FALSE(
        fs::exists(root / ".workspace/proposals/plan-art/placements.json"));
    EXPECT_EQ(model.GetMapTiles(1), initial_dark);
    EXPECT_EQ(model.GetMapTiles(2), initial_special);
    control.Check(editor);
    return;
  }
  gui::CatalogArtDragPayload payload{};
  ASSERT_LT(std::strlen(source), sizeof(payload.catalog_path));
  std::snprintf(payload.catalog_path, sizeof(payload.catalog_path), "%s",
                source);
  std::snprintf(payload.source_id, sizeof(payload.source_id), "%s",
                "mc.extra.sprites-seph-mc-style-minish-garden.p00_1");
  payload.width = 128;
  payload.height = 32;
  payload.bpp = 4;
  OverworldContextTarget target;
  target.map_id = 1;
  target.parent_map_id = 0;
  target.world_position = {544, 48};
  // Measure the actual space left by the tools before there is a selection.
  // The gesture fixture below uses world coordinates independent of this gap.
  const auto origins = [&]() {
    const auto scale = ImGui::GetStyle().FontScaleMain;
    const float previous_width = pane_width;
    ImGui::GetStyle().FontScaleMain = 1.15f;
    std::vector<std::pair<float, float>> positions;
    for (float width : {192.f, 224.f, 320.f, 480.f, 960.f}) {
      pane_width = width;
      frame(false);
      positions.emplace_back(canvas_origin.x, canvas_origin.y);
    }
    ImGui::GetStyle().FontScaleMain = scale;
    pane_width = previous_width;
    return positions;
  };
  const auto empty_origins = origins();
  const auto placed = Peer::Sketch(editor, payload, target, false);
  ASSERT_TRUE(placed.ok()) << placed;
  EXPECT_EQ(origins(), empty_origins) << "first placement";
  ASSERT_GT(frame(false), 12);
  plan_art::Store readback;
  ASSERT_TRUE(readback.Load(root, core::ProposalQueueDirectory(project)).ok());
  ASSERT_EQ(readback.placements().size(), 1u);
  const auto first = readback.placements().front();
  EXPECT_EQ(first.map_id, 1);
  EXPECT_EQ(first.x, 2);
  EXPECT_EQ(first.y, 3);
  EXPECT_EQ(first.width, 8);
  EXPECT_EQ(first.height, 2);
  EXPECT_EQ(first.bpp, 4);
  ASSERT_EQ(first.before.size(), 16u);
  EXPECT_EQ(first.before.front(), 0x123);
  for (int col : {4, 7}) {
    target.world_position.x = 512 + col * 16;
    ASSERT_TRUE(Peer::Sketch(editor, payload, target, true).ok());
    ASSERT_TRUE(
        readback.Load(root, core::ProposalQueueDirectory(project)).ok());
    ASSERT_EQ(readback.placements().size(), 1u);
    EXPECT_EQ(readback.placements().front().id, first.id);
    EXPECT_EQ(readback.placements().front().x, col);
  }
  target.world_position.x = 512 + 31 * 16;
  EXPECT_FALSE(Peer::Sketch(editor, payload, target, true).ok());
  // Drop the catalog crop once, then drive the real canvas mouse path.
  target.world_position = {544, 320};
  ASSERT_TRUE(Peer::Sketch(editor, payload, target, false).ok());
  const auto reload = [&]() {
    return readback.Load(root, core::ProposalQueueDirectory(project)).ok();
  };
  ASSERT_TRUE(reload());
  const auto revision = readback.revision();
  const auto baseline = readback.placements();
  capture_layers = true;
  frame(false);
  const auto seed_pixels = paint_vertices;
  ASSERT_FALSE(seed_pixels.empty());
  nlohmann::json actions;
  actions["seed_vertices"] = seed_pixels.size() / 12;
  nlohmann::json move_vertices = nlohmann::json::array();
  move_vertices.push_back(seed_pixels.size() / 12);
  ImGui::ActivateItemByID(move_id);
  frame(false);
  frame(false, 544, 320, true);
  EXPECT_TRUE(ready_outline);
  EXPECT_EQ(paint_vertices, seed_pixels) << "Move over unchanged stamp";
  move_vertices.push_back(paint_vertices.size() / 12);
  frame(true, 544, 320, true);
  frame(false, 544, 320, true);
  EXPECT_EQ(paint_vertices, seed_pixels) << "Move click on current stamp";
  move_vertices.push_back(paint_vertices.size() / 12);
  EXPECT_TRUE(readback.CheckSaved(revision).ok());
  frame(false, 672, 320, true);
  EXPECT_TRUE(ready_outline);
  EXPECT_GT(paint_vertices.size(), seed_pixels.size()) << "Move destination";
  move_vertices.push_back(paint_vertices.size() / 12);
  grid[41][21] ^= 1;
  frame(false, 544, 320, true);
  EXPECT_GT(paint_vertices.size(), seed_pixels.size()) << "Move changed cells";
  move_vertices.push_back(paint_vertices.size() / 12);
  grid[41][21] ^= 1;
  EXPECT_EQ(grid, original);
  ImGui::ActivateItemByID(brush_id);
  frame(false);
  frame(false, 544, 320, true);
  EXPECT_TRUE(ready_outline);
  EXPECT_EQ(paint_vertices, seed_pixels) << "hover over original stamp";
  // A changed last cell is a new proposal even at the same coordinates.
  grid[41][21] ^= 1;
  frame(false, 544, 320, true);
  EXPECT_GT(paint_vertices.size(), seed_pixels.size());
  grid[41][21] ^= 1;
  frame(true, 544, 320, true);
  EXPECT_EQ(paint_vertices, seed_pixels) << "press on original stamp";
  actions["press_vertices"] = paint_vertices.size() / 12;
  frame(true, 800, 320, true);
  const auto held_pixels = paint_vertices;
  EXPECT_GT(held_pixels.size(), seed_pixels.size());
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), revision);
  frame(false, 800, 320, true);
  EXPECT_EQ(paint_vertices, held_pixels) << "release at new endpoint";
  actions["held"] = core::ComputeSourceArtifactSha256(held_pixels);
  actions["released"] = core::ComputeSourceArtifactSha256(paint_vertices);
  frame(false);
  EXPECT_EQ(paint_vertices, held_pixels) << "saved stroke without pointer";
  capture_layers = false;
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), revision + 1);
  auto painted = readback.placements();
  ASSERT_EQ(painted.size(), baseline.size() + 2);
  EXPECT_EQ(painted[baseline.size()].x, 10);
  EXPECT_EQ(painted.back().x, 18);
  EXPECT_EQ(painted.back().map_id, 1);
  EXPECT_EQ(painted.back().asset_sha256, first.asset_sha256);
  for (int i = 0; i < 2; ++i) {
    const auto& stamp = painted[baseline.size() + i];
    ASSERT_EQ(stamp.before.size(), 16u);
    EXPECT_EQ(stamp.before.front(), i ? 0x347 : 0x245);
    EXPECT_EQ(stamp.before.back(), i ? 0x348 : 0x246);
    EXPECT_EQ(stamp.mask, first.mask);
    EXPECT_EQ(stamp.state, "pending");
    EXPECT_FALSE(stamp.id.empty());
    EXPECT_NE(stamp.id, baseline.back().id);
  }
  EXPECT_NE(painted.back().id, painted[baseline.size()].id);
  // A crossing invalidates the whole stroke, even if the pointer comes
  // back onto the initial physical page before release.
  frame(true, 544, 400, true);
  frame(true, 800, 400, true);
  frame(true, 496, 400, true);
  frame(false, 544, 400, true);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), revision + 1);
  EXPECT_EQ(readback.placements(), painted);

  // Release with a partial footprint outside the right edge of page 1.
  frame(true, 784, 448, true);
  frame(false, 912, 448, true);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), revision + 1);
  EXPECT_EQ(readback.placements(), painted);
  frame(true, 544, 400, true);
  io.AddKeyEvent(ImGuiKey_Escape, true);
  frame(true, 800, 400, true);
  io.AddKeyEvent(ImGuiKey_Escape, false);
  frame(false, 800, 400, true);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), revision + 1);
  const auto& style = ImGui::GetStyle();
  const auto history_click = [&](const char* label) {
    frame(false);
    const auto point = Peer::PlanControl(label);
    frame(true, point.x, point.y);
    frame(false, point.x, point.y);
  };
  history_click("Undo sketch");
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.placements(), baseline);
  history_click("Redo sketch");
  ASSERT_TRUE(reload());
  // Private local XML only. Capture the persisted bytes before the conflict
  // control changes the plan and the temporary project is removed.
  const char* record = std::getenv("YAZE_TEST_LOCAL_PLAN_RECEIPT");
  if (record && std::strcmp(record, "1") == 0) {
    const auto saved = plan_art::detail::Read(readback.path());
    ASSERT_TRUE(saved.ok()) << saved.status();
    ASSERT_TRUE(saved->has_value());
    RecordProperty("plan_art_saved", **saved);
    RecordProperty("plan_art_sha256",
                   core::ComputeSourceArtifactSha256(**saved));
  }
  EXPECT_EQ(readback.placements(), painted);

  if (retain) {
    ASSERT_EQ(readback.path(),
              fs::canonical(root) / "review/drawings/plan-art/placements.json");
    ASSERT_FALSE(paint_vertices.empty());
    RecordProperty("paint_vertices_sha256",
                   core::ComputeSourceArtifactSha256(paint_vertices));
    ASSERT_TRUE(fs::copy_file(readback.path(), retain));
  }

  // Another reviewer blocks the brush source while the next drag is down.
  // A stale release must publish neither a partial batch nor a new revision.
  target.world_position = {544, 400};
  ASSERT_TRUE(Peer::Sketch(editor, payload, target, false).ok());
  ASSERT_TRUE(reload());
  const auto seed_revision = readback.revision();
  frame(true, 544, 400, true);
  frame(true, 800, 400, true);
  // A brush pick cannot steal a live drawing gesture.
  std::string stroke_error;
  EXPECT_FALSE(editor.SetVerifiedFormationBrush(TileBrush{1, 1, {3}}, 0, 0,
                                                 &stroke_error));
  EXPECT_TRUE(editor.PlanningArt());
  auto reviewed = readback.placements().back();
  reviewed.state = "blocked";
  reviewed.reason = "Check the source palette";
  ASSERT_TRUE(readback.Update(reviewed).ok());
  ASSERT_TRUE(readback.Save(seed_revision).ok());
  const auto external = readback.placements();
  frame(false, 800, 400, true);
  ASSERT_TRUE(readback.CheckSaved(seed_revision + 1).ok());
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), seed_revision + 1);
  EXPECT_EQ(readback.placements(), external);
  EXPECT_EQ(readback.placements().back(), reviewed);
  frame(false);
  const auto blocked = Peer::Sketch(editor, payload, target, false);
  EXPECT_EQ(blocked.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(blocked.message(), "Review the unsaved edit first.");
  ASSERT_TRUE(clipboard.empty());
  EXPECT_EQ(origins(), empty_origins) << "unconfirmed save";
  // At a width just below the full recovery pair, both actions should
  // still fit on one line. Click the compact label with the real pointer.
  const float prior_scale = ImGui::GetStyle().FontScaleMain;
  ImGui::GetStyle().FontScaleMain = 1.15f;
  frame(false);
  pane_width = 2 * style.WindowPadding.x + 4 * style.FramePadding.x +
               style.ItemSpacing.x +
               ImGui::CalcTextSize("Copy unsaved edit").x +
               ImGui::CalcTextSize("Recovery...").x - 4;
  frame(false);
  const float compact_y = recovery_y;
  frame(true, style.WindowPadding.x + 5, compact_y);
  frame(false, style.WindowPadding.x + 5, compact_y);
  const auto compact_copy = clipboard;
  EXPECT_FALSE(compact_copy.empty());
  clipboard.clear();
  ImGui::GetStyle().FontScaleMain = prior_scale;
  pane_width = 960;
  frame(false);
  const float copy_x = style.WindowPadding.x + 5;
  const float recovery_x = copy_x + ImGui::CalcTextSize("Copy unsaved edit").x +
                           2 * style.FramePadding.x + style.ItemSpacing.x;
  frame(true, copy_x, recovery_y);
  frame(false, copy_x, recovery_y);
  const auto draft = nlohmann::json::parse(clipboard, nullptr, false);
  EXPECT_EQ(clipboard, compact_copy);
  actions["compact_copy"] = core::ComputeSourceArtifactSha256(compact_copy);
  ASSERT_TRUE(draft.is_object());
  EXPECT_EQ(draft.at("base_revision"), seed_revision);
  EXPECT_EQ(draft.at("source_placement_id"), reviewed.id);
  const auto& stamps = draft.at("unconfirmed_stamps");
  ASSERT_EQ(stamps.size(), 2u);
  EXPECT_NE(stamps.at(0).at("id"), stamps.at(1).at("id"));
  for (int i = 0; i < 2; ++i) {
    plan_art::Placement actual;
    ASSERT_TRUE(plan_art::detail::Decode(stamps.at(i), actual));
    auto expected = external.back();
    expected.id = actual.id;
    expected.x = 10 + 8 * i;
    expected.state = "pending";
    expected.reason.clear();
    EXPECT_EQ(actual, expected);
    for (const auto& row : external)
      EXPECT_NE(actual.id, row.id);
  }
  const auto saved_copy = clipboard;
  if (retain && record && std::strcmp(record, "1") == 0) {
    const auto conflict = plan_art::detail::Read(readback.path());
    ASSERT_TRUE(conflict.ok()) << conflict.status();
    ASSERT_TRUE(conflict->has_value());
    RecordProperty("recovery_copy", saved_copy);
    RecordProperty("recovery_disk", **conflict);
  }
  frame(true);
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  clipboard.clear();
  frame(true, copy_x, recovery_y);
  frame(false, copy_x, recovery_y);
  EXPECT_EQ(clipboard, saved_copy);
  // Pausing via a verified brush also preserves the recovery-only copy.
  const auto pending_copies = Peer::CopyCount(editor);
  ASSERT_GT(pending_copies, 0u);
  ASSERT_TRUE(editor.SetVerifiedFormationBrush(TileBrush{1, 1, {3}}, 0, 0,
                                                &stroke_error));
  ASSERT_FALSE(editor.PlanningArt());
  EXPECT_EQ(Peer::CopyCount(editor), pending_copies);
  history_click("Plan Art");
  ASSERT_TRUE(editor.PlanningArt());
  editor.ClearSelectionBrush();
  clipboard.clear();
  frame(true, copy_x, recovery_y);
  frame(false, copy_x, recovery_y);
  EXPECT_EQ(clipboard, saved_copy);
  EXPECT_TRUE(readback.CheckSaved(seed_revision + 1).ok());
  // Keep the same object, directory and queue. A sibling document or ROM
  // must not inherit the draft, even if the project pointer never changed.
  const auto original_path = project.filepath;
  const auto original_rom = project.rom_filename;
  for (int alternate = 0; alternate != 2; ++alternate) {
    if (alternate == 0)
      project.filepath = (root / "sibling.yaze").string();
    else
      project.rom_filename = "sibling.sfc";
    frame(false);
    ASSERT_FALSE(Peer::Planning(editor));
    frame(true);
    frame(false);
    ASSERT_TRUE(Peer::Planning(editor));
    EXPECT_GT(frame(false), 12);
    project.filepath = original_path;
    project.rom_filename = original_rom;
    frame(false);
    ASSERT_FALSE(Peer::Planning(editor));
    frame(true);
    frame(false);
    ASSERT_TRUE(Peer::Planning(editor));
    ASSERT_EQ(frame(false), 0);
    clipboard.clear();
    frame(true, copy_x, recovery_y);
    frame(false, copy_x, recovery_y);
    EXPECT_EQ(clipboard, saved_copy);
    // Returning with a recoverable draft keeps drawing locked even if
    // the saved file loaded successfully. Don't invite a new crop yet.
    std::string recovery_text;
    tool_log = &recovery_text;
    frame(true, recovery_x, recovery_y);
    frame(false, recovery_x, recovery_y);
    frame(false);
    tool_log = nullptr;
    EXPECT_NE(recovery_text.find("Drawing paused"), std::string::npos);
    EXPECT_NE(recovery_text.find("Local copy kept"), std::string::npos);
    EXPECT_EQ(recovery_text.find("Drag a crop"), std::string::npos);
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame(false);
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame(false);
    EXPECT_EQ(clipboard, saved_copy);
    EXPECT_FALSE(Peer::CopiesEmpty(editor));
    ASSERT_TRUE(readback.CheckSaved(seed_revision + 1).ok());
  }
  // Return to the draft with no Store history and no file. Discard and
  // reload must not discard the only copy in favor of an empty drawing.
  project.rom_filename = "sibling.sfc";
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  const auto absent = root / "draft-base-away.json";
  ASSERT_FALSE(fs::exists(absent));
  fs::rename(readback.path(), absent);
  project.rom_filename = original_rom;
  frame(false);
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  clipboard.clear();
  frame(true, copy_x, recovery_y);
  frame(false, copy_x, recovery_y);
  EXPECT_EQ(clipboard, saved_copy);
  frame(true, recovery_x, recovery_y);
  frame(false, recovery_x, recovery_y);
  frame(false);
  const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
  ASSERT_FALSE(popups.empty());
  ASSERT_NE(popups.back().Window, nullptr);
  EXPECT_EQ(clipboard, saved_copy);
  ImGui::ActivateItemByID(
      popups.back().Window->GetID("Discard copy and reload plan"));
  std::string missing_text;
  tool_log = &missing_text;
  frame(false);
  tool_log = nullptr;
  EXPECT_NE(missing_text.find("Saved plan missing"), std::string::npos);
  EXPECT_EQ(missing_text.find("Drag a crop"), std::string::npos);
  EXPECT_FALSE(Peer::CopiesEmpty(editor));
  EXPECT_FALSE(fs::exists(readback.path()));
  EXPECT_EQ(clipboard, saved_copy);
  EXPECT_EQ(grid, original);
  fs::rename(absent, readback.path());
  frame(false);
  ASSERT_FALSE(popups.empty());
  ASSERT_NE(popups.back().Window, nullptr);
  ImGui::ActivateItemByID(
      popups.back().Window->GetID("Discard copy and reload plan"));
  frame(false);
  EXPECT_TRUE(Peer::Planning(editor));
  EXPECT_TRUE(Peer::CopiesEmpty(editor));
  EXPECT_EQ(clipboard, saved_copy);
  EXPECT_TRUE(readback.CheckSaved(seed_revision + 1).ok());
  frame(true, 544, 400, true);
  frame(false, 544, 400, true);
  target.world_position = {544, 448};
  const auto protected_move = Peer::Sketch(editor, payload, target, true);
  EXPECT_EQ(protected_move.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(protected_move.message(),
            "Keep this review. Use Brush to sketch a new placement.");
  EXPECT_EQ(origins(), empty_origins) << "blocked selection and review reason";
  ASSERT_TRUE(readback.CheckSaved(seed_revision + 1).ok());
  ASSERT_TRUE(Peer::Sketch(editor, payload, target, false).ok());
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.placements().size(), external.size() + 1);
  EXPECT_EQ(readback.revision(), seed_revision + 2);
  for (size_t i = 0; i < external.size(); ++i)
    EXPECT_EQ(readback.placements()[i], external[i]);

  // Exercise the same catalog drag source used by Drag Crop. Canvas item
  // hover is deliberately false and the last item is outside the target.
  const auto before_drop = readback.placements();
  const auto before_revision = readback.revision();
  int plan_vertices = 0;
  const char* drag_catalog = source;
  constexpr char second_source[] =
      "mc.gh.github-minish-pack-data-tilesets-out.p00_2";
  bool switch_source = false;
  const CatalogTileBrowserState* drag_browser = nullptr;
  int first_preview_vertices = 0;
  bool delivered = false;
  bool clip_to_clear_column = false;
  auto drag_frame = [&](float x, float y, bool down, float scale = 1.f,
                        ImVec2 origin = {0, 0}) {
    io.AddMousePosEvent(x, y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({960, 720});
    ImGui::Begin("Plan tools", nullptr, ImGuiWindowFlags_NoDecoration);
    ImGui::SetCursorScreenPos({16, 12});
    ImGui::Button("Drag Crop", {128, 32});
    const bool dragging = gui::BeginCatalogArtDragSource(
        drag_catalog, switch_source ? second_source : payload.source_id,
        switch_source ? 0 : 16, 0, switch_source ? 32 : 16, 16,
        switch_source ? 3 : 4, drag_browser);
    ImGui::Dummy({8, 8});
    const bool releasing = !down && ImGui::GetDragDropPayload() != nullptr;
    const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
    const int start = vertices.Size;
    if (clip_to_clear_column)
      ImGui::PushClipRect({0, 0}, {561, 720}, true);
    plan_vertices =
        Peer::PlanPixels(editor, false, scale, origin, active_world);
    if (clip_to_clear_column)
      ImGui::PopClipRect();
    first_preview_vertices = 0;
    for (int i = start; i < vertices.Size; ++i) {
      const auto& vertex = vertices[i];
      if (((vertex.col >> IM_COL32_A_SHIFT) & 255) == 192 &&
          vertex.pos.x >= 672 && vertex.pos.x <= 680 && vertex.pos.y >= 224 &&
          vertex.pos.y <= 232)
        ++first_preview_vertices;
    }
    // EndDragDropTarget clears a delivered payload before EndFrame.
    delivered = releasing && ImGui::GetDragDropPayload() == nullptr;
    ImGui::End();
    ImGui::Render();
    return dragging;
  };
  // Garden x=16 is transparent down the whole crop. The mouse at 560
  // remains inside the pane, but the first painted column begins at 561.
  for (int clipped_frames : {1, 2, 3}) {
    SCOPED_TRACE(clipped_frames);
    drag_frame(32, 24, false);
    drag_frame(32, 24, true);
    clip_to_clear_column = (clipped_frames & 1) != 0;
    ASSERT_TRUE(drag_frame(560, 224, true));
    ASSERT_TRUE(drag_frame(560, 224, true));
    clip_to_clear_column = (clipped_frames & 2) != 0;
    drag_frame(560, 224, false);
    clip_to_clear_column = false;
    ASSERT_TRUE(delivered);
    ASSERT_TRUE(readback.CheckSaved(before_revision).ok());
    EXPECT_EQ(grid, original);
    EXPECT_TRUE(Peer::CopiesEmpty(editor));
  }
  // No implicit retargeting on the delivery frame. A shift of one pixel
  // still changes the preview origin even within the same snapped cell.
  for (int change : {0, 1, 2, 3}) {
    SCOPED_TRACE(change);
    drag_frame(32, 24, false);
    drag_frame(32, 24, true);
    ASSERT_TRUE(drag_frame(560, 224, true));
    ASSERT_TRUE(drag_frame(560, 224, true));
    if (change == 0)
      drag_frame(560, 224, false, 1.f, {-16, 0});
    if (change == 1)
      drag_frame(560, 224, false, 1.f, {-1, 0});
    if (change == 2)
      drag_frame(560, 224, false, 2.f, {-560, -224});
    if (change == 3)
      drag_frame(576, 224, false);
    ASSERT_TRUE(delivered);
    ASSERT_TRUE(readback.CheckSaved(before_revision).ok());
    EXPECT_EQ(grid, original);
    EXPECT_TRUE(Peer::CopiesEmpty(editor));
  }
  drag_frame(32, 24, false);
  drag_frame(32, 24, true);
  ASSERT_TRUE(drag_frame(576, 224, true));
  ASSERT_TRUE(drag_frame(560, 224, true));
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), before_revision);
  drag_frame(567, 231, false);
  ASSERT_TRUE(delivered);
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.placements().size(), before_drop.size() + 1);
  ASSERT_EQ(readback.revision(), before_revision + 1);
  const auto dropped = readback.placements().back();
  EXPECT_EQ(dropped.src_x, 16);
  EXPECT_EQ(dropped.src_y, 0);
  EXPECT_EQ(dropped.src_w, 16);
  EXPECT_EQ(dropped.src_h, 16);
  EXPECT_EQ(dropped.map_id, 1);
  EXPECT_EQ(dropped.x, 3);
  EXPECT_EQ(dropped.y, 14);
  EXPECT_EQ(dropped.asset_sha256,
            "47ae1123f3c18e625247428101fefe87966570e5100c85493d1e938af906fcfc");
  // A missing second catalog must not silently switch the first brush to
  // selection mode. The next drag must still extend the original crop.
  const auto missing = (root / "missing.catalog.json").string();
  drag_catalog = missing.c_str();
  drag_frame(32, 24, false);
  drag_frame(32, 24, true);
  ASSERT_TRUE(drag_frame(704, 256, true));
  ASSERT_TRUE(drag_frame(704, 256, true));
  drag_frame(704, 256, false);
  ASSERT_TRUE(delivered);
  ASSERT_TRUE(readback.CheckSaved(before_revision + 1).ok());
  drag_catalog = source;
  frame(false, 560, 224, true);
  frame(true, 560, 224, true);
  // The retained drawing must include the last four cells even when the
  // only motion arrives with button-up. Keep a held sample in the suite.
  if (!retain)
    frame(true, 624, 224, true);
  ASSERT_TRUE(readback.CheckSaved(before_revision + 1).ok());
  frame(false, 624, 224, true);
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.placements().size(), before_drop.size() + 5);
  EXPECT_EQ(readback.revision(), before_revision + 2);
  for (size_t i = 0; i < 5; ++i) {
    const auto& stamp = readback.placements()[before_drop.size() + i];
    EXPECT_EQ(stamp.x, 3 + static_cast<int>(i));
    EXPECT_EQ(stamp.y, 14);
    EXPECT_EQ(stamp.map_id, 1);
    EXPECT_EQ(stamp.asset_sha256, dropped.asset_sha256);
  }
  // In the lower-right quadrant of a 2x world, the unscaled canvas
  // would end at screen (0,0). Existing stamps are all outside this pane.
  const ImVec2 scrolled(-4096, -4096);
  drag_frame(32, 24, false, 2.f, scrolled);
  EXPECT_EQ(plan_vertices, 0);
  drag_frame(32, 24, true, 2.f, scrolled);
  ASSERT_TRUE(drag_frame(560, 224, true, 2.f, scrolled));
  ASSERT_TRUE(drag_frame(560, 224, true, 2.f, scrolled));
  EXPECT_GT(plan_vertices, 0);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), before_revision + 2);
  drag_frame(560, 224, false, 2.f, scrolled);
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.revision(), before_revision + 3);
  ASSERT_EQ(readback.placements().size(), before_drop.size() + 6);
  const auto zoom_stamp = readback.placements().back();
  EXPECT_EQ(zoom_stamp.map_id, 0x24);
  EXPECT_EQ(zoom_stamp.x, 17);
  EXPECT_EQ(zoom_stamp.y, 7);
  EXPECT_EQ(zoom_stamp.asset_sha256, dropped.asset_sha256);
  if (final_output) {
    ASSERT_NO_FATAL_FAILURE(check_drawing(readback));
    ASSERT_TRUE(fs::copy_file(readback.path(), final_output));
  }
  drag_frame(560, 224, false, 2.f, scrolled);
  EXPECT_GT(plan_vertices, 0);
  drag_frame(560, 224, false);
  EXPECT_GT(plan_vertices, 0);
  EXPECT_TRUE(readback.CheckSaved(before_revision + 3).ok());
  // The private context receives only the saved drawing identity, and the
  // action must neither change the plan nor open the placement workflow.
  frame(false);
  const auto copy_brief = [&] {
    ImGui::ActivateItemByID(details_id);
    frame(false);
    frame(false);
    ASSERT_FALSE(popups.empty());
    ASSERT_NE(popups.back().Window, nullptr);
    ImGui::ActivateItemByID(popups.back().Window->GetID("Copy agent brief"));
    frame(false);
    ImGui::ClosePopupToLevel(0, true);
    frame(false);
  };
  ASSERT_NO_FATAL_FAILURE(copy_brief());
  const auto published = plan_art::detail::Read(readback.path());
  ASSERT_TRUE(published.ok() && published->has_value());
  EXPECT_NE(clipboard.find(core::ComputeSourceArtifactSha256(**published)),
            std::string::npos);
  EXPECT_NE(clipboard.find(readback.path().string()), std::string::npos);
  EXPECT_NE(clipboard.find("revision 13 (12 placements)"), std::string::npos);
  EXPECT_FALSE(Peer::PlacementOpen(editor));
  ASSERT_TRUE(readback.CheckSaved(13).ok());
  if (final_output)
    RecordProperty("copied_agent_brief", clipboard);
  // A visual comparison must not open a Place dialog or shift the map.
  const auto sketch = readback.placements();
  const auto previous_scale = ImGui::GetStyle().FontScaleMain;
  ImGui::GetStyle().FontScaleMain = 1.15f;
  for (float width : {320.f, 480.f, 960.f}) {
    pane_width = width;
    frame(false);
    // The last drop selected layer 12 on page $24. The standard combo
    // shows eight items. Opening it must scroll to the selection without
    // shifting the canvas or changing what is saved.
    ASSERT_EQ(sketch.size(), 12u);
    const auto picker_origin = canvas_origin;
    std::string selected_label;
    tool_log = &selected_label;
    frame(false);
    tool_log = nullptr;
    ASSERT_NE(selected_label.find("#12 $24 (17,7)"), std::string::npos);
    ImGui::ActivateItemByID(layer_picker_id);
    frame(false);
    frame(false);
    frame(false);
    ASSERT_FALSE(popups.empty());
    const auto* picker = popups.back().Window;
    ASSERT_NE(picker, nullptr);
    ASSERT_GT(picker->ScrollMax.y, 0.f);
    EXPECT_NEAR(picker->Scroll.y, picker->ScrollMax.y, 1.f);
    EXPECT_LE(picker->Size.x, width);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    frame(false);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    frame(false);
    EXPECT_TRUE(popups.empty());
    EXPECT_EQ(canvas_origin.x, picker_origin.x);
    EXPECT_EQ(canvas_origin.y, picker_origin.y);
    ASSERT_TRUE(readback.CheckSaved(13).ok());
    const auto compare = Peer::PlanControl("Original map");
    const auto menu = Peer::PlanControl("Plan Art");
    ASSERT_TRUE(compare.x != menu.x || compare.y != menu.y);
    for (const auto& [key, widget] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (widget.window_name == "Plan tools") {
        EXPECT_NE(widget.label, "Art Catalog");
      }
    }
    const float compare_x = compare.x;
    const float compare_y = compare.y;
    const float before_top = canvas_top;
    frame(true, compare_x, compare_y);
    EXPECT_EQ(frame(false, compare_x, compare_y), 0);
    EXPECT_EQ(before_top, canvas_top);
    EXPECT_FALSE(Peer::PlacementOpen(editor));
    const float start = width < 600.f ? 48.f : 560.f;
    frame(true, start, 352, true);
    frame(false, start + 64, 352, true);
    frame(true, compare_x, compare_y);
    EXPECT_GT(frame(false, compare_x, compare_y), 12);
    EXPECT_EQ(before_top, canvas_top);
    EXPECT_FALSE(Peer::PlacementOpen(editor));
    ASSERT_TRUE(reload());
    EXPECT_EQ(readback.revision(), before_revision + 3);
    EXPECT_EQ(readback.placements(), sketch);
  }
  // The retained cold-reopen drawing above stays unchanged. On this scratch
  // plan, cross four cells between samples. Release outside the pane first.
  measured_viewport = true;
  int row = 10;
  for (float width : {320.f, 480.f, 960.f}) {
    SCOPED_TRACE(width);
    pane_width = width;
    frame(false);  // Establish child clipping and scroll limits after resize.
    frame(false);
    const auto origin = canvas_origin;
    const float start = origin.x + 112.f;
    const float y = origin.y + 32.f * (row - 8) + 16.f;
    const auto revision_at_start = readback.revision();
    const auto count_at_start = readback.placements().size();
    const auto existing = viewport_art.size();
    frame(false, start, y);
    EXPECT_TRUE(canvas_hovered);
    // The 2x readback control above has 508 indexed vertices per crop.
    ASSERT_EQ(viewport_art.size(), existing + 508);
    const auto ghost = viewport_art;
    frame(true, start, y);
    EXPECT_TRUE(canvas_hovered);
    frame(false, width + 4.f, y);
    EXPECT_FALSE(canvas_hovered);
    EXPECT_EQ(viewport_art.size(), existing);
    ASSERT_TRUE(readback.CheckSaved(revision_at_start).ok());
    // At 2x, scrolling 128 px under the stationary mouse would paint
    // five cells. Also zoom about the page origin on release so the
    // origin stays fixed and only the scale can detect the change.
    frame(false, start, y);
    frame(true, start, y);
    plan_scroll_x = 1152.f;
    frame(true, start, y);
    EXPECT_TRUE(canvas_hovered);
    plan_scroll_x = 1024.f;
    frame(false, start, y);
    ASSERT_TRUE(readback.CheckSaved(revision_at_start).ok());
    frame(true, start, y);
    plan_scale = 1.5f;
    plan_scroll_x = 768.f;
    frame(false, start, y);
    EXPECT_TRUE(canvas_hovered);
    ASSERT_TRUE(readback.CheckSaved(revision_at_start).ok());
    plan_scale = 2.f;
    plan_scroll_x = 1024.f;
    frame(false, start, y);
    EXPECT_EQ(canvas_origin.x, origin.x);
    EXPECT_EQ(canvas_origin.y, origin.y);
    frame(true, start, y);
    frame(true, start + 128.f, y);
    const auto stroke = viewport_art;
    ASSERT_EQ(stroke.size(), existing + 5 * 508);
    for (int i = 0; i < 5; ++i) {
      for (size_t j = 0; j < 508; ++j) {
        const auto& [x, py, color] = ghost[existing + j];
        ASSERT_LE(std::abs(x - start), 16.f);
        ASSERT_LE(std::abs(py - y), 16.f);
        ASSERT_EQ(stroke[existing + i * 508 + j],
                  std::make_tuple(x + 32.f * i, py, color));
      }
    }
    ASSERT_TRUE(readback.CheckSaved(revision_at_start).ok());
    frame(false, start + 128.f, y);
    EXPECT_EQ(viewport_art, stroke) << "release must not double the endpoint";
    actions["viewport"].push_back({static_cast<int>(width),
                                   stroke.size() - existing,
                                   viewport_art.size() - existing});
    ASSERT_TRUE(reload());
    ASSERT_EQ(readback.revision(), revision_at_start + 1);
    ASSERT_EQ(readback.placements().size(), count_at_start + 5);
    for (int i = 0; i < 5; ++i) {
      const auto& cell = readback.placements()[count_at_start + i];
      EXPECT_EQ(cell.map_id, 1);
      EXPECT_EQ(cell.x, 3 + i);
      EXPECT_EQ(cell.y, row);
      EXPECT_EQ(cell.asset_sha256, dropped.asset_sha256);
    }
    frame(false, width + 4.f, y);
    EXPECT_EQ(viewport_art, stroke);
    EXPECT_EQ(canvas_origin.x, origin.x);
    EXPECT_EQ(canvas_origin.y, origin.y);
    ++row;
  }
  capture_layers = true;
  measured_viewport = false;
  // This scratch sequence follows the retained revision 13 evidence. Cover
  // garden cells (3,14) and (4,14) with a second, half-transparent source.
  frame(false);
  const auto lower = readback.placements();
  const auto lower_pixels = paint_vertices;
  const auto lower_revision = readback.revision();
  ASSERT_GT(lower.size(), 7u);
  ASSERT_EQ(lower[7].map_id, 1);
  ASSERT_EQ(lower[7].x, 4);
  ASSERT_EQ(lower[7].y, 14);
  switch_source = true;
  drag_frame(32, 24, false);
  drag_frame(32, 24, true);
  ASSERT_TRUE(drag_frame(560, 224, true));
  ASSERT_TRUE(drag_frame(560, 224, true));
  ASSERT_TRUE(readback.CheckSaved(lower_revision).ok());
  drag_frame(560, 224, false);
  ASSERT_TRUE(delivered);
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.revision(), lower_revision + 1);
  const auto layered = readback.placements();
  ASSERT_EQ(layered.size(), lower.size() + 1);
  for (size_t i = 0; i < lower.size(); ++i)
    ASSERT_EQ(layered[i], lower[i]);
  const auto& top = layered.back();
  EXPECT_EQ(top.asset_id, second_source);
  EXPECT_EQ(top.catalog_path, source);
  EXPECT_EQ(top.bpp, 3);
  EXPECT_EQ(top.map_id, 1);
  EXPECT_EQ(top.x, 3);
  EXPECT_EQ(top.y, 14);
  EXPECT_EQ(top.src_x, 0);
  EXPECT_EQ(top.src_y, 0);
  EXPECT_EQ(top.src_w, 32);
  EXPECT_EQ(top.src_h, 16);
  EXPECT_EQ(top.mask, (std::vector<int>{1, 0}));
  EXPECT_EQ(top.before, (std::vector<int>{0, 0}));
  EXPECT_EQ(top.asset_sha256,
            "677ed7140cb5da02147d2699005c2671180cf5c6b77e06445715b413e80f1a8d");
  frame(false);
  const auto layered_pixels = paint_vertices;
  {
    ASSERT_FALSE(lower_pixels.empty());
    ASSERT_EQ(layered_pixels.size(), lower_pixels.size() + 264 * 12);
    EXPECT_EQ(layered_pixels.substr(0, lower_pixels.size()), lower_pixels);
    EXPECT_EQ(
        core::ComputeSourceArtifactSha256(
            layered_pixels.substr(lower_pixels.size())),
        "694b9e89b7abd1b32f0af5c86b588ee7a2bdc6eefac01703c9b777fee864c3ce");
  }
  // A hand edit beneath the transparent half is outside the stamp.
  // Neither Brush nor Move should double the ink or consume a revision.
  ASSERT_EQ(top.mask, (std::vector<int>{1, 0}));
  grid[36][14] ^= 1;
  for (ImGuiID mode : {ImGuiID{0}, move_id}) {
    if (mode) {
      ImGui::ActivateItemByID(mode);
      frame(false);
    }
    frame(false, 560, 224, true);
    EXPECT_TRUE(ready_outline);
    EXPECT_EQ(paint_vertices, layered_pixels);
    frame(true, 560, 224, true);
    EXPECT_EQ(paint_vertices, layered_pixels);
    frame(false, 560, 224, true);
    EXPECT_EQ(paint_vertices, layered_pixels);
    EXPECT_TRUE(readback.CheckSaved(lower_revision + 1).ok());
    EXPECT_EQ(grid[36][14], 1);
  }
  ImGui::ActivateItemByID(brush_id);
  frame(false);
  grid[35][14] ^= 1;
  frame(false, 560, 224, true);
  EXPECT_GT(paint_vertices.size(), layered_pixels.size());
  grid[35][14] ^= 1;
  grid[36][14] ^= 1;
  EXPECT_EQ(grid, original);
  // The next drag must use the new two-cell pitch and the new source. The
  // shared starting point is already saved and must not be stamped twice.
  frame(true, 560, 224, true);
  frame(true, 624, 224, true);
  ASSERT_TRUE(readback.CheckSaved(lower_revision + 1).ok());
  frame(false, 624, 224, true);
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.revision(), lower_revision + 2);
  ASSERT_EQ(readback.placements().size(), layered.size() + 2);
  for (int i = 0; i < 2; ++i) {
    const auto& added = readback.placements()[layered.size() + i];
    auto expected = top;
    expected.x = 5 + 2 * i;
    EXPECT_NE(added.id, top.id);
    expected.id = added.id;
    EXPECT_EQ(added, expected);
  }
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), lower_revision + 3);
  EXPECT_EQ(readback.placements(), layered);
  EXPECT_EQ(paint_vertices, layered_pixels);
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), lower_revision + 4);
  EXPECT_EQ(readback.placements(), lower);
  EXPECT_EQ(paint_vertices, lower_pixels);
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), lower_revision + 5);
  EXPECT_EQ(readback.placements(), layered);
  EXPECT_EQ(paint_vertices, layered_pixels);
  EXPECT_FALSE(Peer::PlacementOpen(editor));
  // Redo leaves selection mode active. A click through the right half must
  // reach the earlier stamp. Removing it cannot remove the new top layer.
  frame(true, 584, 232, true);
  frame(false, 584, 232, true);
  ASSERT_TRUE(readback.CheckSaved(lower_revision + 5).ok());
  ImGui::GetStyle().FontScaleMain = previous_scale;
  const auto before_remove = readback.placements().size();
  ImGui::ActivateItemByID(remove_id);
  frame(false);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.placements().size() + 1, before_remove);
  EXPECT_EQ(origins(), empty_origins) << "selection removed";
  auto through_hole = layered;
  through_hole.erase(through_hole.begin() + 7);
  EXPECT_EQ(readback.placements(), through_hole);
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.placements(), layered);
  EXPECT_EQ(paint_vertices, layered_pixels);
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.placements(), through_hole);
  EXPECT_EQ(readback.revision(), lower_revision + 8);
  // Change a valid indexed assembly without changing the catalog's length,
  // timestamp or mask. Use only a disposable copy of the source page.
  const auto local = shelf_dir / "drag.catalog.json";
  const auto local_name = local.string();
  const auto page_file =
      fs::path(source).parent_path() / "pages" / second_source / "page-00.png";
  ASSERT_TRUE(fs::copy_file(page_file, shelf_dir / "page.png"));
  const auto write_tile = [&](int tile, const fs::path& dest = {}) {
    nlohmann::json ref = {
        {"id", second_source},
        {"title", "Drag control"},
        {"source_kind", "indexed-png"},
        {"bpp", 3},
        {"pixel_size", {32, 16}},
        {"indexed_path", "page.png"},
        {"indexed_sha256",
         "05b702349266c2181d74d966711ebaa3d627a36d24722f70f36e935c80f3d1ec"}};
    ref["assembly"] = nlohmann::json::array(
        {{{"x", 0}, {"y", 0}, {"page", 0}, {"page_tile", tile}}});
    nlohmann::json doc = {{"schema_version", 1},
                          {"references", nlohmann::json::array({ref})}};
    std::ofstream out(dest.empty() ? local : dest, std::ios::binary);
    out << doc.dump();
    out.close();
    return out.good();
  };
  ASSERT_TRUE(write_tile(0));
  const auto timestamp = fs::last_write_time(local);
  const auto length = fs::file_size(local);
  drag_catalog = local_name.c_str();
  const auto hover_local = [&](float x) {
    drag_frame(32, 24, false);
    drag_frame(32, 24, true);
    return drag_frame(x, 224, true) && drag_frame(x, 224, true);
  };
  // A path alone cannot connect a shelf. On this first drag the editor
  // has never seen the temporary catalog. Keep the previous plan intact.
  ASSERT_TRUE(hover_local(672));
  EXPECT_EQ(first_preview_vertices, 0);
  drag_frame(672, 224, false);
  ASSERT_TRUE(delivered);
  ASSERT_TRUE(readback.CheckSaved(lower_revision + 8).ok());
  auto local_browser = std::make_unique<CatalogTileBrowserState>();
  const auto scratch_drop = [&](float width, float left, int ink) {
    SCOPED_TRACE(width);
    const auto saved_revision = readback.revision();
    // The retained writer must cross from a live, scrolled Scratch child.
    // Keep the independent payload-only control in the ordinary invocation.
    const auto saved_display = io.DisplaySize;
    const auto saved_scale = ImGui::GetStyle().FontScaleMain;
    io.DisplaySize = {1920, 768};
    ImGui::GetStyle().FontScaleMain = 1.15f;
    project.art_catalog_file = local_name;
    auto& widgets = gui::WidgetIdRegistry::Instance();
    ImVec2 handle;
    ImVec2 first, last;
    const ImVec2 landing{left, 224};
    gui::CatalogArtDragPayload observed{};
    float scroll = 0;
    bool published = false;
    const auto cross = [&](ImVec2 mouse, bool down, bool pan = false) {
      widgets.Clear();
      io.AddMousePosEvent(mouse.x, mouse.y);
      io.AddMouseButtonEvent(0, down);
      ImGui::NewFrame();
      ImGui::SetNextWindowPos({960, 0});
      ImGui::SetNextWindowSize({width, 480});
      ImGui::Begin("Garden Scratch", nullptr, ImGuiWindowFlags_NoDecoration);
      EXPECT_TRUE(Peer::ScratchCatalog(editor));
      handle = {-1, -1};
      first = last = handle;
      auto& children = ImGui::GetCurrentWindow()->DC.ChildWindows;
      EXPECT_FALSE(children.empty());
      if (!children.empty()) {
        auto* body = children.front();
        scroll = body->Scroll.y;
        ImGui::SetScrollY(body, body->ScrollMax.y);
        for (const auto& entry : widgets.GetAllWidgets()) {
          const auto& widget = entry.second;
          if (!widget.visible || !widget.enabled || !widget.bounds.valid)
            continue;
          const auto& b = widget.bounds;
          if (widget.label == "Logical asset pixels") {
            const float dx = (b.max_x - b.min_x) / 8;
            const float dy = (b.max_y - b.min_y) / 4;
            first = {b.min_x + dx, b.min_y + dy};
            last = {b.max_x - dx, b.max_y - dy};
          }
          if (widget.label != "Drag catalog crop")
            continue;
          handle = {(b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2};
          EXPECT_TRUE(body->InnerClipRect.Contains(handle));
        }
      }
      const auto* active = ImGui::GetDragDropPayload();
      published = active && active->IsDataType(gui::kDragPayloadCatalogArt);
      if (published && active->DataSize == static_cast<int>(sizeof(observed)))
        std::memcpy(&observed, active->Data, sizeof(observed));
      ImGui::End();
      ImGui::SetNextWindowPos({0, 0});
      ImGui::SetNextWindowSize({960, 720});
      ImGui::Begin("Plan tools", nullptr, ImGuiWindowFlags_NoDecoration);
      const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
      const int start = vertices.Size;
      Peer::PlanPixels(editor, mouse.x < 960.f, 1.f, {pan ? -16.f : 0.f, 0},
                       active_world);
      first_preview_vertices = 0;
      for (int i = start; i < vertices.Size; ++i) {
        const auto& v = vertices[i];
        if (((v.col >> IM_COL32_A_SHIFT) & 255) == 192 && v.pos.x >= left &&
            v.pos.x <= left + 8 && v.pos.y >= 224 && v.pos.y <= 232)
          ++first_preview_vertices;
      }
      delivered = !down && published && !ImGui::GetDragDropPayload();
      ImGui::End();
      ImGui::Render();
    };
    for (int i = 0; i < 4; ++i)
      cross({0, 0}, false);
    ASSERT_GT(scroll, 0.f);
    for (bool pan : {true, false}) {
      // Start with one tile. On retry extend to the final tile with only
      // the release sample. Selecting pixels alone must never place art.
      ASSERT_GT(first.x, 960.f);
      ASSERT_GT(last.x, first.x);
      cross(first, false);
      cross(first, true);
      ASSERT_FALSE(published);
      cross(pan ? first : last, false);
      ASSERT_FALSE(published);
      ASSERT_TRUE(readback.CheckSaved(saved_revision).ok());
      if (!final_output && !pan) {
        // A crop is enough to arm the brush. Hover and mouse-down must
        // leave the saved plan untouched until the stroke is released.
        cross(landing, false);
        EXPECT_EQ(first_preview_vertices, ink);
        cross(landing, true);
        EXPECT_FALSE(published);
        ASSERT_TRUE(readback.CheckSaved(saved_revision).ok());
        cross(landing, false);
        EXPECT_FALSE(published);
        break;
      }
      ASSERT_GT(handle.x, 960.f);
      const auto start = handle;
      cross(start, false);
      cross(start, true);
      observed = {};
      cross(landing, true);
      ASSERT_TRUE(published);
      ASSERT_NE(observed.browser_state, nullptr);
      ASSERT_NE(observed.browser_state, local_browser.get());
      ASSERT_STREQ(observed.catalog_path, local_name.c_str());
      ASSERT_STREQ(observed.source_id, second_source);
      EXPECT_EQ(observed.x, 0);
      EXPECT_EQ(observed.y, 0);
      EXPECT_EQ(observed.width, pan ? 8 : 32);
      EXPECT_EQ(observed.height, pan ? 8 : 16);
      EXPECT_EQ(observed.bpp, 3);
      cross(landing, true);
      ASSERT_EQ(first_preview_vertices, ink);
      ASSERT_TRUE(readback.CheckSaved(saved_revision).ok());
      cross(landing, false, pan);
      ASSERT_TRUE(delivered);
      if (pan)
        ASSERT_TRUE(readback.CheckSaved(saved_revision).ok());
    }
    EXPECT_EQ(first_preview_vertices, ink);
    project.art_catalog_file = source;
    // Rebind before the later disconnected-shelf test.
    cross({0, 0}, false);
    widgets.Clear();
    io.DisplaySize = saved_display;
    ImGui::GetStyle().FontScaleMain = saved_scale;
  };
  if (final_output) {
    ASSERT_NO_FATAL_FAILURE(scratch_drop(320.f, 672.f, 80));
  }
  ASSERT_TRUE(LoadCatalogTileBrowser(*local_browser, local_name).ok());
  drag_browser = local_browser.get();
  if (!final_output) {
    ASSERT_TRUE(hover_local(672));
    EXPECT_EQ(first_preview_vertices, 80);
    ASSERT_TRUE(readback.CheckSaved(lower_revision + 8).ok());
    drag_frame(672, 224, false);
    ASSERT_TRUE(delivered);
    EXPECT_EQ(first_preview_vertices, 80);
  }
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.revision(), lower_revision + 9);
  const auto stable = readback.placements();
  ASSERT_EQ(stable.size(), through_hole.size() + 1);
  EXPECT_EQ(stable.back().asset_id, second_source);
  EXPECT_EQ(stable.back().catalog_path, local_name);
  EXPECT_EQ(stable.back().map_id, 1);
  EXPECT_EQ(stable.back().x, 10);
  EXPECT_EQ(stable.back().y, 14);
  EXPECT_EQ(stable.back().src_w, 32);
  EXPECT_EQ(stable.back().src_h, 16);
  ASSERT_EQ(stable.back().asset_sha256,
            "709dfb792e6ed7f70729f44d5ab287b611beab7ed8ac4161b78785a0539b421a");
  ASSERT_TRUE(hover_local(704));
  ASSERT_TRUE(write_tile(1));
  fs::last_write_time(local, timestamp);
  ASSERT_EQ(fs::file_size(local), length);
  drag_frame(704, 224, false);
  ASSERT_TRUE(delivered);
  ASSERT_TRUE(readback.CheckSaved(lower_revision + 9).ok());
  frame(true, 736, 224, true);
  frame(false, 736, 224, true);
  ASSERT_TRUE(readback.CheckSaved(lower_revision + 9).ok());
  // Until the browser reloads, its preview still shows the previous tile.
  ASSERT_TRUE(hover_local(704));
  drag_frame(704, 224, false);
  ASSERT_TRUE(delivered);
  ASSERT_TRUE(readback.CheckSaved(lower_revision + 9).ok());
  ASSERT_TRUE(LoadCatalogTileBrowser(*local_browser, local_name).ok());
  ASSERT_NO_FATAL_FAILURE(scratch_drop(900.f, 704.f, 84));
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.revision(), lower_revision + 10);
  ASSERT_EQ(readback.placements().size(), stable.size() + 1);
  for (size_t i = 0; i < stable.size(); ++i)
    EXPECT_EQ(readback.placements()[i], stable[i]);
  EXPECT_EQ(readback.placements().back().asset_sha256,
            "bdf0cd52990550f6262d35fd2b2becf1b3122c3aa7b1b021c361d5a9d616f6ed");
  const auto accepted = readback.placements();
  if (final_output) {
    RecordProperty("scratch_narrow_id", stable.back().id);
    RecordProperty("scratch_wide_id", accepted.back().id);
  }
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  ASSERT_TRUE(reload());
  ASSERT_EQ(readback.placements(), stable);
  ASSERT_TRUE(write_tile(0));
  fs::last_write_time(local, timestamp);
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(readback.CheckSaved(lower_revision + 11).ok());
  ASSERT_TRUE(write_tile(1));
  fs::last_write_time(local, timestamp);
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(reload());
  EXPECT_EQ(readback.revision(), lower_revision + 12);
  EXPECT_EQ(readback.placements(), accepted);
  EXPECT_FALSE(Peer::PlacementOpen(editor));
  // Lose the ad hoc connection and reload the saved plan in this context.
  // Neither a failed open nor an unrelated catalog should grant access.
  drag_browser = nullptr;
  local_browser.reset();
  frame(false);
  frame(true);
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  frame(false);
  const auto disconnected = paint_vertices;
  ASSERT_FALSE(disconnected.empty());
  CatalogTileBrowserState reconnect;
  ASSERT_FALSE(LoadCatalogTileBrowser(reconnect, missing).ok());
  frame(false);
  EXPECT_EQ(paint_vertices, disconnected);
  ASSERT_TRUE(LoadCatalogTileBrowser(reconnect, source).ok());
  frame(false);
  EXPECT_EQ(paint_vertices, disconnected);
  // Select the disconnected footprint. The target fits on the page but
  // cannot show any art. Clicking it must not start a blank stroke.
  frame(true, 708, 228, true);
  frame(false, 708, 228, true);
  ImGui::ActivateItemByID(brush_id);
  frame(false);
  frame(false, 784, 304, true);
  EXPECT_FALSE(ready_outline);
  EXPECT_TRUE(refused_outline);
  frame(true, 784, 304, true);
  EXPECT_TRUE(refused_outline);
  frame(false, 784, 304, true);
  EXPECT_EQ(paint_vertices, disconnected);
  ASSERT_TRUE(readback.CheckSaved(lower_revision + 12).ok());
  // The same catalog path has two saved crop digests. Only the currently
  // matching one can draw. The other remains in the plan for recovery.
  for (int tile : {1, 0, 1}) {
    SCOPED_TRACE(tile);
    ASSERT_TRUE(write_tile(tile));
    fs::last_write_time(local, timestamp);
    ASSERT_TRUE(LoadCatalogTileBrowser(reconnect, local_name).ok());
    // Press on the very first frame after eviction. A matching source must
    // start a visible stroke. A mismatched one must refuse immediately.
    active_pane_first = true;
    frame(true, 784, 304, true);
    active_pane_first = false;
    EXPECT_EQ(refused_outline, tile == 0);
    EXPECT_FALSE(ready_outline);
    const size_t held = tile == 1 ? 84 + 84 : 80;
    EXPECT_EQ(paint_vertices.size(), disconnected.size() + held * 12);
    const char* expected_held =
        tile == 1
            ? "6031fe0d703532cafeacdc583fbaa8a44adb894ba7db6cf030d15fceb6094465"
            : "81adb3df5a7375cf570b8cc63e6a8c3f84fd1d72f5a695b99f528a3a7038a94"
              "a";
    EXPECT_EQ(core::ComputeSourceArtifactSha256(paint_vertices), expected_held);
    frame(false, 784, 304, false);  // Release outside to cancel.
    ASSERT_TRUE(readback.CheckSaved(lower_revision + 12).ok());
    frame(false);
    const size_t added = tile == 1 ? 84 : 80;
    ASSERT_EQ(paint_vertices.size(), disconnected.size() + added * 12);
    EXPECT_EQ(paint_vertices.substr(0, disconnected.size()), disconnected);
    const float left = tile == 1 ? 704.f : 672.f;
    for (size_t i = disconnected.size(); i < paint_vertices.size(); i += 12) {
      float x, y;
      std::memcpy(&x, paint_vertices.data() + i, sizeof(x));
      std::memcpy(&y, paint_vertices.data() + i + 4, sizeof(y));
      EXPECT_GE(x, left);
      EXPECT_LE(x, left + 8);
      EXPECT_GE(y, 224);
      EXPECT_LE(y, 232);
    }
    frame(false, 784, 304, true);
    EXPECT_EQ(ready_outline, tile == 1);
    EXPECT_EQ(refused_outline, tile == 0);
    frame(false);  // Exclude the hover preview from the saved art digest.
    ASSERT_TRUE(readback.CheckSaved(lower_revision + 12).ok());
    ASSERT_TRUE(reload());
    EXPECT_EQ(readback.placements(), accepted);
    EXPECT_FALSE(Peer::PlacementOpen(editor));
  }
  if (extra) {
    ASSERT_NO_FATAL_FAILURE(check_reconnect(readback, disconnected));
    ASSERT_TRUE(fs::copy_file(readback.path(), shelf_dir / "placements.json"));
  }
  const auto restored_pixels = paint_vertices;
  // Seed only the review binding. Cancel must release it without
  // reopening Plan Art or losing the drawing. The Details reload below
  // stays disabled if a closed review still owns the saved revision.
  Peer::OpenPlanReview(editor,
                       {readback.placements().front(), readback.revision()});
  ASSERT_TRUE(Peer::PlacementOpen(editor));
  editor.CancelCatalogDrop();
  frame(false);
  ASSERT_FALSE(Peer::PlacementOpen(editor));
  EXPECT_TRUE(Peer::Planning(editor));
  EXPECT_EQ(paint_vertices, restored_pixels);
  ASSERT_TRUE(readback.CheckSaved(readback.revision()).ok());
  EXPECT_EQ(grid, original);
  // A newer review on disk must not overwrite the user's clipboard.
  ASSERT_TRUE(readback.Save().ok());
  clipboard = "keep existing clipboard";
  ASSERT_NO_FATAL_FAILURE(copy_brief());
  EXPECT_EQ(clipboard, "keep existing clipboard");
  EXPECT_TRUE(readback.CheckSaved(readback.revision()).ok());
  EXPECT_EQ(grid, original);
  EXPECT_FALSE(editor.HasPendingProjectDraftChanges());
  // The stale brief was refused. Refresh in place without toggling
  // Plan Art, then verify that the copy names the new saved bytes.
  ImGui::ActivateItemByID(details_id);
  frame(false);
  frame(false);
  ASSERT_FALSE(popups.empty());
  ASSERT_NE(popups.back().Window, nullptr);
  // Hide only this disposable test document during the first attempt.
  // The failed refresh must keep the old drawing and leave Retry available.
  const auto hidden_plan = root / "temporarily-unavailable.json";
  ASSERT_FALSE(fs::exists(hidden_plan));
  fs::rename(readback.path(), hidden_plan);
  ImGui::ActivateItemByID(popups.back().Window->GetID("Reload saved plan"));
  frame(false);
  fs::rename(hidden_plan, readback.path());
  EXPECT_EQ(paint_vertices, restored_pixels);
  EXPECT_EQ(clipboard, "keep existing clipboard");
  ASSERT_FALSE(popups.empty());
  ASSERT_NE(popups.back().Window, nullptr);
  ImGui::ActivateItemByID(popups.back().Window->GetID("Reload saved plan"));
  frame(false);
  frame(false);
  EXPECT_TRUE(popups.empty());
  EXPECT_TRUE(Peer::Planning(editor));
  EXPECT_EQ(clipboard, "keep existing clipboard");
  EXPECT_EQ(paint_vertices, restored_pixels);
  const auto refreshed = readback.SavedDigest(readback.revision());
  ASSERT_TRUE(refreshed.ok());
  ASSERT_NO_FATAL_FAILURE(copy_brief());
  EXPECT_NE(clipboard.find(*refreshed), std::string::npos);
  EXPECT_TRUE(readback.CheckSaved(readback.revision()).ok());
  EXPECT_FALSE(Peer::PlacementOpen(editor));
  // Same pointer, different world. Use a separate plan so none of the
  // retained drawings or their revisions change.
  const auto retained_revision = readback.revision();
  project.planning.proposals_dir = "review/split-world";
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  auto& dark = model.GetMapTiles(1);
  EXPECT_EQ(dark, initial_dark);
  EXPECT_EQ(model.GetMapTiles(2), initial_special);
  if (with_rom)
    control.Check(editor, /*record=*/false);
  dark[35][14] = 0x321;
  dark[36][14] = 0x322;
  ASSERT_NE(grid[35][14], dark[35][14]);
  const auto dark_original = dark;
  const int saved_world = editor.current_world_id();
  ASSERT_EQ(saved_world, 0);
  active_world = 1;
  drag_catalog = source;
  switch_source = false;
  drag_frame(32, 24, false);
  drag_frame(32, 24, true);
  ASSERT_TRUE(drag_frame(560, 224, true));
  ASSERT_TRUE(drag_frame(560, 224, true));
  EXPECT_GT(plan_vertices, 0);
  drag_frame(560, 224, false);
  ASSERT_TRUE(delivered);
  plan_art::Store split;
  ASSERT_TRUE(split.Load(root, core::ProposalQueueDirectory(project)).ok());
  ASSERT_NE(split.path(), readback.path());
  ASSERT_EQ(split.placements().size(), 1u);
  const auto dark_stamp = split.placements().front();
  EXPECT_EQ(dark_stamp.map_id, 0x41);
  EXPECT_EQ(dark_stamp.x, 3);
  EXPECT_EQ(dark_stamp.y, 14);
  EXPECT_EQ(dark_stamp.before, (std::vector<int>{0x321}));
  EXPECT_EQ(dark_stamp.asset_sha256, dropped.asset_sha256);
  const auto split_revision = split.revision();
  frame(false, 560, 224, true);
  frame(true, 560, 224, true);
  frame(true, 576, 224, true);
  frame(false, 576, 224, true);
  ASSERT_TRUE(split.Load(root, core::ProposalQueueDirectory(project)).ok());
  ASSERT_EQ(split.revision(), split_revision + 1);
  ASSERT_EQ(split.placements().size(), 2u);
  EXPECT_EQ(split.placements().front(), dark_stamp);
  const auto& next = split.placements().back();
  EXPECT_EQ(next.map_id, 0x41);
  EXPECT_EQ(next.x, 4);
  EXPECT_EQ(next.y, 14);
  EXPECT_EQ(next.before, (std::vector<int>{0x322}));
  frame(false);
  EXPECT_EQ(paint_vertices.size(), 2u * 508 * 12);
  EXPECT_EQ(core::ComputeSourceArtifactSha256(paint_vertices),
            "d1eaf345b3763fafbd9c67bfc9dbaed1be4562613d2112920085c04cff15aaa4");
  const auto dark_pixels = paint_vertices;
  frame(true);
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  // The same queue is temporarily missing. Keep the last visible drawing
  // without letting a catalog drop create a replacement document.
  const auto hidden_split = root / "hidden-split.json";
  fs::rename(split.path(), hidden_split);
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  frame(false);
  EXPECT_EQ(paint_vertices, dark_pixels);
  const auto previous_clipboard = clipboard;
  ASSERT_NO_FATAL_FAILURE(copy_brief());
  EXPECT_EQ(clipboard, previous_clipboard);
  drag_frame(32, 24, false);
  drag_frame(32, 24, true);
  ASSERT_TRUE(drag_frame(608, 224, true));
  ASSERT_TRUE(drag_frame(608, 224, true));
  drag_frame(608, 224, false);
  frame(false);
  EXPECT_EQ(paint_vertices, dark_pixels);
  ASSERT_FALSE(fs::exists(split.path()));
  fs::rename(hidden_split, split.path());
  ImGui::ActivateItemByID(details_id);
  frame(false);
  frame(false);
  ASSERT_FALSE(popups.empty());
  ASSERT_NE(popups.back().Window, nullptr);
  ImGui::ActivateItemByID(popups.back().Window->GetID("Reload saved plan"));
  frame(false);
  frame(false);
  EXPECT_TRUE(popups.empty());
  EXPECT_EQ(paint_vertices, dark_pixels);
  const auto split_digest = split.SavedDigest(split_revision + 1);
  ASSERT_TRUE(split_digest.ok());
  ASSERT_NO_FATAL_FAILURE(copy_brief());
  EXPECT_NE(clipboard.find(*split_digest), std::string::npos);
  frame(true);
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  frame(false);
  EXPECT_EQ(paint_vertices, dark_pixels);
  EXPECT_TRUE(split.CheckSaved(split_revision + 1).ok());
  active_world = 0;
  frame(false);
  EXPECT_TRUE(paint_vertices.empty());
  EXPECT_EQ(editor.current_world_id(), saved_world);
  EXPECT_EQ(grid, original);
  EXPECT_EQ(dark, dark_original);
  // A competing save during a first drop or a move must leave a
  // copyable proposal, including both ends of a move. Use separate queues.
  for (bool moving : {false, true}) {
    SCOPED_TRACE(moving);
    project.planning.proposals_dir =
        moving ? "review/move-conflict" : "review/drop-conflict";
    frame(false);
    ASSERT_FALSE(Peer::Planning(editor));
    frame(true);
    frame(false);
    ASSERT_TRUE(Peer::Planning(editor));
    clipboard.clear();
    drag_frame(32, 24, false);
    drag_frame(32, 24, true);
    ASSERT_TRUE(drag_frame(560, 224, true));
    ASSERT_TRUE(drag_frame(560, 224, true));
    if (moving) {
      drag_frame(560, 224, false);
      ASSERT_TRUE(delivered);
      frame(false);
      ImGui::ActivateItemByID(move_id);
      frame(false);
    }
    plan_art::Store competing;
    ASSERT_TRUE(
        competing.Load(root, core::ProposalQueueDirectory(project)).ok());
    ASSERT_EQ(competing.placements().size(), moving ? 1u : 0u);
    const auto base = competing.revision();
    if (moving) {
      auto changed = competing.placements().front();
      changed.state = "blocked";
      changed.reason = "Keep this entrance";
      ASSERT_TRUE(competing.Update(changed).ok());
    }
    ASSERT_TRUE(competing.Save(base).ok());
    if (moving) {
      // A no-op must still notice a competing review, without generating
      // a recovery copy for an edit that never changed anything.
      const auto drafts = Peer::CopyCount(editor);
      frame(true, 560, 224, true);
      frame(false, 560, 224, true);
      EXPECT_EQ(Peer::CopyCount(editor), drafts);
      EXPECT_TRUE(competing.CheckSaved(base + 1).ok());
      frame(true, 592, 224, true);
      frame(false, 592, 224, true);
    } else {
      drag_frame(560, 224, false);
      ASSERT_TRUE(delivered);
    }
    frame(false);
    EXPECT_TRUE(clipboard.empty());
    ASSERT_FALSE(Peer::CopiesEmpty(editor));
    frame(true, copy_x, recovery_y);
    frame(false, copy_x, recovery_y);
    const auto copy = nlohmann::json::parse(clipboard, nullptr, false);
    ASSERT_TRUE(copy.is_object());
    EXPECT_EQ(copy.at("schema"), "yaze.plan_art.unconfirmed_edit.v1");
    EXPECT_EQ(copy.at("operation"), moving ? "move" : "drop");
    EXPECT_EQ(copy.at("base_revision"), base);
    EXPECT_EQ(copy.contains("previous"), moving);
    plan_art::Placement proposed;
    ASSERT_TRUE(plan_art::detail::Decode(copy.at("proposed"), proposed));
    EXPECT_EQ(proposed.map_id, 1);
    EXPECT_EQ(proposed.x, moving ? 5 : 3);
    EXPECT_EQ(proposed.y, 14);
    EXPECT_EQ(proposed.state, "pending");
    EXPECT_EQ(proposed.asset_sha256, dropped.asset_sha256);
    if (moving) {
      plan_art::Placement previous;
      ASSERT_TRUE(plan_art::detail::Decode(copy.at("previous"), previous));
      EXPECT_EQ(previous.id, proposed.id);
      EXPECT_EQ(previous.x, 3);
      EXPECT_EQ(previous.state, "pending");
      EXPECT_EQ(competing.placements().front().state, "blocked");
    }
    const auto local_copy = clipboard;
    project.planning.proposals_dir = "review/split-world";
    frame(false);
    project.planning.proposals_dir =
        moving ? "review/move-conflict" : "review/drop-conflict";
    frame(false);
    frame(true);
    frame(false);
    clipboard.clear();
    frame(true, copy_x, recovery_y);
    frame(false, copy_x, recovery_y);
    EXPECT_EQ(clipboard, local_copy);
    EXPECT_TRUE(competing.CheckSaved(base + 1).ok());
    EXPECT_EQ(grid, original);
    EXPECT_EQ(dark, dark_original);
  }
  EXPECT_TRUE(readback.CheckSaved(retained_revision).ok());
  // Use a disposable shelf so the retained reconnect fixture stays intact.
  project.planning.proposals_dir = "review/undo-restore";
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  const auto undo_dir = root / "undo-shelf";
  ASSERT_TRUE(fs::create_directory(undo_dir));
  ASSERT_TRUE(fs::copy_file(page_file, undo_dir / "page.png"));
  const auto undo_file = undo_dir / "drag.catalog.json";
  const auto undo_name = undo_file.string();
  ASSERT_TRUE(write_tile(1, undo_file));
  const auto undo_time = fs::last_write_time(undo_file);
  CatalogTileBrowserState undo_browser;
  ASSERT_TRUE(LoadCatalogTileBrowser(undo_browser, undo_name).ok());
  drag_catalog = undo_name.c_str();
  drag_browser = &undo_browser;
  switch_source = true;
  ASSERT_TRUE(hover_local(704));
  drag_frame(704, 224, false);
  ASSERT_TRUE(delivered);
  frame(false);
  const auto undo_pixels = paint_vertices;
  ASSERT_EQ(undo_pixels.size(), 84u * 12);
  plan_art::Store restored;
  const auto check_restore = [&] {
    return restored.Load(root, core::ProposalQueueDirectory(project)).ok();
  };
  ASSERT_TRUE(check_restore());
  const auto undo_rows = restored.placements();
  ASSERT_EQ(undo_rows.size(), 1u);
  ImGui::ActivateItemByID(remove_id);
  frame(false);
  ASSERT_TRUE(check_restore());
  ASSERT_TRUE(restored.placements().empty());
  const auto removed_revision = restored.revision();
  actions["removed"] = removed_revision;
  ASSERT_TRUE(write_tile(0, undo_file));
  fs::last_write_time(undo_file, undo_time);
  ASSERT_EQ(fs::file_size(undo_file), length);
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  EXPECT_TRUE(paint_vertices.empty());
  ASSERT_TRUE(restored.CheckSaved(removed_revision).ok());
  ASSERT_TRUE(check_restore());
  actions["refused"] = restored.revision();
  ASSERT_TRUE(write_tile(1, undo_file));
  fs::last_write_time(undo_file, undo_time);
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  ASSERT_TRUE(check_restore());
  EXPECT_EQ(restored.revision(), removed_revision + 1);
  EXPECT_EQ(restored.placements(), undo_rows);
  EXPECT_EQ(paint_vertices, undo_pixels);
  actions["retry"] = restored.revision();
  actions["retry_vertices"] = paint_vertices.size() / 12;
  // Removing an existing row via Redo never needs the source art.
  ASSERT_TRUE(write_tile(0, undo_file));
  fs::last_write_time(undo_file, undo_time);
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(check_restore());
  EXPECT_EQ(restored.revision(), removed_revision + 2);
  actions["redo"] = restored.revision();
  EXPECT_TRUE(restored.placements().empty());
  EXPECT_TRUE(paint_vertices.empty());
  // Restore the seed, then lose its source after undoing a two-stamp
  // stroke. No layer is selected, so Details must identify the retry.
  const auto retained_copies = Peer::CopyCount(editor);
  ASSERT_TRUE(write_tile(1, undo_file));
  fs::last_write_time(undo_file, undo_time);
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  ASSERT_TRUE(check_restore());
  ASSERT_EQ(restored.placements(), undo_rows);
  ImGui::ActivateItemByID(brush_id);
  frame(false);
  frame(true, 736, 224, true);
  frame(true, 768, 224, true);
  frame(false, 768, 224, true);
  ASSERT_TRUE(check_restore());
  const auto stroke_rows = restored.placements();
  frame(false);
  const auto retry_pixels = paint_vertices;
  ASSERT_GT(retry_pixels.size(), undo_pixels.size());
  ASSERT_EQ(stroke_rows.size(), 3u);
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  ASSERT_TRUE(check_restore());
  ASSERT_EQ(restored.placements(), undo_rows);
  const auto before_retry = restored.revision();
  ASSERT_TRUE(write_tile(0, undo_file));
  fs::last_write_time(undo_file, undo_time);
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(restored.CheckSaved(before_retry).ok());
  std::string retry_details;
  tool_log = &retry_details;
  ImGui::ActivateItemByID(details_id);
  frame(false);
  frame(false);
  tool_log = nullptr;
  EXPECT_NE(retry_details.find("Redo kept"), std::string::npos);
  EXPECT_NE(retry_details.find("Crop (0,0)"), std::string::npos);
  EXPECT_NE(retry_details.find(second_source), std::string::npos);
  EXPECT_NE(retry_details.find("drag.catalog.json"), std::string::npos);
  io.AddKeyEvent(ImGuiKey_Escape, true);
  frame(false);
  io.AddKeyEvent(ImGuiKey_Escape, false);
  frame(false);
  ASSERT_TRUE(write_tile(1, undo_file));
  fs::last_write_time(undo_file, undo_time);
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(check_restore());
  EXPECT_EQ(restored.revision(), before_retry + 1);
  EXPECT_EQ(restored.placements(), stroke_rows);
  EXPECT_EQ(grid, original);
  EXPECT_EQ(dark, dark_original);
  EXPECT_EQ(Peer::CopyCount(editor), retained_copies);
  frame(false);
  EXPECT_EQ(paint_vertices, retry_pixels);
  // Reuse one disposable shelf without reopening Art Catalog. A plan
  // reload must recheck its saved crop even when size and mtime match.
  project.planning.proposals_dir = "review/reload-crop";
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  plan_art::Store single;
  ASSERT_TRUE(single.Load(root, core::ProposalQueueDirectory(project)).ok());
  ASSERT_TRUE(single.Add(undo_rows.front()).ok());
  ASSERT_TRUE(single.Save(0).ok());
  ASSERT_TRUE(write_tile(1, undo_file));
  fs::last_write_time(undo_file, undo_time);
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  ASSERT_EQ(paint_vertices, undo_pixels);
  for (int tile : {0, 1}) {
    SCOPED_TRACE(tile);
    ASSERT_TRUE(write_tile(tile, undo_file));
    fs::last_write_time(undo_file, undo_time);
    ASSERT_EQ(fs::file_size(undo_file), length);
    ImGui::ActivateItemByID(details_id);
    frame(false);
    frame(false);
    ASSERT_FALSE(popups.empty());
    ASSERT_NE(popups.back().Window, nullptr);
    ImGui::ActivateItemByID(popups.back().Window->GetID("Reload saved plan"));
    frame(false);
    frame(false);
    EXPECT_TRUE(popups.empty());
    ASSERT_TRUE(single.CheckSaved(1).ok());
    if (tile == 0) {
      EXPECT_TRUE(paint_vertices.empty());
    } else {
      EXPECT_EQ(paint_vertices, undo_pixels);
    }
    EXPECT_EQ(grid, original);
    EXPECT_EQ(dark, dark_original);
  }
  // Reverse the two sources in a separate drawing. The upper Garden
  // stamp has a transparent first column inside an occupied Tile16.
  project.planning.proposals_dir = "review/pixel-pick";
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  plan_art::Store picks;
  const auto load_picks = [&] {
    return picks.Load(root, core::ProposalQueueDirectory(project)).ok();
  };
  ASSERT_TRUE(load_picks());
  ASSERT_TRUE(picks.Add(top).ok());
  ASSERT_TRUE(picks.Add(dropped).ok());
  ASSERT_TRUE(picks.Save(0).ok());
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  const auto both = picks.placements();
  for (int dx : {0, 1}) {
    SCOPED_TRACE(dx);
    frame(true, 560 + dx, 232, true);
    frame(false, 560 + dx, 232, true);
    const auto selected_origin = canvas_origin;
    std::string selected_text;
    tool_log = &selected_text;
    frame(false);
    tool_log = nullptr;
    EXPECT_NE(selected_text.find(dx == 0 ? "#1 $01 (3,14)" : "#2 $01 (3,14)"),
              std::string::npos);
    EXPECT_EQ(canvas_origin.x, selected_origin.x);
    EXPECT_EQ(canvas_origin.y, selected_origin.y);
    ASSERT_TRUE(picks.CheckSaved(picks.revision()).ok());
    ImGui::ActivateItemByID(remove_id);
    frame(false);
    ASSERT_TRUE(load_picks());
    ASSERT_EQ(picks.placements().size(), 1u);
    EXPECT_EQ(picks.placements().front(), dx == 0 ? dropped : top);
    ImGui::ActivateItemByID(undo_sketch_id);
    frame(false);
    ASSERT_TRUE(load_picks());
    EXPECT_EQ(picks.placements(), both);
  }
  // Same page, position, dimensions and source name as layer 2, but
  // a different 16px crop. The old picker gave both the same label.
  auto adjacent = payload;
  adjacent.x = 32;
  adjacent.width = adjacent.height = 16;
  target.world_position = {560, 224};
  ASSERT_TRUE(Peer::Sketch(editor, adjacent, target, false).ok());
  ASSERT_TRUE(load_picks());
  ASSERT_EQ(picks.placements().size(), 3u);
  const auto& third = picks.placements().back();
  EXPECT_EQ(third.asset_id, dropped.asset_id);
  EXPECT_NE(third.asset_sha256, dropped.asset_sha256);
  EXPECT_EQ(third.src_x, 32);
  std::string description;
  tool_log = &description;
  frame(false);
  EXPECT_NE(description.find("#3 $01 (3,14)"), std::string::npos);
  ImGui::ActivateItemByID(layer_picker_id);
  frame(false);
  frame(false);
  EXPECT_NE(description.find("#2 $01 (3,14) · crop 16,0"), std::string::npos);
  EXPECT_NE(description.find("#3 $01 (3,14) · crop 32,0"), std::string::npos);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  frame(false);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  frame(false);
  ASSERT_TRUE(picks.CheckSaved(picks.revision()).ok());
  ImGui::ActivateItemByID(details_id);
  frame(false);
  frame(false);
  tool_log = nullptr;
  EXPECT_NE(description.find("Layer 3"), std::string::npos);
  EXPECT_NE(description.find("Crop (32,0)"), std::string::npos);
  EXPECT_NE(description.find(dropped.asset_id), std::string::npos);
  EXPECT_TRUE(picks.CheckSaved(picks.revision()).ok());
  // The new crop branched from Undo. The old Remove must no longer be
  // available, even when the picker and Details have been opened.
  const auto branch = picks.placements();
  const auto branch_revision = picks.revision();
  const auto branch_pixels = paint_vertices;
  ASSERT_FALSE(branch_pixels.empty());
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(picks.CheckSaved(branch_revision).ok());
  EXPECT_EQ(paint_vertices, branch_pixels);

  // Sweep right to left across the selected anchor at x=3. Its two
  // underlying layers must survive. The new run is in gesture order.
  frame(true, 592, 224, true);
  // Reverse the timing control here. The no-ROM suite now crosses the
  // overlapping anchor on button-up alone, then undoes and redoes the run.
  if (retain)
    frame(true, 544, 224, true);
  ASSERT_TRUE(picks.CheckSaved(branch_revision).ok());
  frame(false, 544, 224, true);
  frame(false);
  ASSERT_TRUE(load_picks());
  const auto swept = picks.placements();
  const auto swept_pixels = paint_vertices;
  ASSERT_EQ(picks.revision(), branch_revision + 1);
  ASSERT_EQ(swept.size(), branch.size() + 3);
  EXPECT_GT(swept_pixels.size(), branch_pixels.size());
  for (size_t i = 0; i < branch.size(); ++i)
    EXPECT_EQ(swept[i], branch[i]);
  int offset = 0;
  for (int x : {5, 4, 2}) {
    const auto& stamp = swept[branch.size() + offset++];
    EXPECT_EQ(stamp.x, x);
    EXPECT_EQ(stamp.y, 14);
    EXPECT_EQ(stamp.map_id, 1);
    EXPECT_EQ(stamp.asset_sha256, branch.back().asset_sha256);
  }
  // A tool switch must not lose a grouped edit or its redo. Only the
  // private pixel-pick document is used here, after the retained capture.
  const auto cycle_plan = [&]() {
    frame(false);
    frame(true);
    frame(false);
    ASSERT_FALSE(Peer::Planning(editor));
    frame(true);
    frame(false);
    ASSERT_TRUE(Peer::Planning(editor));
    frame(false);
    EXPECT_EQ(origins(), empty_origins) << "resumed drawing";
    frame(false);
  };
  ASSERT_NO_FATAL_FAILURE(cycle_plan());
  ASSERT_TRUE(picks.CheckSaved(branch_revision + 1).ok());
  EXPECT_EQ(paint_vertices, swept_pixels);
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  ASSERT_TRUE(load_picks());
  EXPECT_EQ(picks.revision(), branch_revision + 2);
  EXPECT_EQ(picks.placements(), branch);
  EXPECT_EQ(paint_vertices, branch_pixels);
  ASSERT_NO_FATAL_FAILURE(cycle_plan());
  ASSERT_TRUE(picks.CheckSaved(branch_revision + 2).ok());
  ImGui::ActivateItemByID(redo_sketch_id);
  frame(false);
  ASSERT_TRUE(load_picks());
  EXPECT_EQ(picks.revision(), branch_revision + 3);
  EXPECT_EQ(picks.placements(), swept);
  EXPECT_EQ(paint_vertices, swept_pixels);
  // Even a byte-only replacement with the same revision and the same
  // decoded rows must retire history from the earlier document.
  {
    std::ofstream replacement(picks.path(), std::ios::binary | std::ios::app);
    replacement << ' ';
    replacement.close();
    ASSERT_TRUE(replacement.good());
  }
  ASSERT_FALSE(picks.CheckSaved(branch_revision + 3).ok());
  ASSERT_NO_FATAL_FAILURE(cycle_plan());
  ASSERT_TRUE(load_picks());
  ASSERT_EQ(picks.revision(), branch_revision + 3);
  ImGui::ActivateItemByID(undo_sketch_id);
  frame(false);
  EXPECT_TRUE(picks.CheckSaved(branch_revision + 3).ok());
  EXPECT_EQ(paint_vertices, swept_pixels);
  EXPECT_TRUE(readback.CheckSaved(retained_revision).ok());
  EXPECT_EQ(grid, original);
  EXPECT_EQ(dark, dark_original);
  EXPECT_FALSE(Peer::PlacementOpen(editor));
  EXPECT_FALSE(editor.HasPendingProjectDraftChanges());
  if (final_output)
    RecordProperty("garden_actions", actions.dump());
  if (final_output)
    RecordProperty("garden_move_vertices", move_vertices.dump());
  project.filepath = (root / "another" / "project.yaze").string();
  EXPECT_EQ(frame(false), 0);
  EXPECT_FALSE(Peer::Planning(editor));
  EXPECT_EQ(model.GetMapTiles(0), original);
  EXPECT_EQ(model.GetMapTiles(1), dark_original);
  EXPECT_EQ(model.GetMapTiles(2), initial_special);
  if (with_rom)
    control.Check(editor);
}

TEST(OverworldEditorStateTest, PlanArtExteriorStudyTwoMovesAndRebind) {
  const char* source = std::getenv("YAZE_TEST_PLAN_ART_CATALOG");
  if (!source || !*source)
    GTEST_SKIP() << "No private gate catalog";
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze-garden-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directory(root));
  struct Cleanup {
    fs::path root;
    ImGuiContext* context;
    ~Cleanup() {
      ImGui::DestroyContext(context);
      std::error_code ec;
      fs::remove_all(root, ec);
    }
  } cleanup{root, ImGui::CreateContext()};
  ImGui::SetCurrentContext(cleanup.context);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1024, 768);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  io.ConfigInputTrickleEventQueue = false;
  project::YazeProject project;
  project.filepath = (root / "project.yaze").string();
  project.art_catalog_file = source;
  PlanArtRomControl control;
  ASSERT_NO_FATAL_FAILURE(control.Load());
  OverworldEditor editor(&control.rom);
  editor.SetProjectContextProvider([&] { return &project; });
  using Peer = OverworldEditorStateTestPeer;
  auto& model = Peer::World(editor);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(model, 128);
  Peer::InitEditorPaintingForTest(editor);
  auto& grid = model.GetMapTiles(0);
  Peer::SeedTerrainHistory(editor);
  ASSERT_TRUE(editor.CanUndo());
  const auto terrain = editor.GetUndoDescription();
  // An 8 x 5 doorway starts at local (10,3) on page 1. Give each
  // one-cell move a distinct footprint even when the art is identical.
  grid[43][4] = 0x234;
  grid[50][7] = 0x345;
  grid[51][7] = 0x456;
  std::vector<int> initial_cells(40), middle_cells(40), final_cells(40);
  initial_cells[0] = 0x123;
  initial_cells[9] = middle_cells[8] = 0x234;
  middle_cells[39] = final_cells[38] = 0x345;
  final_cells[39] = 0x456;
  const auto original = grid;
  const auto initial_dark = model.GetMapTiles(1);
  const auto initial_special = model.GetMapTiles(2);

  const char* retain = std::getenv("YAZE_TEST_RETAIN_EXTERIOR");
  const char* reopen = std::getenv("YAZE_TEST_REOPEN_EXTERIOR");
  ASSERT_FALSE(retain && reopen);
  const auto queue = core::ProposalQueueDirectory(project);
  const auto saved = root / queue / "plan-art/placements.json";
  if (reopen) {
    ASSERT_TRUE(fs::create_directories(saved.parent_path()));
    ASSERT_TRUE(fs::copy_file(reopen, saved));
  }
  std::string exterior_pixels;
  const auto capture = [&](const ImVector<ImDrawVert>& vertices, int begin) {
    exterior_pixels.clear();
    for (int i = begin; i < vertices.Size; ++i) {
      const auto& v = vertices[i];
      if (((v.col >> IM_COL32_A_SHIFT) & 255) != 191)
        continue;
      exterior_pixels.append(reinterpret_cast<const char*>(&v.pos.x),
                             sizeof(float));
      exterior_pixels.append(reinterpret_cast<const char*>(&v.pos.y),
                             sizeof(float));
      for (int shift : {IM_COL32_R_SHIFT, IM_COL32_G_SHIFT, IM_COL32_B_SHIFT,
                        IM_COL32_A_SHIFT})
        exterior_pixels.push_back(static_cast<char>((v.col >> shift) & 255));
    }
  };
  ImVec2 click_point{22, 18};
  bool pick = false;
  const auto frame = [&](bool down) {
    io.AddMousePosEvent(pick ? 712.f : click_point.x,
                        pick ? 296.f : click_point.y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({960, 720});
    ImGui::Begin("Plan tools", nullptr, ImGuiWindowFlags_NoDecoration);
    Peer::PlanTools(editor);
    const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
    const int begin = vertices.Size;
    const auto drawn = Peer::PlanPixels(editor, pick, 1.f, {0, 240});
    capture(vertices, begin);
    ImGui::End();
    ImGui::Render();
    return drawn;
  };
  frame(false);
  frame(false);
  frame(true);
  frame(false);
  ASSERT_TRUE(Peer::Planning(editor));
  // Even a fresh sketch must never fall through to the map stack.
  EXPECT_FALSE(editor.CanUndo());
  ASSERT_FALSE(editor.Undo().ok());
  EXPECT_EQ(grid, original);
  EXPECT_EQ(editor.undo_manager().UndoStackSize(), 1u);
  gui::CatalogArtDragPayload payload{};
  const auto path = fs::path(source).parent_path() / "Garden-study.json";
  const auto study = LoadSheetStudy(path);
  ASSERT_TRUE(study.ok()) << study.status();
  const auto id = StudyWindowId(*study, study->windows.front());
  ASSERT_LT(path.string().size(), sizeof(payload.catalog_path));
  std::snprintf(payload.catalog_path, sizeof(payload.catalog_path), "%s",
                path.string().c_str());
  std::snprintf(payload.source_id, sizeof(payload.source_id), "%s", id.c_str());
  payload.x = 440;
  payload.width = 128;
  payload.height = 80;
  payload.bpp = 32;
  OverworldContextTarget target;
  target.map_id = 1;
  target.parent_map_id = 0;
  target.world_position = {672, 48};
  const auto verify_final = [&]() {
    plan_art::Store final_plan;
    ASSERT_TRUE(final_plan.Load(root, queue).ok());
    ASSERT_TRUE(final_plan.CheckSaved(5).ok());
    ASSERT_EQ(final_plan.placements().size(), 1u);
    const auto& door = final_plan.placements().front();
    ASSERT_EQ(door.asset_id, id);
    ASSERT_EQ(door.asset_sha256, study->source_sha256);
    ASSERT_EQ(door.map_id, 1);
    ASSERT_EQ(door.x, 12);
    ASSERT_EQ(door.y, 3);
    EXPECT_EQ(door.before, final_cells) << "Redo and fresh reader";
    ASSERT_EQ(door.mask.size(), 40u);
    ASSERT_GT(frame(false), 12);
    ASSERT_EQ(exterior_pixels.size(), 2587u * 4u * 12u);
    const auto pixels = core::ComputeSourceArtifactSha256(exterior_pixels);
    // The final doorway begins at (704,288) after two moves and Redo.
    EXPECT_EQ(
        pixels,
        "d7379bf6898f0793bb95a241917933cea3a8af01abc5f2fe0841e0538c75a41b");
    auto bytes = plan_art::detail::Read(saved);
    ASSERT_TRUE(bytes.ok() && bytes->has_value());
    RecordProperty("exterior_pixels", pixels);
    RecordProperty("exterior_id", door.id);
    RecordProperty("exterior_plan", core::ComputeSourceArtifactSha256(**bytes));
    RecordProperty("exterior_phase", reopen ? "reopen" : "write");
    EXPECT_EQ(grid, original);
    EXPECT_FALSE(editor.HasPendingProjectDraftChanges());
  };
  if (reopen) {
    ASSERT_NO_FATAL_FAILURE(verify_final());
    const auto input = plan_art::detail::Read(reopen);
    const auto copy = plan_art::detail::Read(saved);
    ASSERT_TRUE(input.ok() && copy.ok() && input->has_value());
    ASSERT_EQ(*input, *copy);
    // Only the temporary reader's copy receives a stale source fingerprint.
    frame(true);
    frame(false);
    ASSERT_FALSE(Peer::Planning(editor));
    plan_art::Store stale;
    ASSERT_TRUE(stale.Load(root, queue).ok());
    auto changed = stale.placements().front();
    changed.asset_sha256.assign(64, '0');
    ASSERT_TRUE(stale.Update(changed).ok());
    ASSERT_TRUE(stale.Save(5).ok());
    frame(true);
    frame(false);
    ASSERT_TRUE(Peer::Planning(editor));
    EXPECT_TRUE(exterior_pixels.empty());
    pick = true;
    frame(true);
    frame(false);
    const auto rejected = Peer::Sketch(editor, payload, target, true);
    EXPECT_EQ(rejected.code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(rejected.message(), "Reference changed. Plan retained.");
    EXPECT_TRUE(stale.CheckSaved(6).ok());
    const auto after = plan_art::detail::Read(reopen);
    ASSERT_TRUE(after.ok());
    EXPECT_EQ(*input, *after);
    EXPECT_EQ(grid, original);
    EXPECT_EQ(model.GetMapTiles(1), initial_dark);
    EXPECT_EQ(model.GetMapTiles(2), initial_special);
    control.Check(editor);
    EXPECT_FALSE(editor.HasPendingProjectDraftChanges());
    return;
  }
  // Exercise the real study widget rather than manufacturing the first drop.
  // The isolated project has an explicit shelf even without a local library.
  CatalogTileBrowserState browser;
  browser.project_art_catalog_path = source;
  const auto loaded = LoadCatalogTileBrowser(browser, source);
  ASSERT_TRUE(loaded.ok()) << loaded;
  GraphicsEditorState destination;
  auto& registry = gui::WidgetIdRegistry::Instance();
  ImVec2 handle{-1, -1};
  bool study_drag = false;
  bool scratch_source = false;
  ImVec2 disclosure{-1, -1};
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
  const auto drag = [&](ImVec2 mouse, bool down) {
    registry.Clear();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({320, 720});
    ImGui::Begin("Exterior shelf", nullptr, ImGuiWindowFlags_NoDecoration);
    if (scratch_source) {
      EXPECT_TRUE(Peer::ScratchCatalog(editor));
    } else {
      DrawCatalogTileBrowser(browser, destination, nullptr, "");
    }
    handle = disclosure = {-1, -1};
    for (const auto& entry : registry.GetAllWidgets()) {
      const auto& widget = entry.second;
      if (!widget.visible || !widget.enabled || !widget.bounds.valid)
        continue;
      const auto& b = widget.bounds;
      const ImVec2 center((b.min_x + b.max_x) / 2, (b.min_y + b.max_y) / 2);
      if (widget.label == "Exterior reference")
        disclosure = center;
      if (widget.label == "Drag reference window")
        handle = center;
    }
    if (handle.x >= 0)
      EXPECT_TRUE(ImGui::GetCurrentWindow()->InnerClipRect.Contains(handle));
    const auto* active = ImGui::GetDragDropPayload();
    study_drag = active && active->IsDataType(kStudyWindowDrag);
    ImGui::End();
    ImGui::SetNextWindowPos({320, 0});
    ImGui::SetNextWindowSize({704, 720});
    ImGui::Begin("Exterior target", nullptr, ImGuiWindowFlags_NoDecoration);
    // Page 1 begins at screen (320,0). A crop at (160,48) covers 8x5 cells.
    const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
    const int begin = vertices.Size;
    const int drawn = Peer::PlanPixels(editor, false, 1.f, {-192, 0});
    capture(vertices, begin);
    ImGui::End();
    ImGui::Render();
    registry.Clear();
    return drawn;
  };
  const ImVec2 landing{488, 56};
  ImGui::GetStyle().FontScaleMain = 1.15f;
  const auto preview = [&] {
    drag({20, 20}, false);
    ASSERT_GT(disclosure.x, 0);
    const auto toggle = disclosure;
    drag(toggle, false);
    drag(toggle, true);
    drag(toggle, false);
    ASSERT_GT(handle.x, 0);
    const auto start = handle;
    drag(start, false);
    drag(start, true);
    drag(landing, true);
    ASSERT_TRUE(study_drag);
    EXPECT_GT(drag(landing, true), 12);
  };
  ASSERT_NO_FATAL_FAILURE(preview());
  // Independent source PNG control. 2,587 horizontal runs at screen (480,48).
  ASSERT_EQ(exterior_pixels.size(), 2587u * 4u * 12u);
  const auto ghost = exterior_pixels;
  EXPECT_EQ(core::ComputeSourceArtifactSha256(ghost),
            "947c76f811948db9128fc5f116830e7dc5a66bee3d02ee65768ca7cfb7fd3fd4");
  EXPECT_FALSE(fs::exists(saved));
  // Cancel the Graphics drag outside the map. Open the real Plan Art catalog
  // child and require the same source pixels before accepting a single placement.
  drag({20, 20}, false);
  ASSERT_FALSE(fs::exists(saved));
  frame(false);
  scratch_source = true;
  ASSERT_NO_FATAL_FAILURE(preview());
  ASSERT_TRUE(exterior_pixels == ghost);
  ASSERT_FALSE(fs::exists(saved));
  drag(landing, false);
  EXPECT_TRUE(fs::exists(saved));
  EXPECT_TRUE(exterior_pixels == ghost);
  EXPECT_FALSE(Peer::PlacementOpen(editor));
  ASSERT_GT(frame(false), 12);
  plan_art::Store readback;
  ASSERT_TRUE(readback.Load(root, core::ProposalQueueDirectory(project)).ok());
  ASSERT_EQ(readback.placements().size(), 1u);
  const auto first = readback.placements().front();
  EXPECT_EQ(first.map_id, 1);
  EXPECT_EQ(first.x, 10);
  EXPECT_EQ(first.y, 3);
  EXPECT_EQ(first.width, 8);
  EXPECT_EQ(first.height, 5);
  EXPECT_EQ(first.bpp, 32);
  EXPECT_EQ(first.mask.size(), 40u);
  EXPECT_TRUE(std::all_of(first.mask.begin(), first.mask.end(),
                          [](auto used) { return used == 1; }));
  ASSERT_EQ(first.before.size(), 40u);
  EXPECT_EQ(first.before, initial_cells);
  EXPECT_EQ(first.asset_id, id);
  EXPECT_EQ(first.asset_sha256, study->source_sha256);
  for (int col : {11, 12}) {
    target.world_position.x = 512 + col * 16;
    ASSERT_TRUE(Peer::Sketch(editor, payload, target, true).ok());
    ASSERT_TRUE(
        readback.Load(root, core::ProposalQueueDirectory(project)).ok());
    ASSERT_EQ(readback.placements().size(), 1u);
    EXPECT_EQ(readback.placements().front().id, first.id);
    EXPECT_EQ(readback.placements().front().x, col);
    EXPECT_EQ(readback.placements().front().before,
              col == 11 ? middle_cells : final_cells);
  }
  target.world_position.x = 512 + 31 * 16;
  EXPECT_FALSE(Peer::Sketch(editor, payload, target, true).ok());
  target.world_position.x = 512 + 9 * 16;
  payload.x = 441;
  EXPECT_FALSE(Peer::Sketch(editor, payload, target, true).ok());
  ASSERT_TRUE(readback.Load(root, core::ProposalQueueDirectory(project)).ok());
  ASSERT_EQ(readback.placements().size(), 1u);
  EXPECT_EQ(readback.placements().front().x, 12);
  EXPECT_EQ(readback.placements().front().src_x, 440);
  EXPECT_EQ(readback.placements().front().before, final_cells);
  // The controls can wrap as the pane and font change.
  auto click = [&](const char* label) {
    frame(false);
    click_point = Peer::PlanControl(label);
    frame(false);
    frame(true);
    return frame(false);
  };
  EXPECT_EQ(click("Original map"), 0);
  EXPECT_FALSE(editor.CanUndo());
  EXPECT_FALSE(editor.Undo().ok());
  EXPECT_EQ(grid, original);
  EXPECT_GT(click("Original map"), 12);
  ASSERT_TRUE(editor.CanUndo());
  EXPECT_EQ(editor.GetUndoDescription(), "sketch edit");
  click("Undo sketch");
  ASSERT_TRUE(readback.Load(root, core::ProposalQueueDirectory(project)).ok());
  ASSERT_EQ(readback.placements().size(), 1u);
  EXPECT_EQ(readback.placements().front().x, 11);
  EXPECT_EQ(readback.placements().front().before, middle_cells);
  ASSERT_TRUE(editor.CanRedo());
  EXPECT_EQ(editor.GetRedoDescription(), "sketch edit");
  // A rejected selection cannot leave planning. A verified terrain pick
  // must hand back the map, without executing either history or the plan.
  std::string arm_error;
  EXPECT_FALSE(editor.SetVerifiedFormationBrush(TileBrush{}, 0, 0, &arm_error));
  ASSERT_TRUE(editor.PlanningArt());
  const auto paused_revision = readback.revision();
  const TileBrush stamp_for_map{2, 1, {1, 2}};
  ASSERT_TRUE(editor.SetVerifiedFormationBrush(stamp_for_map, 0, 0, &arm_error))
      << arm_error;
  ASSERT_FALSE(editor.PlanningArt());
  ASSERT_TRUE(editor.verified_formation_active());
  const auto armed_id = editor.tile_painting()->selection_id();
  ASSERT_NE(armed_id, 0u);
  EXPECT_EQ(editor.GetUndoDescription(), terrain);
  EXPECT_FALSE(editor.CanRedo());
  EXPECT_EQ(frame(false), 0);
  EXPECT_EQ(grid, original);
  ASSERT_TRUE(readback.CheckSaved(paused_revision).ok());
  EXPECT_GT(click("Plan Art"), 0);
  ASSERT_TRUE(editor.PlanningArt());
  ASSERT_TRUE(editor.verified_formation_active());
  EXPECT_EQ(editor.tile_painting()->selection_id(), armed_id);
  ASSERT_NE(editor.selection_brush(), nullptr);
  EXPECT_EQ(editor.selection_brush()->tile_ids, stamp_for_map.tile_ids);
  EXPECT_EQ(grid, original);
  ASSERT_TRUE(readback.CheckSaved(paused_revision).ok());
  ASSERT_TRUE(editor.CanRedo());
  EXPECT_EQ(editor.GetRedoDescription(), "sketch edit");
  editor.ClearSelectionBrush();
  click("Redo sketch");
  ASSERT_TRUE(readback.Load(root, core::ProposalQueueDirectory(project)).ok());
  ASSERT_EQ(readback.placements().size(), 1u);
  EXPECT_EQ(readback.placements().front().x, 12);
  EXPECT_EQ(readback.placements().front().id, first.id);
  ASSERT_NO_FATAL_FAILURE(verify_final());
  if (retain) {
    ASSERT_TRUE(fs::copy_file(saved, retain));
  }
  // Exercise the editor commands independently of the buttons. Keep
  // the original five-revision receipt for the cold reader above.
  ASSERT_TRUE(editor.Undo().ok());
  ASSERT_TRUE(readback.Load(root, queue).ok());
  ASSERT_EQ(readback.placements().size(), 1u);
  EXPECT_EQ(readback.placements().front().before, middle_cells);
  ASSERT_TRUE(editor.Redo().ok());
  ASSERT_TRUE(readback.Load(root, queue).ok());
  ASSERT_EQ(readback.placements().size(), 1u);
  EXPECT_EQ(readback.placements().front().before, final_cells);
  EXPECT_EQ(editor.undo_manager().UndoStackSize(), 1u);
  EXPECT_EQ(grid, original);
  control.Check(editor, false);
  // Use the same disposable host for the independent Plan Art window. This
  // exercises the pinned return-to-terrain header and scrolled catalog child
  // without opening any workspace windows.
  const auto previous_scale = ImGui::GetStyle().FontScaleMain;
  ImGui::GetStyle().FontScaleMain = 1.15f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
  float body_scroll = 0.f;
  const auto plan_window = [&](float width, ImVec2 mouse, bool down,
                               bool scroll) {
    registry.Clear();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({width, 480});
    ImGui::Begin("Plan tools", nullptr, ImGuiWindowFlags_NoDecoration);
    Peer::PlanWindow(editor);
    body_scroll = 0.f;
    auto& children = ImGui::GetCurrentWindow()->DC.ChildWindows;
    const bool showing = !children.empty();
    if (showing) {
      auto* body = children.front();
      body_scroll = body->Scroll.y;
      if (scroll) {
        EXPECT_GT(body->ScrollMax.y, 0.f);
        ImGui::SetScrollY(body, body->ScrollMax.y);
      }
    }
    ImGui::End();
    ImGui::Render();
    return showing;
  };
  for (float width : {320.f, 900.f}) {
    SCOPED_TRACE(width);
    ASSERT_TRUE(Peer::Planning(editor));
    ASSERT_TRUE(plan_window(width, {0, 0}, false, false));
    ASSERT_TRUE(plan_window(width, {0, 0}, false, true));
    const auto back = Peer::PlanControl("Return to Terrain");
    ASSERT_TRUE(plan_window(width, back, false, false));
    EXPECT_GT(body_scroll, 0.f);
    EXPECT_FLOAT_EQ(Peer::PlanControl("Return to Terrain").y, back.y);
    ASSERT_TRUE(plan_window(width, back, true, false));
    EXPECT_FALSE(plan_window(width, back, false, false));
    EXPECT_FALSE(Peer::Planning(editor));
    EXPECT_FALSE(Peer::PlacementOpen(editor));
    EXPECT_TRUE(readback.CheckSaved(readback.revision()).ok());
    EXPECT_EQ(editor.GetUndoDescription(), terrain);
    EXPECT_EQ(grid, original);
    control.Check(editor, false);
    // Next frame renders the paused header with "Resume Plan Art".
    EXPECT_FALSE(plan_window(width, {0, 0}, false, false));
    const auto resume = Peer::PlanControl("Resume Plan Art");
    EXPECT_FALSE(plan_window(width, resume, false, false));
    EXPECT_FALSE(plan_window(width, resume, true, false));
    ASSERT_TRUE(plan_window(width, resume, false, false));
    EXPECT_TRUE(Peer::Planning(editor));
    EXPECT_EQ(editor.GetUndoDescription(), "sketch edit");
    EXPECT_EQ(editor.undo_manager().UndoStackSize(), 1u);
    EXPECT_EQ(grid, original);
    control.Check(editor, false);
  }
  ImGui::GetStyle().FontScaleMain = previous_scale;
  click_point = {22, 18};
  frame(false);
  frame(true);
  frame(false);
  ASSERT_FALSE(Peer::Planning(editor));
  EXPECT_TRUE(editor.CanUndo());
  EXPECT_EQ(editor.GetUndoDescription(), terrain);
  frame(true);
  ASSERT_GT(frame(false), 12);
  ASSERT_TRUE(Peer::Planning(editor));
  EXPECT_EQ(grid, original);
  EXPECT_FALSE(editor.HasPendingProjectDraftChanges());
  project.filepath = (root / "another" / "project.yaze").string();
  // Before the next frame the old sketch is still present.
  EXPECT_FALSE(editor.CanUndo());
  ASSERT_FALSE(editor.Undo().ok());
  EXPECT_EQ(editor.undo_manager().UndoStackSize(), 1u);
  EXPECT_EQ(frame(false), 0);
  EXPECT_FALSE(Peer::Planning(editor));
  EXPECT_EQ(model.GetMapTiles(0), original);
  EXPECT_EQ(model.GetMapTiles(1), initial_dark);
  EXPECT_EQ(model.GetMapTiles(2), initial_special);
  control.Check(editor);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionLeavesValidSelectionUntouched) {
  int current_world = 1;
  int current_map = 0x40;

  EXPECT_FALSE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 1);
  EXPECT_EQ(current_map, 0x40);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionClampsNegativeMapToWorldStart) {
  int current_world = 1;
  int current_map = -7;

  EXPECT_TRUE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 1);
  EXPECT_EQ(current_map, 0x40);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionClampsOversizedMapIntoValidWorld) {
  int current_world = 4;
  int current_map = 0x103;

  EXPECT_TRUE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 2);
  EXPECT_EQ(current_map, 0x80);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionClampsSpecialTailToLoadedSpecialMap) {
  int current_world = 2;
  int current_map = 0xBF;

  EXPECT_TRUE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 2);
  EXPECT_EQ(current_map, 0x80);
}

TEST(OverworldEditorStateTest, NormalizeMapSelectionRealignsWorldToValidMap) {
  int current_world = 0;
  int current_map = 0x81;

  EXPECT_TRUE(
      OverworldEditor::NormalizeMapSelection(current_world, current_map));
  EXPECT_EQ(current_world, 2);
  EXPECT_EQ(current_map, 0x81);
}

TEST(OverworldEditorStateTest,
     NormalizeMapSelectionKeepsProjectTerrainInSpecialWorld) {
  for (int map_id : {0xA0, 0xBF}) {
    int current_world = 0;
    int current_map = map_id;
    EXPECT_TRUE(OverworldEditor::NormalizeMapSelection(current_world,
                                                       current_map, 192));
    EXPECT_EQ(current_world, 2);
    EXPECT_EQ(current_map, map_id);
    EXPECT_FALSE(OverworldEditor::NormalizeMapSelection(current_world,
                                                        current_map, 192));
  }
}

TEST(OverworldEditorStateTest, ProjectPathAloneDoesNotExposeTerrainMaps) {
  project::YazeProject project;
  project.lyra_terrain_file = "missing.lyra-terrain.json";
  EditorDependencies deps;
  deps.project = &project;
  OverworldEditor editor(nullptr, deps);
  EXPECT_EQ(editor.DisplayedMapCount(), 160);
  EXPECT_FALSE(editor.IsProjectTerrainMap(0xA0));
  EXPECT_FALSE(editor.IsProjectTerrainMap(0xBF));
}

TEST(OverworldEditorStateTest, NullRomSaveReturnsFailedPrecondition) {
  OverworldEditor editor(nullptr);

  const auto status = editor.Save();

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
}

TEST(OverworldEditorStateTest, FailedPreviewRefreshPreservesPageOverrides) {
  using Peer = OverworldEditorStateTestPeer;
  OverworldEditor editor(nullptr);
  auto& world = Peer::World(editor);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(world, 192);
  zelda3::OverworldModelTestPeer::SetLoaded(world);
  for (int i = 0; i < 192; ++i) {
    world.mutable_overworld_map(i)->SetParent(i);
  }
  world.mutable_overworld_map(0x82)->SetParent(0x81);
  world.mutable_overworld_map(0x89)->SetParent(0x81);
  world.mutable_overworld_map(0x8A)->SetParent(0x81);
  zelda3::OverworldGraphicsPreview baseline;
  baseline[0x81][0xC9].fill(9);
  baseline[0x82] = {};  // Explicitly empty, unlike inherited $89.
  baseline[0x8A] = baseline.at(0x81);  // Equal now, still independently keyed.
  baseline[0xA0][0xC9].fill(3);
  Peer::PreviewBaseline(editor) = baseline;
  auto installed = baseline;
  installed[0xA0][0xC9].fill(12);  // Another area's pending preview.
  world.SetGraphicsPreview(installed);
  // A visible inheriting child must refresh when its parent changes.
  Peer::DisableRefreshOnMap(editor, 0x89);

  zelda3::PreviewTile8 stroke{};
  stroke.fill(15);
  EXPECT_FALSE(editor.CommitGraphicsPreviewTile(0x81, 0xCA, stroke).ok());
  EXPECT_FALSE(editor.CommitGraphicsPreviewTile(0x8A, 0xC9, stroke).ok());
  EXPECT_EQ(Peer::PreviewBaseline(editor), baseline);
  EXPECT_EQ(world.graphics_preview(), installed);
  const auto status = editor.CommitGraphicsPreviewTile(0x81, 0xC9, stroke);
  ASSERT_FALSE(status.ok());
  EXPECT_NE(status.message().find("MapRefreshCoordinator"),
            absl::string_view::npos)
      << status;
  EXPECT_EQ(Peer::PreviewBaseline(editor), baseline);
  EXPECT_TRUE(world.overworld_map(0x82)->graphics_preview().empty());
  EXPECT_EQ(world.overworld_map(0x89)->graphics_preview(), baseline.at(0x81));
  EXPECT_EQ(world.overworld_map(0xA0)->graphics_preview(), installed.at(0xA0));
  EXPECT_EQ(world.graphics_preview(), installed);

  // A child with an explicit empty override does not need a blockset refresh.
  Peer::DisableRefreshOnMap(editor, 0x82);
  ASSERT_TRUE(editor.CommitGraphicsPreviewTile(0x81, 0xC9, stroke).ok());
  baseline.at(0x81).at(0xC9) = stroke;
  installed.at(0x81).at(0xC9) = stroke;
  EXPECT_EQ(Peer::PreviewBaseline(editor), baseline);
  EXPECT_EQ(world.graphics_preview(), installed);
  EXPECT_TRUE(world.overworld_map(0x82)->graphics_preview().empty());
  EXPECT_EQ(world.overworld_map(0x89)->graphics_preview(), baseline.at(0x81));
  EXPECT_EQ(world.overworld_map(0x8A)->graphics_preview(), baseline.at(0x8A));
}

TEST(OverworldEditorStateTest, UnloadedContextSnapshotIsStillInformative) {
  OverworldEditor editor(nullptr);
  const EditorContextSnapshot snapshot = editor.BuildContextSnapshot();
  EXPECT_EQ(snapshot.category, "Overworld");
  EXPECT_EQ(snapshot.title, "Overworld");
  EXPECT_NE(snapshot.subtitle.find("Load a ROM"), std::string::npos);
  EXPECT_TRUE(snapshot.actions.empty());
}

auto EntranceRecordState(const zelda3::OverworldEntrance& value) {
  return std::make_tuple(value.map_id_, value.map_pos_, value.entrance_id_,
                         value.x_, value.y_, value.game_x_, value.game_y_,
                         value.entity_id_, value.entity_type_, value.is_hole_,
                         value.deleted);
}

auto ReturnRecordState(const zelda3::OverworldExit& value) {
  return std::make_tuple(
      value.room_id_, value.map_id_, value.map_pos_, value.x_player_,
      value.y_player_, value.x_scroll_, value.y_scroll_, value.x_camera_,
      value.y_camera_, value.scroll_mod_x_, value.scroll_mod_y_,
      value.door_type_1_, value.door_type_2_, value.x_, value.y_, value.game_x_,
      value.game_y_, value.entity_id_, value.entity_type_, value.is_automatic_,
      value.is_hole_, value.deleted_);
}

class OverworldRecordEditLifecycleTest : public ::testing::Test {
 protected:
  static constexpr size_t kEntranceRow = 5;
  static constexpr size_t kReturnRow = 7;

  void SetUp() override {
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    rom_[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
    rom_[zelda3::kOverworldEntranceExpandedFlagPos] = 0;
    editor_ = std::make_unique<OverworldEditor>(&rom_);
    auto& maps = Maps();
    maps.reserve(192);
    // Synthetic loaded map models establish edit geometry only. This fixture
    // does not admit a runtime writer or load expanded terrain into the ROM.
    for (int i = 0; i < 192; ++i) {
      maps.emplace_back(i, &rom_);
      maps.back().SetAsSmallMap(i);
    }
    auto& entrances = Entrances();
    entrances.reserve(256);
    for (int i = 0; i < 256; ++i) {
      entrances.emplace_back((i % 32) * 16, (i / 32) * 16,
                             static_cast<uint8_t>(i), 0, 0, false);
      entrances.back().entity_id_ = i;
      entrances.back().UpdateMapProperties(0);
    }
    auto& returns = Returns();
    returns.reserve(zelda3::kNumOverworldExits);
    for (int i = 0; i < zelda3::kNumOverworldExits; ++i) {
      returns.emplace_back(i + 1, 0, 0, 0, 0, 48, 32, 0, 0, 1, 2, 0x1234,
                           0x5678);
      returns.back().entity_id_ = i;
      returns.back().UpdateMapProperties(0, &editor_->overworld());
    }
    rom_.set_dirty(false);
  }

  std::vector<zelda3::OverworldMap>& Maps() {
    return const_cast<std::vector<zelda3::OverworldMap>&>(
        editor_->overworld().overworld_maps());
  }
  std::vector<zelda3::OverworldEntrance>& Entrances() {
    return *editor_->overworld().mutable_entrances();
  }
  std::vector<zelda3::OverworldExit>& Returns() {
    return *editor_->overworld().mutable_exits();
  }
  zelda3::OverworldEntrance MovedEntrance() {
    auto value = Entrances()[kEntranceRow];
    value.map_id_ = 0xB0;
    value.x_ = 21 * 16;
    value.y_ = 6 * 512 + 9 * 16;
    value.entrance_id_ = 0x0B;
    return value;
  }
  zelda3::OverworldExit MovedReturn() {
    auto value = Returns()[kReturnRow];
    value.room_id_ = 0x83;
    value.map_id_ = 0xB0;
    value.x_ = 22 * 16;
    value.y_ = 6 * 512 + 11 * 16;
    return value;
  }

  Rom rom_;
  std::unique_ptr<OverworldEditor> editor_;
};

TEST_F(OverworldRecordEditLifecycleTest,
       ItemDragWithOpenListCannotRetargetOrDeleteStackedNeighbor) {
  auto& rows = *editor_->overworld().mutable_all_items();
  rows.clear();
  rows.emplace_back(3, 0, 64, 64, false);
  rows.emplace_back(3, 0, 64, 64, false);
  OverworldCanvasRenderer canvas(editor_.get());
  OverworldEditorStateTestPeer::StartItemDrag(*editor_, rows.back());
  rows.back().set_x(576);
  rows.back().UpdateMapProperties(1, &editor_->overworld());
  ASSERT_EQ(rows.back().room_map_id_, 1);
  EXPECT_EQ(editor_->GetSelectedItem(), nullptr);
  EXPECT_FALSE(editor_->DeleteSelectedItem());
  EXPECT_FALSE(editor_->DuplicateSelectedItem());
  EXPECT_FALSE(editor_->NudgeSelectedItem(16, 0));
  EXPECT_FALSE(editor_->Undo().ok());
  EXPECT_FALSE(editor_->Redo().ok());
  ASSERT_EQ(rows.size(), 2u);
  canvas.AbortStuckEntityDrag();
  EXPECT_EQ(editor_->GetSelectedItem(), &rows.back());
  EXPECT_EQ(rows.back().room_map_id_, 0);
  EXPECT_EQ(rows.back().x_, 64);
  EXPECT_EQ(rows.back().game_x_, 4);
  EXPECT_FALSE(editor_->CanUndo());
}

TEST_F(OverworldRecordEditLifecycleTest,
       CastleDoorAlignmentOnlyMovesTheAnimation) {
  for (const auto& [slot, room, original, x, y, expected] :
       {std::tuple{13, 0x59, 0x8AB6, 27, 9, 0x84B6},
        std::tuple{8, 0x56, 0x8692, 9, 4, 0x8212}}) {
    auto& row = Returns()[slot];
    row.room_id_ = room;
    row.door_type_1_ = 0;
    row.door_type_2_ = original;
    const auto before = ReturnRecordState(row);
    auto aligned = PlanExitDoorDraw(row, x, y, 31, 31);
    ASSERT_TRUE(aligned.ok()) << aligned.status();
    auto after = row;
    after.door_type_2_ = expected;
    ASSERT_TRUE(editor_->ApplyExitEdit(&row, *aligned).ok());
    EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(after));
    ASSERT_TRUE(editor_->Undo().ok());
    EXPECT_EQ(ReturnRecordState(row), before);
  }
}

TEST_F(OverworldRecordEditLifecycleTest,
       DoorDrawingFromCanvasMenuMovesTwiceAndPreservesSpawn) {
  struct RestoreContext {
    Editor* previous_editor =
        ContentRegistry::Context::editor_window_context("Overworld");
    ImGuiContext* previous_gui = ImGui::GetCurrentContext();
    ImGuiContext* test_gui = ImGui::CreateContext();
    ~RestoreContext() {
      ContentRegistry::Context::SetEditorWindowContext("Overworld",
                                                       previous_editor);
      gui::WidgetIdRegistry::Instance().Clear();
      ImGui::DestroyContext(test_gui);
      ImGui::SetCurrentContext(previous_gui);
    }
  } context;
  ImGui::SetCurrentContext(context.test_gui);
  ContentRegistry::Context::SetEditorWindowContext("Overworld", editor_.get());
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigInputTrickleEventQueue = false;
  io.DisplaySize = ImVec2(1512, 982);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  OverworldEntityWorkbench workbench;
  auto& row = Returns()[kReturnRow];
  row.x_camera_ = 0x129;
  row.y_camera_ = 0x132;
  row.map_pos_ = 0x178;
  zelda3::EncodeExitDoorOverlay(zelda3::ExitDoorOverlayStyle::kWooden, 6, 7,
                                &row.door_type_1_, &row.door_type_2_);
  const auto original = row;
  const auto neighbor = ReturnRecordState(Returns()[kReturnRow + 1]);
  const auto bytes = rom_.vector();
  const auto right = PlanExitDoorDraw(row, 7, 7, 31, 31);
  const auto down = PlanExitDoorDraw(row, 7, 8, 31, 31);
  ASSERT_TRUE(right.ok() && down.ok());
  auto frame = [&](zelda3::GameEntity* target = nullptr) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10));
    ImGui::SetNextWindowSize(ImVec2(1450, 940));
    ImGui::Begin("Overworld canvas", nullptr, ImGuiWindowFlags_NoSavedSettings);
    if (target)
      workbench.OpenContextMenuFor(std::vector<zelda3::GameEntity*>{target});
    workbench.DrawPopups();
    ImGui::End();
    ImGui::Render();
  };
  auto click = [&](const char* label) {
    const auto key = gui::WidgetIdRegistry::NormalizeLabel(label);
    std::optional<gui::WidgetIdRegistry::WidgetInfo> widget;
    for (const auto& [path, info] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (info.label == key) {
        widget = info;
        break;
      }
    }
    ASSERT_TRUE(widget && widget->visible && widget->enabled &&
                widget->bounds.valid)
        << label;
    const auto& box = widget->bounds;
    io.AddMousePosEvent((box.min_x + box.max_x) / 2,
                        (box.min_y + box.max_y) / 2);
    frame();
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
    frame();
  };
  io.AddMousePosEvent(180, 200);
  frame();
  frame(&row);
  frame();
  frame();
  ASSERT_NO_FATAL_FAILURE(click("ExitDoorDrawing"));
  ASSERT_NO_FATAL_FAILURE(click("Right"));
  ASSERT_EQ(ReturnRecordState(row), ReturnRecordState(*right));
  ASSERT_NO_FATAL_FAILURE(click("Down"));
  ASSERT_EQ(ReturnRecordState(row), ReturnRecordState(*down));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*right));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(original));
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*down));
  EXPECT_EQ(ReturnRecordState(Returns()[kReturnRow + 1]), neighbor);

  // Dismiss both popup levels, then use a door whose ID differs from its row.
  io.AddMousePosEvent(40, 40);
  frame();
  io.AddMouseButtonEvent(0, true);
  frame();
  io.AddMouseButtonEvent(0, false);
  frame();
  auto& entrance = Entrances()[kEntranceRow];
  entrance.entrance_id_ = 0x0B;
  io.AddMousePosEvent(250, 230);
  frame(&entrance);
  frame();
  frame();
  ASSERT_NO_FATAL_FAILURE(click("EntranceInteriorCamera"));
  EXPECT_EQ(editor_->jump_to_entrance_, 0x0B);
  EXPECT_EQ(editor_->jump_to_tab_, -1);
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*down));
  EXPECT_EQ(rom_.vector(), bytes);
}

TEST_F(OverworldRecordEditLifecycleTest,
       DoorDrawingTwoMovesUndoRedoAndReloadKeepTheReturn) {
  using Style = zelda3::ExitDoorOverlayStyle;
  auto& row = Returns()[kReturnRow];
  row.x_camera_ = 0x129;
  row.y_camera_ = 0x132;
  row.map_pos_ = 0x178;
  zelda3::EncodeExitDoorOverlay(Style::kWooden, 6, 31, &row.door_type_1_,
                                &row.door_type_2_);
  const auto original = row;
  const auto neighbor = ReturnRecordState(Returns()[kReturnRow + 1]);
  ASSERT_TRUE(zelda3::SaveExits(&rom_, Returns()).ok());
  const auto initial = rom_.vector();
  const auto& world = editor_->overworld();
  EXPECT_FALSE(PlanExitDoorStyle(row, Style::kPalace, 6, 31, 31, 31).ok());
  EXPECT_FALSE(PlanExitDoorAtPixel(row, Style::kWooden, 496, 48, world).ok());
  EXPECT_FALSE(PlanExitDoorAtPixel(row, Style::kWooden, 0, 0, world).ok());
  EXPECT_FALSE(PlanExitDoorAtPixel(row, Style::kPalace, 48, 496, world).ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(original));
  EXPECT_EQ(rom_.vector(), initial);
  auto first = PlanExitDoorAtPixel(row, Style::kPalace, 479, 480, world);
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_TRUE(editor_->ApplyExitEdit(&row, *first).ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*first));
  auto second = PlanExitDoorDraw(row, 29, 30, 31, 31);
  ASSERT_TRUE(second.ok()) << second.status();
  ASSERT_TRUE(editor_->ApplyExitEdit(&row, *second).ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*second));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*first));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(original));
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(ReturnRecordState(row), ReturnRecordState(*second));
  EXPECT_EQ(ReturnRecordState(Returns()[kReturnRow + 1]), neighbor);
  ASSERT_TRUE(zelda3::SaveExits(&rom_, Returns()).ok());
  // Construct expected bytes independently of the overlay encoder.
  auto expected = initial;
  const auto write = [&](int base, uint16_t word) {
    expected.at(base + 2 * kReturnRow) = word & 0xFF;
    expected.at(base + 2 * kReturnRow + 1) = word >> 8;
  };
  write(zelda3::OWExitDoorType1, 0);
  write(zelda3::OWExitDoorType2, 0x8000 | ((30 * 64 + 29) << 1));
  ASSERT_EQ(rom_.vector(), expected);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  auto loaded = zelda3::LoadExits(&reopened);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  const auto& saved = loaded->at(kReturnRow);
  EXPECT_EQ(saved.room_id_, original.room_id_);
  EXPECT_EQ(saved.map_pos_, original.map_pos_);
  EXPECT_EQ(saved.x_player_, original.x_player_);
  EXPECT_EQ(saved.y_player_, original.y_player_);
  EXPECT_EQ(saved.x_camera_, original.x_camera_);
  EXPECT_EQ(saved.y_camera_, original.y_camera_);
  const auto overlay = zelda3::DecodeExitDoorOverlay(saved);
  EXPECT_EQ(overlay.style, Style::kPalace);
  EXPECT_EQ(overlay.local_tile_x, 29);
  EXPECT_EQ(overlay.local_tile_y, 30);
}

TEST_F(OverworldRecordEditLifecycleTest,
       UnchangedLoadedReturnAndRoomOnlyEditPreserveRetainedCamera) {
  auto& value = Returns()[kReturnRow];
  value.map_id_ = 0x12;
  value.x_ = value.x_player_ = 1032;
  value.y_ = value.y_player_ = 1048;
  value.game_x_ = 0;
  value.game_y_ = 1;
  value.x_scroll_ = 1000;
  value.y_scroll_ = 1010;
  value.x_camera_ = 1222;
  value.y_camera_ = 1111;
  value.map_pos_ = 0x1357;
  value.is_automatic_ = true;  // Loaded records do not persist this preference.
  const auto before = ReturnRecordState(value);
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, value).ok());
  EXPECT_EQ(ReturnRecordState(value), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_FALSE(editor_->CanUndo());

  auto draft = value;
  draft.room_id_ = 0x83;
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, draft).ok());
  EXPECT_EQ(value.room_id_, 0x83);
  EXPECT_EQ(value.x_scroll_, 1000);
  EXPECT_EQ(value.y_scroll_, 1010);
  EXPECT_EQ(value.x_camera_, 1222);
  EXPECT_EQ(value.y_camera_, 1111);
  EXPECT_EQ(value.map_pos_, 0x1357);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(value), before);
}

TEST_F(OverworldRecordEditLifecycleTest,
       MovedEntranceDerivesSavedPositionAndHasOneUndoStep) {
  auto& value = Entrances()[kEntranceRow];
  const auto before = EntranceRecordState(value);
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&value, MovedEntrance()).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(value.map_id_, 0xB0);
  EXPECT_EQ(value.entrance_id_, 0x0B);
  EXPECT_EQ(value.game_x_, 21);
  EXPECT_EQ(value.game_y_, 9);
  EXPECT_EQ(value.map_pos_, ((9 * 64) + 21) * 2);
  const auto after = EntranceRecordState(value);

  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&value, value).ok());
  EXPECT_FALSE(rom_.dirty());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(EntranceRecordState(value), before);
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(EntranceRecordState(value), after);
  EXPECT_EQ(editor_->Redo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       RectangularParentEditsPreserveWideRightAndTallBottomCoordinates) {
  struct Destination {
    bool wide;
    int x;
    int y;
    int game_x;
    int game_y;
    int entrance_position;
    int scroll_x;
    int scroll_y;
    int camera_x;
    int camera_y;
    int return_vram;
  };
  const Destination destinations[] = {
      {true, 528, 3232, 33, 10, 0x0542, 408, 3152, 535, 3263, 0x02B2},
      {false, 160, 3648, 10, 36, 0x1214, 40, 3568, 167, 3679, 0x0F84}};
  for (const auto& destination : destinations) {
    SCOPED_TRACE(destination.wide ? "wide right" : "tall bottom");
    Maps()[0xB0].SetAsSmallMap(0xB0);
    Maps()[0xB1].SetAsSmallMap(0xB1);
    Maps()[0xB8].SetAsSmallMap(0xB8);
    if (destination.wide) {
      Maps()[0xB0].SetAsWideMap(0xB0, 0);
      Maps()[0xB1].SetAsWideMap(0xB0, 1);
    } else {
      Maps()[0xB0].SetAsTallMap(0xB0, 0);
      Maps()[0xB8].SetAsTallMap(0xB0, 2);
    }
    auto& entrance = Entrances()[kEntranceRow];
    auto& returning = Returns()[kReturnRow];
    const auto entrance_before = EntranceRecordState(entrance);
    const auto return_before = ReturnRecordState(returning);
    auto entrance_draft = MovedEntrance();
    entrance_draft.x_ = destination.x;
    entrance_draft.y_ = destination.y;
    auto return_draft = MovedReturn();
    return_draft.x_ = destination.x;
    return_draft.y_ = destination.y;
    ASSERT_TRUE(editor_->ApplyEntranceEdit(&entrance, entrance_draft).ok());
    ASSERT_TRUE(editor_->ApplyExitEdit(&returning, return_draft).ok());
    EXPECT_TRUE(rom_.dirty());
    EXPECT_EQ(entrance.map_id_, 0xB0);
    EXPECT_EQ(entrance.game_x_, destination.game_x);
    EXPECT_EQ(entrance.game_y_, destination.game_y);
    EXPECT_EQ(entrance.map_pos_, destination.entrance_position);
    EXPECT_EQ(returning.map_id_, 0xB0);
    EXPECT_EQ(returning.x_player_, destination.x);
    EXPECT_EQ(returning.y_player_, destination.y);
    EXPECT_EQ(returning.game_x_, destination.game_x);
    EXPECT_EQ(returning.game_y_, destination.game_y);
    EXPECT_EQ(returning.x_scroll_, destination.scroll_x);
    EXPECT_EQ(returning.y_scroll_, destination.scroll_y);
    EXPECT_EQ(returning.x_camera_, destination.camera_x);
    EXPECT_EQ(returning.y_camera_, destination.camera_y);
    EXPECT_EQ(returning.map_pos_, destination.return_vram);
    ASSERT_TRUE(editor_->Undo().ok());
    ASSERT_TRUE(editor_->Undo().ok());
    EXPECT_EQ(EntranceRecordState(entrance), entrance_before);
    EXPECT_EQ(ReturnRecordState(returning), return_before);
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
    rom_.set_dirty(false);
  }
}

TEST_F(OverworldRecordEditLifecycleTest,
       RectangularEditsRejectChildSelectionAndForeignPhysicalPage) {
  auto& entrance = Entrances()[kEntranceRow];
  auto& returning = Returns()[kReturnRow];
  const auto entrance_before = EntranceRecordState(entrance);
  const auto return_before = ReturnRecordState(returning);
  for (bool wide : {true, false}) {
    SCOPED_TRACE(wide ? "wide right" : "tall bottom");
    const int child = wide ? 0xB1 : 0xB8;
    if (wide) {
      Maps()[0xB0].SetAsWideMap(0xB0, 0);
      Maps()[child].SetAsWideMap(0xB0, 1);
    } else {
      Maps()[0xB0].SetAsTallMap(0xB0, 0);
      Maps()[child].SetAsTallMap(0xB0, 2);
    }
    auto entrance_draft = MovedEntrance();
    auto return_draft = MovedReturn();
    entrance_draft.x_ = return_draft.x_ = wide ? 528 : 160;
    entrance_draft.y_ = return_draft.y_ = wide ? 3232 : 3648;
    entrance_draft.map_id_ = return_draft.map_id_ = child;
    EXPECT_FALSE(editor_->ApplyEntranceEdit(&entrance, entrance_draft).ok());
    EXPECT_FALSE(editor_->ApplyExitEdit(&returning, return_draft).ok());
    EXPECT_EQ(EntranceRecordState(entrance), entrance_before);
    EXPECT_EQ(ReturnRecordState(returning), return_before);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);

    // The parent still has rectangular geometry, but the physical page now
    // belongs to another root. Geometry alone cannot grant page ownership.
    Maps()[child].SetAsSmallMap(child);
    entrance_draft.map_id_ = return_draft.map_id_ = 0xB0;
    EXPECT_FALSE(editor_->ApplyEntranceEdit(&entrance, entrance_draft).ok());
    EXPECT_FALSE(editor_->ApplyExitEdit(&returning, return_draft).ok());
    EXPECT_EQ(EntranceRecordState(entrance), entrance_before);
    EXPECT_EQ(ReturnRecordState(returning), return_before);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  }
}

TEST_F(OverworldRecordEditLifecycleTest,
       LegacyHoleRejectsTopRowsAndBoundaryPositionSurvivesReload) {
  rom_[zelda3::kOverworldEntranceExpandedFlagPos] = 0xB8;
  auto& holes = *editor_->overworld().mutable_holes();
  holes.reserve(zelda3::kNumOverworldHoles);
  for (int i = 0; i < zelda3::kNumOverworldHoles; ++i) {
    holes.emplace_back(i * 16, 256, static_cast<uint8_t>(i), 0, 0, true);
    holes.back().entity_id_ = i;
    holes.back().UpdateMapProperties(0);
  }
  auto& hole = holes.front();
  const auto before = EntranceRecordState(hole);
  auto draft = hole;
  draft.x_ = 16;
  draft.y_ = 16;
  EXPECT_FALSE(editor_->ApplyEntranceEdit(&hole, draft).ok());
  EXPECT_EQ(EntranceRecordState(hole), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);

  draft.y_ = 128;
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&hole, draft).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(hole.game_x_, 1);
  EXPECT_EQ(hole.game_y_, 8);
  EXPECT_EQ(hole.map_pos_, 0x0402);
  const auto after = EntranceRecordState(hole);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(EntranceRecordState(hole), before);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(EntranceRecordState(hole), after);
  ASSERT_TRUE(zelda3::SaveHoles(&rom_, holes).ok());
  const auto stored_position = rom_.ReadWord(zelda3::kOverworldHolePos);
  ASSERT_TRUE(stored_position.ok()) << stored_position.status();
  EXPECT_EQ(*stored_position, 0x0002);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  const auto reloaded = zelda3::LoadHoles(&reopened);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  ASSERT_EQ(reloaded->size(), zelda3::kNumOverworldHoles);
  EXPECT_EQ(reloaded->front().map_id_, 0);
  EXPECT_EQ(reloaded->front().x_, 16);
  EXPECT_EQ(reloaded->front().y_, 128);
  EXPECT_EQ(reloaded->front().map_pos_, 0x0402);
  EXPECT_TRUE(reloaded->front().is_hole_);
  EXPECT_EQ(reloaded->at(1).map_pos_, holes[1].map_pos_);
}

TEST_F(OverworldRecordEditLifecycleTest,
       ExpandedEntranceHoleAllowsPositionAboveLegacyBoundary) {
  auto& hole = Entrances()[kEntranceRow];
  hole.is_hole_ = true;
  auto draft = hole;
  draft.x_ = 16;
  draft.y_ = 16;
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&hole, draft).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(hole.game_x_, 1);
  EXPECT_EQ(hole.game_y_, 1);
  EXPECT_EQ(hole.map_pos_, 0x0082);
}

TEST_F(OverworldRecordEditLifecycleTest,
       MovedReturnDerivesPlayerCameraAndVramWithExactUndoRedo) {
  auto& value = Returns()[kReturnRow];
  const auto before = ReturnRecordState(value);
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, MovedReturn()).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(value.map_id_, 0xB0);
  EXPECT_EQ(value.room_id_, 0x83);
  EXPECT_EQ(value.x_player_, 352);
  EXPECT_EQ(value.y_player_, 3248);
  EXPECT_EQ(value.game_x_, 22);
  EXPECT_EQ(value.game_y_, 11);
  EXPECT_EQ(value.x_scroll_, 232);
  EXPECT_EQ(value.y_scroll_, 3168);
  EXPECT_EQ(value.x_camera_, 359);
  EXPECT_EQ(value.y_camera_, 3279);
  EXPECT_EQ(value.map_pos_, 0x031C);
  const auto after = ReturnRecordState(value);

  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, value).ok());
  EXPECT_FALSE(rom_.dirty());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(value), before);
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(ReturnRecordState(value), after);
  EXPECT_EQ(editor_->Redo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       ManualReturnPreservesAuthoredCameraScrollAndOtherSavedFields) {
  auto& value = Returns()[kReturnRow];
  const auto before = ReturnRecordState(value);
  auto draft = MovedReturn();
  draft.is_automatic_ = false;
  draft.x_camera_ = 0x017F;
  draft.y_camera_ = 0x0CFF;
  draft.x_scroll_ = 0x0080;
  draft.y_scroll_ = 0x0C20;
  draft.scroll_mod_x_ = 0x12;
  draft.scroll_mod_y_ = 0x34;
  draft.door_type_1_ = 0x4567;
  draft.door_type_2_ = 0x89AB;
  ASSERT_TRUE(editor_->ApplyExitEdit(&value, draft).ok());
  EXPECT_EQ(value.x_player_, draft.x_);
  EXPECT_EQ(value.y_player_, draft.y_);
  EXPECT_EQ(value.x_camera_, draft.x_camera_);
  EXPECT_EQ(value.y_camera_, draft.y_camera_);
  EXPECT_EQ(value.x_scroll_, draft.x_scroll_);
  EXPECT_EQ(value.y_scroll_, draft.y_scroll_);
  EXPECT_EQ(value.map_pos_, 0x0110);
  const auto after = ReturnRecordState(value);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(value), before);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(ReturnRecordState(value), after);
}

TEST_F(OverworldRecordEditLifecycleTest,
       InvalidEntranceEditsLeaveRecordHistoryAndDirtyStateUnchanged) {
  auto& value = Entrances()[kEntranceRow];
  const auto before = EntranceRecordState(value);
  std::vector<zelda3::OverworldEntrance> drafts;
  auto draft = MovedEntrance();
  draft.x_ = -16;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.x_ = 512;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.y_ = 4096;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.x_ += 1;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.map_id_ = 0xC0;
  drafts.push_back(draft);
  draft = MovedEntrance();
  draft.is_hole_ = true;
  drafts.push_back(draft);
  for (size_t i = 0; i < drafts.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_FALSE(editor_->ApplyEntranceEdit(&value, drafts[i]).ok());
    EXPECT_EQ(EntranceRecordState(value), before);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  }
  auto foreign = value;
  EXPECT_EQ(editor_->ApplyEntranceEdit(&foreign, MovedEntrance()).code(),
            absl::StatusCode::kNotFound);
  Maps().erase(Maps().begin() + 0xB0, Maps().end());
  EXPECT_FALSE(editor_->ApplyEntranceEdit(&value, MovedEntrance()).ok());
  EXPECT_EQ(EntranceRecordState(value), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       InvalidReturnEditsLeaveRecordHistoryAndDirtyStateUnchanged) {
  auto& value = Returns()[kReturnRow];
  const auto before = ReturnRecordState(value);
  std::vector<zelda3::OverworldExit> drafts;
  auto draft = MovedReturn();
  draft.x_ = -1;
  drafts.push_back(draft);
  draft = MovedReturn();
  draft.x_ = 512;
  drafts.push_back(draft);
  draft = MovedReturn();
  draft.y_ = 4096;
  drafts.push_back(draft);
  draft = MovedReturn();
  draft.map_id_ = 0xC0;
  drafts.push_back(draft);
  draft = MovedReturn();
  draft.is_hole_ = true;
  drafts.push_back(draft);
  for (size_t i = 0; i < drafts.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_FALSE(editor_->ApplyExitEdit(&value, drafts[i]).ok());
    EXPECT_EQ(ReturnRecordState(value), before);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  }
  auto foreign = value;
  EXPECT_EQ(editor_->ApplyExitEdit(&foreign, MovedReturn()).code(),
            absl::StatusCode::kNotFound);
  Maps().erase(Maps().begin() + 0xB0, Maps().end());
  EXPECT_FALSE(editor_->ApplyExitEdit(&value, MovedReturn()).ok());
  EXPECT_EQ(ReturnRecordState(value), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       HigherEntranceMatchBlocksEditUntilThatRowIsDeleted) {
  auto& value = Entrances()[kEntranceRow];
  const auto before = EntranceRecordState(value);
  auto& higher = Entrances()[kEntranceRow + 1];
  higher = MovedEntrance();
  higher.UpdateMapProperties(higher.map_id_);
  EXPECT_EQ(editor_->ApplyEntranceEdit(&value, MovedEntrance()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(EntranceRecordState(value), before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  higher.deleted = true;
  const auto higher_before = EntranceRecordState(higher);
  ASSERT_TRUE(editor_->ApplyEntranceEdit(&value, MovedEntrance()).ok());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(EntranceRecordState(value), before);
  EXPECT_EQ(EntranceRecordState(higher), higher_before);
}

TEST_F(OverworldRecordEditLifecycleTest,
       HigherReturnRoomMatchBlocksLowerRowButAllowsExplicitWinningRow) {
  auto& lower = Returns()[kReturnRow];
  auto& higher = Returns()[kReturnRow + 1];
  const auto lower_before = ReturnRecordState(lower);
  higher.room_id_ = 0x83;
  const auto higher_before = ReturnRecordState(higher);
  EXPECT_EQ(editor_->ApplyExitEdit(&lower, MovedReturn()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReturnRecordState(lower), lower_before);
  EXPECT_EQ(ReturnRecordState(higher), higher_before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(editor_->ApplyExitEdit(&higher, MovedReturn()).ok());
  EXPECT_EQ(higher.map_id_, 0xB0);
  EXPECT_EQ(higher.room_id_, 0x83);
  EXPECT_EQ(ReturnRecordState(lower), lower_before);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(ReturnRecordState(higher), higher_before);
}

TEST_F(OverworldRecordEditLifecycleTest,
       DeletedHigherReturnRowStillShadowsNativeRoomDispatch) {
  auto& value = Returns()[kReturnRow];
  const auto before = ReturnRecordState(value);
  auto& higher = Returns()[kReturnRow + 1];
  higher.room_id_ = 0x83;
  higher.deleted_ = true;
  const auto higher_before = ReturnRecordState(higher);
  EXPECT_EQ(editor_->ApplyExitEdit(&value, MovedReturn()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(ReturnRecordState(value), before);
  EXPECT_EQ(ReturnRecordState(higher), higher_before);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(OverworldRecordEditLifecycleTest,
       AuthoredReturnDeletionRetiresDispatchAndSurvivesFreshRomReload) {
  auto& lower = Returns()[kReturnRow];
  auto& higher = Returns()[kReturnRow + 1];
  lower.room_id_ = higher.room_id_ = 0x83;
  const auto lower_before = ReturnRecordState(lower);
  const auto before = ReturnRecordState(higher);
  EXPECT_EQ(editor_->ApplyExitEdit(&lower, MovedReturn()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);

  auto draft = higher;
  draft.deleted_ = true;
  ASSERT_TRUE(editor_->ApplyExitEdit(&higher, draft).ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_TRUE(higher.deleted_);
  EXPECT_EQ(higher.room_id_, 0xFFFF);
  EXPECT_EQ(higher.x_player_, 0xFFFF);
  EXPECT_EQ(higher.y_player_, 0xFFFF);
  EXPECT_EQ(ReturnRecordState(lower), lower_before);
  const auto after = ReturnRecordState(higher);

  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->ApplyExitEdit(&higher, higher).ok());
  EXPECT_FALSE(rom_.dirty());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(ReturnRecordState(higher), before);
  EXPECT_EQ(editor_->Undo().code(), absl::StatusCode::kFailedPrecondition);
  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(ReturnRecordState(higher), after);
  EXPECT_EQ(editor_->Redo().code(), absl::StatusCode::kFailedPrecondition);

  ASSERT_TRUE(zelda3::SaveExits(&rom_, Returns()).ok());
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  const auto reloaded = zelda3::LoadExits(&reopened);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  ASSERT_EQ(reloaded->size(), zelda3::kNumOverworldExits);
  const auto& retired = reloaded->at(kReturnRow + 1);
  EXPECT_TRUE(retired.deleted_);
  EXPECT_EQ(retired.room_id_, 0xFFFF);
  EXPECT_EQ(retired.x_player_, 0xFFFF);
  EXPECT_EQ(retired.y_player_, 0xFFFF);
  EXPECT_EQ(retired.map_id_, higher.map_id_);
  EXPECT_EQ(retired.x_camera_, higher.x_camera_);
  EXPECT_EQ(retired.y_camera_, higher.y_camera_);
  EXPECT_EQ(retired.x_scroll_, higher.x_scroll_);
  EXPECT_EQ(retired.y_scroll_, higher.y_scroll_);

  // Native room dispatch scans from the highest row. The serialized retired
  // row must no longer win for room83, even before another edit is applied.
  int winning_row = -1;
  for (size_t i = 0; i < reloaded->size(); ++i) {
    if (reloaded->at(i).room_id_ == 0x83) {
      winning_row = static_cast<int>(i);
    }
  }
  EXPECT_EQ(winning_row, static_cast<int>(kReturnRow));
  Returns() = *reloaded;
  ASSERT_TRUE(
      editor_->ApplyExitEdit(&Returns()[kReturnRow], MovedReturn()).ok());
  EXPECT_EQ(Returns()[kReturnRow].room_id_, 0x83);
  EXPECT_EQ(Returns()[kReturnRow].map_id_, 0xB0);
  EXPECT_EQ(Returns()[kReturnRow + 1].room_id_, 0xFFFF);
}

TEST_F(OverworldRecordEditLifecycleTest,
       MovedEntranceAndReturnSurviveFreshRomRecordReload) {
  ASSERT_TRUE(
      editor_->ApplyEntranceEdit(&Entrances()[kEntranceRow], MovedEntrance())
          .ok());
  ASSERT_TRUE(
      editor_->ApplyExitEdit(&Returns()[kReturnRow], MovedReturn()).ok());
  const auto entrance = Entrances()[kEntranceRow];
  const auto returning = Returns()[kReturnRow];
  const auto entrance_neighbor = Entrances()[kEntranceRow + 1];
  const auto return_neighbor = Returns()[kReturnRow + 1];
  // Exercise the real record serializers and fresh ROM readers. Normal editor
  // Save, disk persistence and runtime route admission have separate fixtures.
  ASSERT_TRUE(zelda3::SaveEntrances(&rom_, Entrances(), true).ok());
  ASSERT_TRUE(zelda3::SaveExits(&rom_, Returns()).ok());
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  const auto entrances = zelda3::LoadEntrances(&reopened);
  const auto returns = zelda3::LoadExits(&reopened);
  ASSERT_TRUE(entrances.ok()) << entrances.status();
  ASSERT_TRUE(returns.ok()) << returns.status();
  ASSERT_EQ(entrances->size(), 256);
  ASSERT_EQ(returns->size(), zelda3::kNumOverworldExits);
  const auto& loaded_entrance = entrances->at(kEntranceRow);
  EXPECT_EQ(loaded_entrance.map_id_, entrance.map_id_);
  EXPECT_EQ(loaded_entrance.map_pos_, entrance.map_pos_);
  EXPECT_EQ(loaded_entrance.entrance_id_, entrance.entrance_id_);
  EXPECT_EQ(loaded_entrance.x_, entrance.x_);
  EXPECT_EQ(loaded_entrance.y_, entrance.y_);
  auto loaded_return = returns->at(kReturnRow);
  // These are editor-only fields, not serialized by the native return table.
  loaded_return.entity_id_ = returning.entity_id_;
  EXPECT_EQ(ReturnRecordState(loaded_return), ReturnRecordState(returning));
  EXPECT_EQ(entrances->at(kEntranceRow + 1).map_pos_,
            entrance_neighbor.map_pos_);
  EXPECT_EQ(entrances->at(kEntranceRow + 1).map_id_, entrance_neighbor.map_id_);
  EXPECT_EQ(returns->at(kReturnRow + 1).room_id_, return_neighbor.room_id_);
  EXPECT_EQ(returns->at(kReturnRow + 1).x_player_, return_neighbor.x_player_);
}

TEST_F(OverworldRecordEditLifecycleTest,
       UnifiedLayoutSupportsToolsItemMutationsAutomationAndCrossWorldUndoRedo) {
  OverworldEditorStateTestPeer::InitEditorPaintingForTest(*editor_);
  EXPECT_EQ(editor_->canvas_layout_mode(),
            OverworldCanvasLayoutMode::kSingleWorld);
  editor_->SetEditingMode(EditingMode::DRAW_TILE);
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::DRAW_TILE);

  // Switching to Unified preserves the active tool mode.
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);
  EXPECT_TRUE(editor_->IsUnifiedCanvas());
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::DRAW_TILE);

  editor_->ToggleBrushTool();
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::MOUSE);
  editor_->ToggleBrushTool();
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::DRAW_TILE);
  editor_->ActivateFillTool();
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMode(*editor_),
            EditingMode::FILL_TILE);

  // Gutter (tile 256, 3 -> px 4096, 48) and empty SE quadrant (300, 300)
  // write nothing and leave rom_.dirty() false.
  EXPECT_FALSE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 256, 3, 7));
  EXPECT_FALSE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 300, 300, 7));
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 256, 3),
            -1);
  EXPECT_FALSE(rom_.dirty());

  // Paint on LW $00 (2,3), DW $40 (2, 258+4), and SW $80 (258+5, 6) in Unified.
  // Never write Fortress maps ($4B, $4C, $53, $54, $9C).
  ASSERT_TRUE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 2, 3, 7));
  ASSERT_TRUE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 2, 262, 9));
  ASSERT_TRUE(
      OverworldEditorStateTestPeer::AutomationSetTile(*editor_, 263, 6, 11));
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 3), 7);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 262),
            9);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 263, 6),
            11);

  // Also test Item duplicate, nudge, and delete in Unified on DW $40.
  editor_->SetEditingMode(EditingMode::MOUSE);
  zelda3::OverworldItem seed_item(0x01, 0x40, 64, 64, false);
  editor_->overworld().mutable_all_items()->push_back(seed_item);
  ASSERT_TRUE(editor_->SelectItemByIdentity(seed_item));
  ASSERT_TRUE(editor_->DuplicateSelectedItem(16, 0));
  ASSERT_TRUE(editor_->NudgeSelectedItem(0, 16));
  EXPECT_EQ(editor_->overworld().all_items().size(), 2u);
  ASSERT_TRUE(editor_->DeleteSelectedItem());
  EXPECT_EQ(editor_->overworld().all_items().size(), 1u);

  // Scroll/switch world away from DW/SW before Undo/Redo: each undo entry
  // carries its own target map/world and restores cleanly in Unified.
  editor_->SwitchToWorld(0);
  EXPECT_EQ(editor_->current_world_id(), 0);

  // Undo item delete -> nudge -> duplicate (3 steps).
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(editor_->overworld().all_items().size(), 2u);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(editor_->overworld().all_items().size(), 1u);

  // Undo SW $80 -> DW $40 -> LW $00 tile writes (3 steps).
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 263, 6),
            0);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 262),
            9);

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 262),
            0);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 3), 7);

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 3), 0);

  // Redo all 3 cross-world tile writes in Unified.
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 3), 7);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 2, 262),
            9);
  EXPECT_EQ(OverworldEditorStateTestPeer::AutomationGetTile(*editor_, 263, 6),
            11);

  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_FALSE(editor_->IsUnifiedCanvas());
}

TEST_F(OverworldRecordEditLifecycleTest,
       UnifiedGutterPlaceAndPasteReportNoMapUnderCursorToast) {
  {
    ToastManager toasts;
    EditorDependencies deps;
    deps.toast_manager = &toasts;
    OverworldEditor editor(&rom_, deps);
    OverworldEditorStateTestPeer::InitEditorPaintingForTest(editor);
    editor.SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);

    const auto status = OverworldEditorStateTestPeer::PlaceBrushAt(
        editor, TileBrush{1, 1, {3}}, 256, 0);
    EXPECT_TRUE(status.ok()) << status;
    EXPECT_FALSE(rom_.dirty());
    ASSERT_EQ(toasts.pending_count(), 1u);
    const Toast* toast = toasts.GetPendingToast(0);
    ASSERT_NE(toast, nullptr);
    EXPECT_EQ(toast->message, "No map under cursor");
    EXPECT_EQ(toast->type, ToastType::kInfo);
  }

  {
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800, 600);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    ToastManager paste_toasts;
    SharedClipboard clipboard;
    clipboard.overworld_width = 1;
    clipboard.overworld_height = 1;
    clipboard.overworld_tile16_ids = {3};
    clipboard.has_overworld_tile16 = true;
    EditorDependencies deps;
    deps.toast_manager = &paste_toasts;
    deps.shared_clipboard = &clipboard;
    OverworldEditor editor(&rom_, deps);
    OverworldEditorStateTestPeer::InitEditorPaintingForTest(editor);
    editor.SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);

    auto& canvas = editor.ow_map_canvas();
    canvas.SetCanvasSize(
        OverworldCanvasLayout(OverworldCanvasLayoutMode::kUnified)
            .CanvasSize());
    canvas.set_global_scale(1.0f);
    canvas.set_scrolling(ImVec2(-4160.0f, -4160.0f));

    auto run_frame = [&](ImVec2 mouse) {
      io.AddMousePosEvent(mouse.x, mouse.y);
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(300, 300), ImGuiCond_Always);
      ImGui::Begin("UnifiedPasteHost", nullptr,
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                       ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
      canvas.DrawBackground(ImVec2(256, 256));
      ImGui::End();
      ImGui::Render();
    };
    const ImVec2 gutter_mouse(100.0f, 100.0f);
    run_frame(gutter_mouse);
    run_frame(gutter_mouse);
    ASSERT_TRUE(canvas.IsMouseHovering());

    const auto status = editor.Paste();
    EXPECT_TRUE(status.ok()) << status;
    EXPECT_FALSE(rom_.dirty());
    ASSERT_EQ(paste_toasts.pending_count(), 1u);
    const Toast* toast = paste_toasts.GetPendingToast(0);
    ASSERT_NE(toast, nullptr);
    EXPECT_EQ(toast->message, "No map under cursor");
    EXPECT_EQ(toast->type, ToastType::kInfo);

    ImGui::DestroyContext(context);
  }
}

TEST_F(OverworldRecordEditLifecycleTest,
       ZSCustomTogglesAndVanillaGroupSlotEditInvalidateCacheAndUndoRedo) {
  editor_->Initialize();
  zelda3::GameData game_data;
  game_data.gfx_groups_loaded = true;
  game_data.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 0);
  game_data.sheet_store.MarkAllSheetsChanged();
  game_data.room_blockset_ids[0x05] = {0x3A, 0x3B, 0x3C, 0x3D};
  OverworldEditorStateTestPeer::AttachGameData(*editor_, &game_data);

  // Check ZSCustom toggles write the v3 flag bytes, invalidate the Area Graphics
  // cache, and round-trip cleanly through Undo/Redo.
  EXPECT_EQ(rom_[zelda3::OverworldCustomTileGFXGroupEnabled], 0);
  OverworldEditorStateTestPeer::SeedGraphicsCache(*editor_, 0);
  ASSERT_TRUE(editor_->SetZSCustomTileGfxGroupsEnabled(true).ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomTileGFXGroupEnabled], 1);
  EXPECT_FALSE(OverworldEditorStateTestPeer::HasGraphicsCache(*editor_, 0));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomTileGFXGroupEnabled], 0);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomTileGFXGroupEnabled], 1);
  ASSERT_TRUE(editor_->Undo().ok());

  EXPECT_EQ(rom_[zelda3::OverworldCustomMainPaletteEnabled], 0);
  OverworldEditorStateTestPeer::SeedGraphicsCache(*editor_, 0);
  ASSERT_TRUE(editor_->SetZSCustomMainPaletteEnabled(true).ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomMainPaletteEnabled], 1);
  EXPECT_FALSE(OverworldEditorStateTestPeer::HasGraphicsCache(*editor_, 0));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(rom_[zelda3::OverworldCustomMainPaletteEnabled], 0);

  // ForceRefreshGraphics must erase stale entries in current_graphics_set_.
  OverworldEditorStateTestPeer::SeedGraphicsCache(*editor_, 0);
  OverworldEditorStateTestPeer::ForceRefresh(*editor_, 0);
  EXPECT_FALSE(OverworldEditorStateTestPeer::HasGraphicsCache(*editor_, 0));

  // Shared vanilla/group slot edit rejects 2bpp sheets, invalidates cache, and
  // supports Undo/Redo.
  EXPECT_FALSE(
      editor_->EditVanillaAreaGfxGroupSlot(0x05, 1, /*2bpp=*/113).ok());
  OverworldEditorStateTestPeer::SeedGraphicsCache(*editor_, 0);
  rom_.set_dirty(false);
  ASSERT_TRUE(editor_->EditVanillaAreaGfxGroupSlot(0x05, 1, 0x42).ok());
  EXPECT_EQ(game_data.room_blockset_ids[0x05][1], 0x42);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_FALSE(OverworldEditorStateTestPeer::HasGraphicsCache(*editor_, 0));

  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(game_data.room_blockset_ids[0x05][1], 0x3B);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(game_data.room_blockset_ids[0x05][1], 0x42);
}

TEST(OverworldEditorStateTest,
     TailSpecialMapsCountedInUsageSnapshotAndDuplicatesDetected) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGui::GetIO().DisplaySize = ImVec2(800, 600);

  Rom rom;
  std::vector<uint8_t> rom_data(0x200000, 0);
  ASSERT_TRUE(rom.LoadFromData(rom_data).ok());

  OverworldEditor editor(&rom);
  auto& world = OverworldEditorStateTestPeer::World(editor);
  zelda3::OverworldModelTestPeer::InitializeMapSlots(world, 192);
  world.set_has_tail_map_expansion(true);
  OverworldEditorStateTestPeer::InitEditorPaintingForTest(editor);

  // Assign distinct parents for tail map 0xA5 and configure non-empty
  // rendered graphics + palette so duplicate Tile16 detection runs.
  auto* map_a5 = world.mutable_overworld_map(0xA5);
  ASSERT_NE(map_a5, nullptr);
  map_a5->SetParent(0xA5);
  auto* gfx = map_a5->mutable_current_graphics();
  gfx->assign(128 * 32, 0);
  // Tile8 #0 gets index 0, Tile8 #1 gets index 1, Tile8 #2 gets index 2.
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      (*gfx)[y * 128 + 8 + x] = 1;
      (*gfx)[y * 128 + 16 + x] = 2;
    }
  }
  auto* pal = map_a5->mutable_current_palette();
  *pal = gfx::SnesPalette({
      gfx::SnesColor(0x0000),
      gfx::SnesColor(0x001F),
      gfx::SnesColor(0x03E0),
      gfx::SnesColor(0x7C00),
  });
  pal->AddColor(gfx::SnesColor(0x7FFF));
  while (pal->size() < 16) {
    pal->AddColor(gfx::SnesColor(0x1234));
  }

  // Define 8 Tile16 slots: 1 & 2 are visually identical non-blank duplicates
  // (using non-zero Tile8 #1 so untouched all-zero slots stay excluded), 3 is
  // unique and placed on tail map 0xA5, and 0 & 4..7 are blank slots.
  auto* tiles16 = world.mutable_tiles16();
  tiles16->assign(8, gfx::Tile16{});
  const gfx::TileInfo t8_1(1, false, false, false, 0);
  const gfx::TileInfo t8_2(2, false, false, false, 0);
  (*tiles16)[1] = gfx::Tile16(t8_1, t8_1, t8_1, t8_1);
  (*tiles16)[2] = gfx::Tile16(t8_1, t8_1, t8_1, t8_1);
  (*tiles16)[3] = gfx::Tile16(t8_2, t8_2, t8_2, t8_2);

  editor.SelectMapForEditing(0xA5, /*respect_pin=*/false);
  EXPECT_EQ(OverworldEditorStateTestPeer::CurrentMap(editor), 0xA5);

  // Place Tile16 #3 exclusively inside tail map 0xA5 (world 2, local 0x25 ->
  // x0=160, y0=128). Note tile #0 fills map tiles 0..191 by default, so #0 is
  // used globally.
  auto* map_tiles = world.mutable_map_tiles();
  map_tiles->special_world[161][129] = 3;

  editor.MarkTile16UsageDirty();
  const auto& snapshot = editor.tile16_usage_snapshot();
  ASSERT_TRUE(snapshot.ready());
  EXPECT_EQ(snapshot.current_map_id, 0xA5);
  EXPECT_EQ(snapshot.map_counts[3], 1);
  EXPECT_EQ(snapshot.current_map_counts[3], 1);
  EXPECT_EQ(snapshot.current_world_counts[3], 1);
  EXPECT_EQ(snapshot.duplicate_hit[1], 1);
  EXPECT_EQ(snapshot.duplicate_hit[2], 1);
  EXPECT_EQ(snapshot.duplicate_hit[3], 0);
  EXPECT_EQ(snapshot.duplicate_group_sizes[1], 2);

  const auto maps_using_3 = editor.Tile16MapsUsing(3);
  ASSERT_EQ(maps_using_3.size(), 1u);
  EXPECT_EQ(maps_using_3[0].first, 0xA5);
  EXPECT_EQ(maps_using_3[0].second, 1);

  // Starting from tile #0, SelectNextUnusedTile16 jumps to unused #1 (not #3
  // which is placed only on tail map 0xA5!).
  editor.RequestTile16Selection(2);
  ASSERT_TRUE(editor.SelectNextUnusedTile16().ok());
  EXPECT_EQ(editor.current_tile16_id(), 4);

  ImGui::DestroyContext(context);
}

TEST_F(OverworldRecordEditLifecycleTest,
       SplitViewModeTransitionsPreserveScaleAndActiveSelection) {
  EXPECT_EQ(editor_->canvas_layout_mode(),
            OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_FALSE(editor_->IsSplitView());

  editor_->split_pane_canvas(OverworldSplitPane::kLeft).set_global_scale(1.0f);
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  ASSERT_TRUE(editor_->IsSplitView());
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_EQ(&editor_->ActiveOverworldCanvas(),
            &editor_->split_pane_canvas(OverworldSplitPane::kLeft));

  // Switch active pane to Right (Special World) and park independent zoom.
  editor_->ActivateSplitPane(OverworldSplitPane::kRight);
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kRight);
  EXPECT_EQ(editor_->current_world_id(), 2);
  EXPECT_EQ(editor_->current_map_id(), 0x80);
  EXPECT_EQ(&editor_->ActiveOverworldCanvas(),
            &editor_->split_pane_canvas(OverworldSplitPane::kRight));

  // Switching Split -> Unified -> Split retains existing split configuration.
  editor_->split_pane_canvas(OverworldSplitPane::kRight).set_global_scale(1.5f);
  editor_->SyncSplitZoomFromPane(OverworldSplitPane::kRight);
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);
  EXPECT_TRUE(editor_->IsUnifiedCanvas());
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  ASSERT_TRUE(editor_->IsSplitView());
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kRight);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);

  // Returning to Single World rebinds active canvas & preserves active pane's world/map.
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_FALSE(editor_->IsSplitView());
  EXPECT_EQ(editor_->current_world_id(), 2);
  EXPECT_EQ(editor_->current_map_id(), 0x80);
}

TEST_F(OverworldRecordEditLifecycleTest,
       SplitViewWorldRoutingPresetsAndLinkedZoomWorkEndToEnd) {
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSplitView);
  ASSERT_TRUE(editor_->IsSplitView());

  // Independent zoom by default.
  editor_->SetSplitLinkZoom(false);
  editor_->split_pane_canvas(OverworldSplitPane::kLeft).set_global_scale(1.5f);
  editor_->SyncSplitZoomFromPane(OverworldSplitPane::kLeft);
  EXPECT_FLOAT_EQ(
      editor_->split_pane_canvas(OverworldSplitPane::kRight).global_scale(),
      1.0f);

  // Enabling Link Zoom mirrors active pane's scale and future changes.
  editor_->ActivateSplitPane(OverworldSplitPane::kLeft);
  editor_->SetSplitLinkZoom(true);
  EXPECT_FLOAT_EQ(
      editor_->split_pane_canvas(OverworldSplitPane::kRight).global_scale(),
      1.5f);
  editor_->split_pane_canvas(OverworldSplitPane::kRight).set_global_scale(2.0f);
  editor_->SyncSplitZoomFromPane(OverworldSplitPane::kRight);
  EXPECT_FLOAT_EQ(
      editor_->split_pane_canvas(OverworldSplitPane::kLeft).global_scale(),
      2.0f);

  // Presets configure LW | SW and DW | SW cleanly.
  editor_->ApplySplitPresetDarkSpecial();
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 1);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_TRUE(editor_->split_view().IsDarkSpecialPreset());

  editor_->ApplySplitPresetLightSpecial();
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_TRUE(editor_->split_view().IsLightSpecialPreset());

  // JumpToMap & SwitchToWorld target an already-visible world's pane without
  // overwriting the other pane, or retarget the active pane for the 3rd world.
  editor_->SelectSplitPaneMap(OverworldSplitPane::kLeft, 0x35);
  editor_->SelectSplitPaneMap(OverworldSplitPane::kRight, 0x81);
  editor_->JumpToMap(0x85);
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kRight);
  EXPECT_EQ(editor_->current_map_id(), 0x85);
  EXPECT_EQ(editor_->split_view().PaneMap(OverworldSplitPane::kLeft), 0x35);

  editor_->SwitchToWorld(0);
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(editor_->current_map_id(), 0x35);

  editor_->SwitchToWorld(1);
  EXPECT_EQ(editor_->split_view().active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kLeft), 1);
  EXPECT_EQ(editor_->split_view().PaneWorld(OverworldSplitPane::kRight), 2);
}

TEST_F(OverworldRecordEditLifecycleTest,
       UnifiedVisibilityChangeRefitsOrRecentersUnifiedCanvas) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(900, 700);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  OverworldEditorStateTestPeer::InitCanvasNavigationForTest(*editor_);
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kUnified);
  ASSERT_TRUE(editor_->IsUnifiedCanvas());

  auto pump_canvas = [&](int frames) {
    auto* nav = editor_->ActiveCanvasNav();
    ASSERT_NE(nav, nullptr);
    const auto layout = editor_->GetCanvasLayout();
    for (int i = 0; i < frames; ++i) {
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(900, 700), ImGuiCond_Always);
      ImGui::Begin("UnifiedVisHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
      nav->BeginCanvasViewport();
      ImGui::BeginChild("UnifiedVisChild", ImGui::GetContentRegionAvail(),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_AlwaysVerticalScrollbar |
                            ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                            ImGuiWindowFlags_NoScrollWithMouse);
      editor_->ow_map_canvas().set_scrolling(ImVec2(0, 0));
      auto rt = gui::BeginCanvas(editor_->ow_map_canvas(),
                                 gui::CanvasFrameOptions{
                                     .canvas_size = layout.CanvasSize(),
                                     .draw_context_menu = false,
                                     .draw_grid = false,
                                     .draw_overlay = false,
                                     .render_popups = false,
                                     .use_child_window = false,
                                 });
      nav->EndCanvasViewport(rt.hovered);
      gui::EndCanvas(editor_->ow_map_canvas(), rt, gui::CanvasFrameOptions{});
      ImGui::EndChild();
      ImGui::End();
      ImGui::Render();
    }
  };

  // Entering Unified preserves exact 100% (1:1 true map size) and never
  // auto-zooms out until the user explicitly invokes ZoomToFit().
  pump_canvas(3);
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);

  editor_->ZoomToFit();
  pump_canvas(2);
  const float scale_three_worlds = editor_->ow_map_canvas().global_scale();
  EXPECT_LT(scale_three_worlds, kOverworldMinZoom);

  // Hiding Dark World at overview scale shrinks vertical extent (8224 -> 4096)
  // while width stays 8224, so overview fit stays valid; hiding Special World
  // too shrinks to 1 world (4096x4096) and automatically refits larger.
  editor_->SetUnifiedWorldVisibility(
      OverworldWorldVisibility::FromMask(OverworldWorldVisibility::kLightBit));
  pump_canvas(2);
  const float scale_one_world = editor_->ow_map_canvas().global_scale();
  EXPECT_GT(scale_one_world, scale_three_worlds);

  // At 1.0x zoomed onto Special World $80 in (LW + SW), hiding LW shifts
  // Special World's block origin from x=4128 to x=0 and recenters onto $80
  // instead of stranding the viewport at x >= 4128.
  editor_->SetUnifiedWorldVisibility(OverworldWorldVisibility::FromMask(
      OverworldWorldVisibility::kLightBit |
      OverworldWorldVisibility::kSpecialBit));
  editor_->SelectMapForEditing(0x80, /*respect_pin=*/false);
  editor_->ow_map_canvas().set_global_scale(1.0f);
  editor_->CenterOverworldView();
  pump_canvas(2);
  auto find_child_win = []() -> ImGuiWindow* {
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
      if (std::string(w->Name).find("UnifiedVisChild") != std::string::npos) {
        return w;
      }
    }
    return nullptr;
  };
  ImGuiWindow* two_world_win = find_child_win();
  ASSERT_NE(two_world_win, nullptr);
  EXPECT_GT(two_world_win->Scroll.x, 3000.0f);
  EXPECT_EQ(editor_->current_map_id(), 0x80);

  editor_->SetUnifiedWorldVisibility(OverworldWorldVisibility::FromMask(
      OverworldWorldVisibility::kSpecialBit));
  pump_canvas(3);
  EXPECT_FLOAT_EQ(editor_->ow_map_canvas().global_scale(), 1.0f);
  EXPECT_EQ(editor_->current_map_id(), 0x80);
  ImGuiWindow* child_win = find_child_win();
  ASSERT_NE(child_win, nullptr);
  EXPECT_LT(child_win->Scroll.x, 512.0f);

  editor_->SetUnifiedWorldVisibility(OverworldWorldVisibility::All());
  editor_->SetCanvasLayoutMode(OverworldCanvasLayoutMode::kSingleWorld);
  ImGui::DestroyContext(context);
}

}  // namespace
}  // namespace yaze::editor
