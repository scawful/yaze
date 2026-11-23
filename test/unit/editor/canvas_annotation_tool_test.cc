#include "app/editor/annotation/annotation_canvas_tool.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "app/editor/annotation/annotation_canvas_controller.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/automation/widget_id_registry.h"
#include "core/canvas_annotation.h"
#include "core/features.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

std::filesystem::path MakeTempDir(const std::string& label) {
  const auto dir =
      std::filesystem::temp_directory_path() /
      ("yaze_annotation_tool_" + label + "_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  return dir;
}

bool RoomHasUnsavedState(const zelda3::Room& room) {
  return room.sprites_dirty() || room.chests_dirty() ||
         room.pot_items_dirty() || room.torches_dirty() ||
         room.blocks_dirty() || room.object_stream_dirty() ||
         room.object_stream_header_dirty() || room.custom_collision_dirty() ||
         room.water_fill_dirty() || room.header_dirty() ||
         room.HasUnsavedChanges();
}

// ---------------------------------------------------------------------------
// Controller: the pointer model, with no ImGui.
// ---------------------------------------------------------------------------

class AnnotationControllerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = MakeTempDir("controller");
    store_ = std::make_unique<core::CanvasAnnotationStore>(
        dir_ / std::string(core::kCanvasAnnotationFileName));
    ASSERT_TRUE(store_->Load().ok());
    controller_.SetStore(store_.get());
    controller_.SetTarget({core::AnnotationTargetKind::kRoom, 0x25},
                          core::kAnnotationRoomTiles,
                          core::kAnnotationRoomTiles);
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  std::string DrawEllipse(double x0, double y0, double x1, double y1,
                          const std::string& note) {
    controller_.set_tool(AnnotationTool::kEllipse);
    controller_.Press(x0, y0, 0.5);
    controller_.Drag(x1, y1);
    controller_.Release(x1, y1);
    auto id = controller_.CommitPending(note, core::AnnotationPriority::kNote,
                                        "abc123");
    EXPECT_TRUE(id.ok()) << id.status().message();
    return id.ok() ? *id : std::string();
  }

  std::filesystem::path dir_;
  std::unique_ptr<core::CanvasAnnotationStore> store_;
  AnnotationCanvasController controller_;
};

TEST_F(AnnotationControllerTest, EllipseDragBecomesPendingThenSaved) {
  controller_.set_tool(AnnotationTool::kEllipse);
  controller_.Press(4, 4, 0.5);
  EXPECT_TRUE(controller_.gesture_active());
  controller_.Drag(12, 10);
  ASSERT_TRUE(controller_.PreviewShape().has_value());
  controller_.Release(12, 10);
  EXPECT_FALSE(controller_.gesture_active());
  ASSERT_TRUE(controller_.has_pending());
  // Nothing is written until the note is saved.
  EXPECT_TRUE(store_->document().annotations.empty());

  auto id = controller_.CommitPending("this area should change to water",
                                      core::AnnotationPriority::kBug, "abc123");
  ASSERT_TRUE(id.ok()) << id.status().message();
  EXPECT_FALSE(controller_.has_pending());
  EXPECT_EQ(controller_.selected_id(), *id);

  const core::CanvasAnnotation* saved = store_->Find(*id);
  ASSERT_NE(saved, nullptr);
  EXPECT_EQ(saved->target.kind, core::AnnotationTargetKind::kRoom);
  EXPECT_EQ(saved->target.id, 0x25);
  EXPECT_EQ(saved->note, "this area should change to water");
  EXPECT_EQ(saved->priority, core::AnnotationPriority::kBug);
  EXPECT_EQ(saved->status, core::AnnotationStatus::kOpen);
  EXPECT_EQ(saved->rom_sha1, "abc123");
  ASSERT_EQ(saved->shapes.size(), 1u);
  EXPECT_EQ(saved->shapes[0].type, core::AnnotationShapeType::kEllipse);
  const core::AnnotationRect bounds =
      core::AnnotationShapeBounds(saved->shapes[0]);
  EXPECT_DOUBLE_EQ(bounds.x0, 4);
  EXPECT_DOUBLE_EQ(bounds.y0, 4);
  EXPECT_DOUBLE_EQ(bounds.x1, 12);
  EXPECT_DOUBLE_EQ(bounds.y1, 10);
}

TEST_F(AnnotationControllerTest, EveryToolMakesItsShapeType) {
  struct Case {
    AnnotationTool tool;
    core::AnnotationShapeType type;
  };
  const Case cases[] = {
      {AnnotationTool::kEllipse, core::AnnotationShapeType::kEllipse},
      {AnnotationTool::kRect, core::AnnotationShapeType::kRect},
      {AnnotationTool::kFreehand, core::AnnotationShapeType::kPath},
      {AnnotationTool::kArrow, core::AnnotationShapeType::kArrow},
      {AnnotationTool::kPin, core::AnnotationShapeType::kMarker},
  };
  for (const Case& c : cases) {
    controller_.set_tool(c.tool);
    controller_.Press(10, 10, 0.5);
    controller_.Drag(14, 12);
    controller_.Drag(18, 20);
    controller_.Release(18, 20);
    ASSERT_TRUE(controller_.has_pending());
    EXPECT_EQ(controller_.pending()->type, c.type);
    controller_.DiscardPending();
  }
  EXPECT_TRUE(store_->document().annotations.empty());
}

TEST_F(AnnotationControllerTest, StrayClickIsNotAMark) {
  controller_.set_tool(AnnotationTool::kRect);
  controller_.Press(10, 10, 0.5);
  controller_.Release(10.125, 10.125);
  EXPECT_FALSE(controller_.has_pending());

  // A pin is a single click by design.
  controller_.set_tool(AnnotationTool::kPin);
  controller_.Press(10, 10, 0.5);
  controller_.Release(10, 10);
  EXPECT_TRUE(controller_.has_pending());
}

TEST_F(AnnotationControllerTest, ShapesAreClampedToTheCanvas) {
  controller_.set_tool(AnnotationTool::kRect);
  controller_.Press(-20, 60, 0.5);
  controller_.Drag(200, 200);
  controller_.Release(200, 200);
  ASSERT_TRUE(controller_.has_pending());
  const core::AnnotationRect bounds =
      core::AnnotationShapeBounds(*controller_.pending());
  EXPECT_DOUBLE_EQ(bounds.x0, 0);
  EXPECT_DOUBLE_EQ(bounds.y0, 60);
  EXPECT_DOUBLE_EQ(bounds.x1, core::kAnnotationRoomTiles);
  EXPECT_DOUBLE_EQ(bounds.y1, core::kAnnotationRoomTiles);
}

TEST_F(AnnotationControllerTest, SelectMoveDeleteAndAnnotationUndo) {
  const std::string id = DrawEllipse(4, 4, 12, 10, "move me");
  ASSERT_FALSE(id.empty());

  // Select by clicking inside the ellipse, then drag it 3 tiles right.
  controller_.ClearSelection();
  controller_.set_tool(AnnotationTool::kSelect);
  controller_.Press(8, 7, 0.5);
  EXPECT_EQ(controller_.selected_id(), id);
  controller_.Drag(11, 7);
  EXPECT_DOUBLE_EQ(controller_.MoveOffset().x, 3);
  controller_.Release(11, 7);
  EXPECT_DOUBLE_EQ(controller_.MoveOffset().x, 0);
  core::AnnotationRect bounds;
  ASSERT_TRUE(core::AnnotationBounds(*store_->Find(id), &bounds));
  EXPECT_DOUBLE_EQ(bounds.x0, 7);
  EXPECT_DOUBLE_EQ(bounds.x1, 15);

  // Annotation undo puts it back; redo moves it again.
  ASSERT_TRUE(store_->Undo().ok());
  ASSERT_TRUE(core::AnnotationBounds(*store_->Find(id), &bounds));
  EXPECT_DOUBLE_EQ(bounds.x0, 4);
  ASSERT_TRUE(store_->Redo().ok());
  ASSERT_TRUE(core::AnnotationBounds(*store_->Find(id), &bounds));
  EXPECT_DOUBLE_EQ(bounds.x0, 7);

  // Delete, then undo the delete.
  ASSERT_TRUE(controller_.DeleteSelected().ok());
  EXPECT_EQ(store_->Find(id), nullptr);
  EXPECT_TRUE(controller_.selected_id().empty());
  ASSERT_TRUE(store_->Undo().ok());
  EXPECT_NE(store_->Find(id), nullptr);

  // A click on empty canvas clears the selection.
  controller_.Select(id);
  controller_.Press(40, 40, 0.5);
  EXPECT_TRUE(controller_.selected_id().empty());
  EXPECT_FALSE(controller_.DeleteSelected().ok());
}

TEST_F(AnnotationControllerTest, AMoveKeepsTheMarkOnTheCanvas) {
  const std::string id = DrawEllipse(50, 50, 60, 60, "edge");
  controller_.set_tool(AnnotationTool::kSelect);
  controller_.Press(55, 55, 0.5);
  controller_.Drag(64, 64);
  controller_.Release(64, 64);
  core::AnnotationRect bounds;
  ASSERT_TRUE(core::AnnotationBounds(*store_->Find(id), &bounds));
  EXPECT_DOUBLE_EQ(bounds.x1, core::kAnnotationRoomTiles);
  EXPECT_DOUBLE_EQ(bounds.y1, core::kAnnotationRoomTiles);
  EXPECT_DOUBLE_EQ(bounds.x0, 54);
}

TEST_F(AnnotationControllerTest, ShiftReleaseAddsAShapeToTheSelectedMark) {
  const std::string id = DrawEllipse(4, 4, 12, 10, "two shapes");
  controller_.set_tool(AnnotationTool::kArrow);
  controller_.Press(20, 20, 0.5);
  controller_.Drag(13, 11);
  controller_.Release(13, 11, /*append=*/true);
  EXPECT_FALSE(controller_.has_pending());
  ASSERT_NE(store_->Find(id), nullptr);
  ASSERT_EQ(store_->Find(id)->shapes.size(), 2u);
  EXPECT_EQ(store_->Find(id)->shapes[1].type,
            core::AnnotationShapeType::kArrow);
  EXPECT_EQ(store_->document().annotations.size(), 1u);
}

TEST_F(AnnotationControllerTest, ClosedMarksAreHiddenUntilAsked) {
  const std::string id = DrawEllipse(4, 4, 12, 10, "done");
  ASSERT_TRUE(store_
                  ->Reply(id, {}, core::AnnotationStatus::kClosed,
                          core::AnnotationActor::kEditorUser)
                  .ok());
  EXPECT_TRUE(controller_.Visible().empty());
  EXPECT_EQ(controller_.HitTest(8, 7, 0.5), nullptr);
  controller_.set_show_closed(true);
  EXPECT_EQ(controller_.Visible().size(), 1u);
}

TEST_F(AnnotationControllerTest, MarksBelongToOneTarget) {
  const std::string id = DrawEllipse(4, 4, 12, 10, "room 0x25");
  controller_.SetTarget({core::AnnotationTargetKind::kRoom, 0x26},
                        core::kAnnotationRoomTiles, core::kAnnotationRoomTiles);
  EXPECT_TRUE(controller_.Visible().empty());
  EXPECT_TRUE(controller_.selected_id().empty());
  controller_.SetTarget({core::AnnotationTargetKind::kMap, 0x25},
                        core::kAnnotationMapPixels, core::kAnnotationMapPixels);
  EXPECT_TRUE(controller_.Visible().empty());
  controller_.SetTarget({core::AnnotationTargetKind::kRoom, 0x25},
                        core::kAnnotationRoomTiles, core::kAnnotationRoomTiles);
  ASSERT_EQ(controller_.Visible().size(), 1u);
  EXPECT_EQ(controller_.Visible()[0]->id, id);
}

TEST_F(AnnotationControllerTest, MapAndSheetMarksUseWholePixels) {
  controller_.SetTarget({core::AnnotationTargetKind::kMap, 0x2A},
                        core::kAnnotationMapPixels, core::kAnnotationMapPixels);
  controller_.set_tool(AnnotationTool::kRect);
  controller_.Press(100.4, 200.6, 4);
  controller_.Drag(180.2, 260.9);
  controller_.Release(180.2, 260.9);
  ASSERT_TRUE(controller_.has_pending());
  const core::AnnotationRect bounds =
      core::AnnotationShapeBounds(*controller_.pending());
  EXPECT_DOUBLE_EQ(bounds.x0, 100);
  EXPECT_DOUBLE_EQ(bounds.y0, 201);
  EXPECT_DOUBLE_EQ(bounds.x1, 180);
  EXPECT_DOUBLE_EQ(bounds.y1, 261);
  auto id =
      controller_.CommitPending("map", core::AnnotationPriority::kNote, "");
  ASSERT_TRUE(id.ok());
  EXPECT_EQ(core::AnnotationTargetToString(store_->Find(*id)->target),
            "map:0x2A");
}

// ---------------------------------------------------------------------------
// Tool on a bare canvas frame: any editor that hosts the tool gets this.
// ---------------------------------------------------------------------------

class AnnotationToolFrameTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigInputTrickleEventQueue = false;
    io.DisplaySize = {900, 700};
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    dir_ = MakeTempDir("frame");
    store_ = std::make_unique<core::CanvasAnnotationStore>(
        dir_ / std::string(core::kCanvasAnnotationFileName));
    ASSERT_TRUE(store_->Load().ok());
  }

  void TearDown() override {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_);
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  // One frame of a 512x512 canvas at 1 screen pixel per unit, origin (100,100).
  bool Frame(const core::AnnotationTarget& target, double extent) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({850, 650});
    ImGui::Begin("AnnotationHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    tool_.SyncStore(store_.get(), target, extent, extent);
    tool_.DrawControls(true);
    AnnotationCanvasFrame frame;
    frame.draw_list = ImGui::GetWindowDrawList();
    frame.clip_min = {100, 100};
    frame.clip_max = {612, 612};
    frame.origin = {100, 100};
    frame.pixels_per_unit = 512.0f / static_cast<float>(extent);
    frame.hovered = true;
    frame.shortcut_focus = true;
    const bool owns = tool_.DrawCanvas(frame, true);
    ImGui::End();
    ImGui::Render();
    return owns;
  }

  void DragMouse(const core::AnnotationTarget& target, double extent,
                 ImVec2 from, ImVec2 to) {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(from.x, from.y);
    Frame(target, extent);
    io.AddMouseButtonEvent(0, true);
    Frame(target, extent);
    io.AddMousePosEvent(to.x, to.y);
    Frame(target, extent);
    io.AddMouseButtonEvent(0, false);
    Frame(target, extent);
  }

  ImGuiContext* previous_ = nullptr;
  ImGuiContext* context_ = nullptr;
  std::filesystem::path dir_;
  std::unique_ptr<core::CanvasAnnotationStore> store_;
  AnnotationCanvasTool tool_;
};

TEST_F(AnnotationToolFrameTest, InactiveToolDrawsButNeverOwnsInput) {
  const core::AnnotationTarget map{core::AnnotationTargetKind::kMap, 0x2A};
  EXPECT_FALSE(Frame(map, core::kAnnotationMapPixels));
  DragMouse(map, core::kAnnotationMapPixels, {150, 150}, {300, 260});
  EXPECT_FALSE(tool_.controller().has_pending());
  EXPECT_FALSE(tool_.note_open());
  EXPECT_TRUE(store_->document().annotations.empty());
  EXPECT_FALSE(std::filesystem::exists(store_->path()));
}

TEST_F(AnnotationToolFrameTest, MapEllipseOpensTheNoteBoxAndSavesMapPixels) {
  const core::AnnotationTarget map{core::AnnotationTargetKind::kMap, 0x2A};
  Frame(map, core::kAnnotationMapPixels);
  tool_.set_active(true);
  ASSERT_TRUE(tool_.active());
  tool_.controller().set_tool(AnnotationTool::kEllipse);
  EXPECT_TRUE(Frame(map, core::kAnnotationMapPixels));

  DragMouse(map, core::kAnnotationMapPixels, {150, 150}, {300, 260});
  ASSERT_TRUE(tool_.controller().has_pending());
  EXPECT_TRUE(tool_.note_open());
  // The shape is not saved until the note is.
  EXPECT_TRUE(store_->document().annotations.empty());

  tool_.SetNoteDraft("this shore should be sand",
                     core::AnnotationPriority::kNote);
  ASSERT_TRUE(tool_.SaveNote().ok());
  EXPECT_FALSE(tool_.note_open());
  EXPECT_FALSE(tool_.feedback_is_error());
  ASSERT_EQ(store_->document().annotations.size(), 1u);
  const core::CanvasAnnotation& saved = store_->document().annotations[0];
  EXPECT_EQ(core::AnnotationTargetToString(saved.target), "map:0x2A");
  const core::AnnotationRect bounds =
      core::AnnotationShapeBounds(saved.shapes[0]);
  EXPECT_DOUBLE_EQ(bounds.x0, 50);
  EXPECT_DOUBLE_EQ(bounds.y0, 50);
  EXPECT_DOUBLE_EQ(bounds.x1, 200);
  EXPECT_DOUBLE_EQ(bounds.y1, 160);

  // The file on disk holds the same annotation.
  auto reloaded = core::LoadCanvasAnnotationFile(store_->path());
  ASSERT_TRUE(reloaded.ok()) << reloaded.status().message();
  EXPECT_EQ(reloaded->annotations, store_->document().annotations);
}

TEST_F(AnnotationToolFrameTest,
       CompactControlsUseZeroHeightWhenInactiveAndCountOpenNotes) {
  const core::AnnotationTarget map{core::AnnotationTargetKind::kMap, 0x2A};
  const auto draw_compact_only = [&]() -> float {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({600, 400});
    ImGui::Begin("CompactAnnotHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    tool_.SyncStore(store_.get(), map, core::kAnnotationMapPixels,
                    core::kAnnotationMapPixels);
    const float y_before = ImGui::GetCursorScreenPos().y;
    tool_.DrawControls(/*interactive=*/true, /*include_toggles=*/false);
    const float y_after = ImGui::GetCursorScreenPos().y;
    ImGui::End();
    ImGui::Render();
    return y_after - y_before;
  };

  EXPECT_FLOAT_EQ(draw_compact_only(), 0.0f);
  EXPECT_TRUE(tool_.has_store());
  EXPECT_EQ(tool_.OpenAnnotationCount(), 0);

  tool_.set_active(true);
  EXPECT_GT(draw_compact_only(), ImGui::GetFrameHeight());

  tool_.controller().set_tool(AnnotationTool::kRect);
  DragMouse(map, core::kAnnotationMapPixels, {150, 150}, {240, 220});
  ASSERT_TRUE(tool_.controller().has_pending());
  tool_.SetNoteDraft("open check", core::AnnotationPriority::kNote);
  ASSERT_TRUE(tool_.SaveNote().ok());
  EXPECT_EQ(tool_.OpenAnnotationCount(), 1);

  tool_.Stop();
  EXPECT_FLOAT_EQ(draw_compact_only(), 0.0f);
}

TEST_F(AnnotationToolFrameTest, SheetMarksScaleWithZoom) {
  // A 128x128 sheet shown at 4x: 512 screen pixels wide.
  const core::AnnotationTarget sheet{core::AnnotationTargetKind::kSheet, 0x73};
  Frame(sheet, 128);
  tool_.set_active(true);
  tool_.controller().set_tool(AnnotationTool::kRect);
  DragMouse(sheet, 128, {100 + 16 * 4, 100 + 32 * 4},
            {100 + 32 * 4, 100 + 48 * 4});
  ASSERT_TRUE(tool_.controller().has_pending());
  const core::AnnotationRect bounds =
      core::AnnotationShapeBounds(*tool_.controller().pending());
  EXPECT_DOUBLE_EQ(bounds.x0, 16);
  EXPECT_DOUBLE_EQ(bounds.y0, 32);
  EXPECT_DOUBLE_EQ(bounds.x1, 32);
  EXPECT_DOUBLE_EQ(bounds.y1, 48);
}

TEST_F(AnnotationToolFrameTest,
       LeavingTheToolKeepsATypedNoteAndDropsAnEmptyOne) {
  const core::AnnotationTarget map{core::AnnotationTargetKind::kMap, 0x2A};
  Frame(map, core::kAnnotationMapPixels);
  tool_.set_active(true);
  tool_.controller().set_tool(AnnotationTool::kRect);
  DragMouse(map, core::kAnnotationMapPixels, {150, 150}, {300, 260});
  ASSERT_TRUE(tool_.controller().has_pending());
  tool_.Stop();
  EXPECT_TRUE(store_->document().annotations.empty());
  EXPECT_FALSE(tool_.controller().has_pending());

  tool_.set_active(true);
  tool_.controller().set_tool(AnnotationTool::kRect);
  ImGui::GetIO().AddMousePosEvent(10, 10);
  Frame(map, core::kAnnotationMapPixels);
  DragMouse(map, core::kAnnotationMapPixels, {150, 150}, {300, 260});
  ASSERT_TRUE(tool_.controller().has_pending());
  tool_.SetNoteDraft("typed before leaving", core::AnnotationPriority::kBug);
  tool_.Stop();
  ASSERT_EQ(store_->document().annotations.size(), 1u);
  EXPECT_EQ(store_->document().annotations[0].note, "typed before leaving");
  // The layer stays on after leaving the tool.
  EXPECT_TRUE(tool_.layer_visible());
  EXPECT_FALSE(Frame(map, core::kAnnotationMapPixels));
}

TEST_F(AnnotationToolFrameTest, AnnotationUndoIsItsOwnHistory) {
  const core::AnnotationTarget map{core::AnnotationTargetKind::kMap, 0x2A};
  Frame(map, core::kAnnotationMapPixels);
  EXPECT_FALSE(tool_.CanUndo());
  EXPECT_FALSE(tool_.Undo().ok());
  tool_.set_active(true);
  tool_.controller().set_tool(AnnotationTool::kRect);
  DragMouse(map, core::kAnnotationMapPixels, {150, 150}, {300, 260});
  tool_.SetNoteDraft("undo me", core::AnnotationPriority::kNote);
  ASSERT_TRUE(tool_.SaveNote().ok());
  ASSERT_TRUE(tool_.CanUndo());
  ASSERT_TRUE(tool_.Undo().ok());
  EXPECT_TRUE(store_->document().annotations.empty());
  ASSERT_TRUE(tool_.CanRedo());
  ASSERT_TRUE(tool_.Redo().ok());
  EXPECT_EQ(store_->document().annotations.size(), 1u);
}

// ---------------------------------------------------------------------------
// Dungeon room canvas: annotating must not edit the room.
// ---------------------------------------------------------------------------

class DungeonRoomAnnotationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    old_custom_objects_ = core::FeatureFlags::get().kEnableCustomObjects;
    core::FeatureFlags::get().kEnableCustomObjects = false;
    previous_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigInputTrickleEventQueue = false;
    io.DisplaySize = {1024, 768};
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    gfx::Arena::Get().ClearTextureQueue();

    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    const int layout = SnesToPc(zelda3::kRoomLayoutPointers.front());
    ASSERT_TRUE(rom_.WriteWord(layout, 0xFFFF).ok());
    ASSERT_TRUE(rom_.WriteWord(zelda3::kRoomsSpritePointer, 0x8000).ok());
    ASSERT_TRUE(rom_.WriteVector(0x49000, {0x00, 0xFF}).ok());
    ASSERT_TRUE(rom_.WriteWord(0xFF00, 0xFFFF).ok());
    data_.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 0);
    data_.palette_groups.dungeon_main.AddPalette(gfx::SnesPalette(
        std::vector<gfx::SnesColor>(90, gfx::SnesColor(64, 96, 128))));
    data_.palette_groups.hud.AddPalette(gfx::SnesPalette(
        std::vector<gfx::SnesColor>(32, gfx::SnesColor(0, 0, 0))));
    ASSERT_TRUE(rom_.WriteWord(0x48000, 0x9000).ok());
    ASSERT_TRUE(rom_.WriteWord(zelda3::kRoomItemsPointers, 0xFF00).ok());
    auto& room = rooms_[kRoomId];
    room.SetLoaded(true);
    room.SetTileObjects({zelda3::RoomObject(0x01, 5, 5, 3, 0)});
    room.LoadSprites();
    room.LoadPotItems();
    room.ClearSaveDirtyState();

    dir_ = MakeTempDir("room");
    project_.filepath = (dir_ / "annotate.yaze").string();

    viewer_ = std::make_unique<DungeonCanvasViewer>();
    viewer_->RefreshRomBackedState(&rom_, &data_, &rooms_, kRoomId);
    viewer_->SetProject(&project_);
    viewer_->SetHeaderVisible(true);
    viewer_->SetHeaderHiddenMetadataHudVisible(false);
    viewer_->set_show_coordinate_overlay(false);
    viewer_->set_show_grid(false);
    viewer_->SetSpritesVisible(false);
    viewer_->SetPotItemsVisible(false);
    viewer_->object_interaction().SetMutationCallback([this] { ++mutations_; });
    viewer_->object_interaction().SetCacheInvalidationCallback(
        [this] { ++invalidations_; });
    viewer_->object_interaction().SetObjectPlacedCallback(
        [this](const zelda3::RoomObject&) { ++placements_; });
    viewer_->object_interaction().SetSelectionChangeCallback(
        [this] { ++selection_changes_; });
  }

  void TearDown() override {
    gui::WidgetIdRegistry::Instance().Clear();
    viewer_.reset();
    rooms_.Clear();
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get().kEnableCustomObjects = old_custom_objects_;
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_);
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  void Frame() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({20, 20}, ImGuiCond_Always);
    ImGui::SetNextWindowSize({900, 700}, ImGuiCond_Always);
    ImGui::Begin("RoomAnnotationHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    viewer_->Draw(kRoomId);
    ImGui::End();
    ImGui::Render();
  }

  // Screen position of a room tile on the canvas drawn last frame.
  ImVec2 TileToScreen(float tile_x, float tile_y) const {
    const auto& canvas = viewer_->canvas();
    const float scale = canvas.global_scale();
    return {canvas.zero_point().x + canvas.scrolling().x + tile_x * 8 * scale,
            canvas.zero_point().y + canvas.scrolling().y + tile_y * 8 * scale};
  }

  void DragTiles(float x0, float y0, float x1, float y1) {
    auto& io = ImGui::GetIO();
    const ImVec2 from = TileToScreen(x0, y0);
    const ImVec2 to = TileToScreen(x1, y1);
    io.AddMousePosEvent(from.x, from.y);
    Frame();
    io.AddMouseButtonEvent(0, true);
    Frame();
    io.AddMousePosEvent((from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f);
    Frame();
    io.AddMousePosEvent(to.x, to.y);
    Frame();
    io.AddMouseButtonEvent(0, false);
    Frame();
  }

  // Pointer and canvas state, for a failed "the drag reached the tool" check.
  std::string PointerState() const {
    const auto& canvas = viewer_->canvas();
    const auto& tool = viewer_->annotation_tool();
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiContext* g = ImGui::GetCurrentContext();
    std::string text = "mouse=(" + std::to_string(io.MousePos.x) + "," +
                       std::to_string(io.MousePos.y) + ")";
    text += " zero=(" + std::to_string(canvas.zero_point().x) + "," +
            std::to_string(canvas.zero_point().y) + ")";
    text += " scroll=(" + std::to_string(canvas.scrolling().x) + "," +
            std::to_string(canvas.scrolling().y) + ")";
    text += " scale=" + std::to_string(canvas.global_scale());
    text += " canvas_hovered=" + std::to_string(canvas.IsMouseHovering());
    text += " tool_active=" + std::to_string(tool.active());
    text += " gesture=" + std::to_string(tool.controller().gesture_active());
    text += " note_open=" + std::to_string(tool.note_open());
    text +=
        " interaction=" + std::to_string(viewer_->IsObjectInteractionEnabled());
    text += std::string(" hovered_window=") +
            (g->HoveredWindow ? g->HoveredWindow->Name : "<none>");
    text += " feedback=" + tool.feedback();
    return text;
  }

  static constexpr int kRoomId = 0;

  bool old_custom_objects_ = false;
  ImGuiContext* previous_ = nullptr;
  ImGuiContext* context_ = nullptr;
  Rom rom_;
  zelda3::GameData data_;
  DungeonRoomStore rooms_{&rom_, &data_};
  project::YazeProject project_;
  std::filesystem::path dir_;
  std::unique_ptr<DungeonCanvasViewer> viewer_;
  int mutations_ = 0;
  int invalidations_ = 0;
  int placements_ = 0;
  int selection_changes_ = 0;
};

TEST_F(DungeonRoomAnnotationTest,
       DrawingAnEllipseOverAnObjectLeavesTheRoomClean) {
  Frame();
  Frame();
  AnnotationCanvasTool& tool = viewer_->annotation_tool();
  ASSERT_NE(tool.controller().store(), nullptr)
      << "the viewer syncs the tool to the project's annotation file";
  EXPECT_EQ(core::AnnotationTargetToString(tool.controller().target()),
            "room:0x00");

  const std::vector<uint8_t> rom_before = rom_.vector();
  const bool rom_dirty_before = rom_.dirty();
  const auto objects_before = rooms_[kRoomId].GetTileObjects();
  ASSERT_EQ(objects_before.size(), 1u);
  ASSERT_FALSE(RoomHasUnsavedState(rooms_[kRoomId]));
  mutations_ = invalidations_ = placements_ = selection_changes_ = 0;

  tool.set_active(true);
  ASSERT_TRUE(tool.active());
  tool.controller().set_tool(AnnotationTool::kEllipse);
  Frame();

  // The ellipse covers the room's one object at tile (5, 5).
  DragTiles(3, 3, 12, 9);
  ASSERT_TRUE(tool.controller().has_pending())
      << "the drag reached the Annotate tool; " << PointerState();
  EXPECT_TRUE(tool.note_open());
  Frame();
  tool.SetNoteDraft("this area should change to deep water",
                    core::AnnotationPriority::kBug);
  ASSERT_TRUE(tool.SaveNote().ok()) << tool.feedback();
  Frame();

  // The annotation exists, in the project's file.
  const auto path = dir_ / std::string(core::kCanvasAnnotationFileName);
  ASSERT_TRUE(std::filesystem::exists(path));
  auto saved = core::LoadCanvasAnnotationFile(path);
  ASSERT_TRUE(saved.ok()) << saved.status().message();
  ASSERT_EQ(saved->annotations.size(), 1u);
  const core::CanvasAnnotation& annotation = saved->annotations[0];
  EXPECT_EQ(core::AnnotationTargetToString(annotation.target), "room:0x00");
  EXPECT_EQ(annotation.note, "this area should change to deep water");
  ASSERT_EQ(annotation.shapes.size(), 1u);
  EXPECT_EQ(annotation.shapes[0].type, core::AnnotationShapeType::kEllipse);
  const core::AnnotationRect bounds =
      core::AnnotationShapeBounds(annotation.shapes[0]);
  EXPECT_NEAR(bounds.x0, 3, 0.26);
  EXPECT_NEAR(bounds.y0, 3, 0.26);
  EXPECT_NEAR(bounds.x1, 12, 0.26);
  EXPECT_NEAR(bounds.y1, 9, 0.26);

  // The room is exactly as it was: no dirty flag, no object change, no ROM
  // byte change, and no mutation (the editor's room undo is captured from the
  // mutation callback, so zero mutations means zero room undo steps).
  const zelda3::Room& room = rooms_[kRoomId];
  EXPECT_FALSE(RoomHasUnsavedState(room));
  ASSERT_EQ(room.GetTileObjects().size(), objects_before.size());
  EXPECT_EQ(room.GetTileObjects()[0].id_, objects_before[0].id_);
  EXPECT_EQ(room.GetTileObjects()[0].x(), objects_before[0].x());
  EXPECT_EQ(room.GetTileObjects()[0].y(), objects_before[0].y());
  EXPECT_EQ(room.GetTileObjects()[0].size(), objects_before[0].size());
  EXPECT_EQ(rom_.vector(), rom_before);
  EXPECT_EQ(rom_.dirty(), rom_dirty_before);
  EXPECT_EQ(mutations_, 0);
  EXPECT_EQ(placements_, 0);
  EXPECT_EQ(invalidations_, 0);
  EXPECT_EQ(selection_changes_, 0);
  EXPECT_TRUE(viewer_->object_interaction().GetSelectedObjectIndices().empty());

  // Moving and deleting the annotation does not touch the room either.
  tool.controller().set_tool(AnnotationTool::kSelect);
  DragTiles(7, 6, 20, 16);
  ASSERT_NE(tool.controller().Selected(), nullptr);
  core::AnnotationRect moved;
  ASSERT_TRUE(core::AnnotationBounds(*tool.controller().Selected(), &moved));
  EXPECT_NEAR(moved.x0, 16, 0.26);
  ASSERT_TRUE(tool.controller().DeleteSelected().ok());
  Frame();
  EXPECT_FALSE(RoomHasUnsavedState(room));
  EXPECT_EQ(rom_.vector(), rom_before);
  EXPECT_EQ(mutations_, 0);
  EXPECT_EQ(invalidations_, 0);

  // Annotation undo brings the mark back without a room edit.
  ASSERT_TRUE(tool.Undo().ok());
  EXPECT_EQ(tool.controller().store()->document().annotations.size(), 1u);
  EXPECT_FALSE(RoomHasUnsavedState(room));
  EXPECT_EQ(mutations_, 0);
}

TEST_F(DungeonRoomAnnotationTest, LeavingTheToolReturnsTheCanvasToRoomEditing) {
  Frame();
  Frame();
  AnnotationCanvasTool& tool = viewer_->annotation_tool();
  tool.set_active(true);
  tool.controller().set_tool(AnnotationTool::kRect);
  Frame();
  // While annotating, room canvas shortcuts (Delete and so on) are not the
  // room's.
  ImGui::GetIO().AddMousePosEvent(TileToScreen(30, 30).x,
                                  TileToScreen(30, 30).y);
  Frame();
  ImGui::GetIO().AddMouseButtonEvent(0, true);
  Frame();
  ImGui::GetIO().AddMouseButtonEvent(0, false);
  Frame();
  EXPECT_FALSE(viewer_->CanHandleRoomCanvasShortcut());

  DragTiles(3, 3, 12, 9);
  tool.SetNoteDraft("stays visible", core::AnnotationPriority::kNote);
  ASSERT_TRUE(tool.SaveNote().ok());
  Frame();
  tool.Stop();
  Frame();
  EXPECT_FALSE(tool.active());
  EXPECT_TRUE(tool.layer_visible());
  EXPECT_EQ(tool.controller().Visible().size(), 1u);

  // Control: the same drag now reaches the room's own selection tool. This
  // also proves the pointer in these tests really lands on the canvas.
  selection_changes_ = 0;
  DragTiles(3, 3, 12, 9);
  EXPECT_FALSE(tool.controller().has_pending());
  EXPECT_FALSE(viewer_->object_interaction().GetSelectedObjectIndices().empty())
      << "with Annotate off, a drag over the object selects it";
  EXPECT_GT(selection_changes_, 0);
  EXPECT_EQ(tool.controller().store()->document().annotations.size(), 1u);
}

TEST_F(DungeonRoomAnnotationTest, AProjectWithoutAFileLeavesTheToolOff) {
  project::YazeProject unsaved;
  viewer_->SetProject(&unsaved);
  Frame();
  AnnotationCanvasTool& tool = viewer_->annotation_tool();
  EXPECT_EQ(tool.controller().store(), nullptr);
  tool.set_active(true);
  EXPECT_FALSE(tool.active());
  viewer_->SetProject(nullptr);
  Frame();
  EXPECT_EQ(tool.controller().store(), nullptr);
}

}  // namespace
}  // namespace yaze::editor
