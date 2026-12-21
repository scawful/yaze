#include "app/editor/overworld/painting/tile_painting_manager.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/editor/overworld/painting/tile_brush_preview.h"
#include "app/editor/overworld/shape_presets.h"
#include "app/editor/overworld/ui/tiles/shape_presets_view.h"
#include "app/editor/registry/undo_manager.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/draw_sampling.h"
#include "core/expanded_overworld_terrain_document.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "test_utils/overworld_model_test_peer.h"

namespace yaze::editor {
namespace {

TEST(TileBrushPreviewTest, CrossingQuadrantKeepsTextureExtentAndPixelStride) {
  gfx::Arena::Get().ClearTextureQueue();
  const TileBrush brush{2, 2, {1, 2, 3, 4}};
  std::vector<uint8_t> atlas(128 * 16);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 128; ++x)
      atlas[y * 128 + x] = x / 16;
  }
  gfx::Bitmap preview;
  const gfx::SnesPalette palette(std::vector<uint16_t>{0, 1, 2, 3, 4});
  const auto crossing = BuildMapBrushPreview(brush, 31, 31, 0, 0, atlas);
  SyncMapBrushPreview(crossing, palette, preview);
  const int texture_width = preview.width();
  const int texture_height = preview.height();
  // An uploaded SDL texture cannot change dimensions through UpdateTexture.
  int texture_tag = 0;
  preview.set_texture(&texture_tag);
  gfx::Arena::Get().ClearTextureQueue();
  const auto inside = BuildMapBrushPreview(brush, 30, 30, 0, 0, atlas);
  SyncMapBrushPreview(inside, palette, preview);
  EXPECT_EQ(preview.width(), texture_width);
  EXPECT_EQ(preview.height(), texture_height);
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 32; ++x) {
      EXPECT_EQ(preview.vector()[y * preview.width() + x],
                brush.at(x / 16, y / 16));
    }
  }
  preview.set_texture(nullptr);
  gfx::Arena::Get().ClearTextureQueue();
}

TEST(TileBrushPreviewTest, CrossingFourMapsUsesEachDestinationGraphicsGroup) {
  const TileBrush brush{2, 2, {1, 2, 3, 4}};
  for (int my = 0; my < 2; ++my) {
    for (int mx = 0; mx < 2; ++mx) {
      const int group = 1 + mx + my * 2;
      std::vector<uint8_t> atlas(128 * 16);
      for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 128; ++x) {
          atlas[y * 128 + x] = group * 16 + x / 16;
        }
      }
      const auto piece = BuildMapBrushPreview(brush, 31, 31, mx, my, atlas);
      ASSERT_EQ(piece.width, 16);
      ASSERT_EQ(piece.height, 16);
      EXPECT_EQ(piece.tile_x, 31 + mx);
      EXPECT_EQ(piece.tile_y, 31 + my);
      const uint8_t expected = group * 16 + brush.at(mx, my);
      EXPECT_TRUE(std::all_of(piece.pixels.begin(), piece.pixels.end(),
                              [expected](uint8_t p) { return p == expected; }));
    }
  }
}

TEST(TileBrushPreviewTest, ClipsNegativeAnchorAndReadsAtlasRows) {
  const TileBrush brush{3, 2, {0, 1, 2, 3, 8, 9}};
  std::vector<uint8_t> atlas(128 * 32);
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 128; ++x) {
      atlas[y * 128 + x] = x / 16 + y / 16 * 8;
    }
  }
  const auto piece = BuildMapBrushPreview(brush, -1, -1, 0, 0, atlas);
  ASSERT_EQ(piece.width, 32);
  ASSERT_EQ(piece.height, 16);
  EXPECT_EQ(piece.tile_x, 0);
  EXPECT_EQ(piece.tile_y, 0);
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 32; ++x)
      EXPECT_EQ(piece.pixels[y * 32 + x], 8 + x / 16);
  }
  EXPECT_TRUE(BuildMapBrushPreview(brush, -1, -1, 1, 0, atlas).pixels.empty());
}

TEST(TileBrushPreviewTest, Tile16PixelsReadOneTileFromEachAreaBlockset) {
  // Two areas' blocksets (128 px wide = 8 tiles per row) that draw Tile16 9
  // differently: the pixels must come from the blockset that is passed.
  std::vector<uint8_t> area_a(128 * 32, 0x01);
  std::vector<uint8_t> area_b(128 * 32, 0x02);
  for (int row = 0; row < 16; ++row) {
    area_b[(16 + row) * 128 + 16 + row] = 0x0F;  // Tile 9 diagonal.
  }
  const auto a = Tile16PixelsFromBlockset(area_a, 9);
  const auto b = Tile16PixelsFromBlockset(area_b, 9);
  ASSERT_EQ(a.size(), 256u);
  ASSERT_EQ(b.size(), 256u);
  EXPECT_NE(a, b);
  EXPECT_EQ(b[0], 0x0F);
  EXPECT_EQ(b[1], 0x02);
  EXPECT_EQ(b[17], 0x0F);
  EXPECT_TRUE(Tile16PixelsFromBlockset(area_a, 16).empty());  // Past the end.
  EXPECT_TRUE(Tile16PixelsFromBlockset(area_a, -1).empty());
  EXPECT_TRUE(Tile16PixelsFromBlockset(area_a, 0, 100).empty());
}

TEST(TileBrushPreviewTest, InvalidSourceAndBrushAreBounded) {
  EXPECT_TRUE(BuildMapBrushPreview({}, 0, 0, 0, 0, {}).pixels.empty());
  const TileBrush brush{1, 1, {0xFFFF}};
  std::vector<uint8_t> atlas(128 * 16, 7);
  const auto piece = BuildMapBrushPreview(brush, 0, 0, 0, 0, atlas);
  ASSERT_EQ(piece.pixels.size(), 256u);
  EXPECT_TRUE(std::all_of(piece.pixels.begin(), piece.pixels.end(),
                          [](uint8_t p) { return p == 0; }));
  EXPECT_TRUE(BuildMapBrushPreview(brush, 0, 0, 0, 0, atlas, 1).pixels.empty());
}

// ---------------------------------------------------------------------------
// Test fixture providing minimal TilePaintingDependencies wiring.
//
// TilePaintingManager's public mode-toggling methods (ToggleBrushTool,
// ActivateFillTool) only dereference deps_.current_mode and call
// deps_.ow_map_canvas->SetUsageMode(). We wire those two pointers with a
// real Canvas + a local EditingMode. All other pointers are left null because
// mode toggling never touches them.
// ---------------------------------------------------------------------------
class TilePaintingManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    canvas_.Init("test_canvas", ImVec2(512, 512));
    current_mode_ = EditingMode::MOUSE;

    deps_.ow_map_canvas = &canvas_;
    deps_.current_mode = &current_mode_;

    callbacks_ = {};  // All callbacks null -- mode-toggle doesn't invoke them.
    manager_ = std::make_unique<TilePaintingManager>(deps_, callbacks_);
  }

  gui::Canvas canvas_;
  EditingMode current_mode_;
  TilePaintingDependencies deps_{};
  TilePaintingCallbacks callbacks_{};
  std::unique_ptr<TilePaintingManager> manager_;
};

// ===========================================================================
// ToggleBrushTool
// ===========================================================================

TEST_F(TilePaintingManagerTest, ToggleBrushFromMouseSwitchesToDrawTile) {
  current_mode_ = EditingMode::MOUSE;
  manager_->ToggleBrushTool();
  EXPECT_EQ(current_mode_, EditingMode::DRAW_TILE);
}

TEST_F(TilePaintingManagerTest, ToggleBrushFromDrawTileSwitchesToMouse) {
  current_mode_ = EditingMode::DRAW_TILE;
  manager_->ToggleBrushTool();
  EXPECT_EQ(current_mode_, EditingMode::MOUSE);
}

TEST_F(TilePaintingManagerTest, ToggleBrushFromFillTileSwitchesToDrawTile) {
  // Non-DRAW_TILE mode should switch to DRAW_TILE.
  current_mode_ = EditingMode::FILL_TILE;
  manager_->ToggleBrushTool();
  EXPECT_EQ(current_mode_, EditingMode::DRAW_TILE);
}

TEST_F(TilePaintingManagerTest, ToggleBrushRoundTrips) {
  current_mode_ = EditingMode::MOUSE;
  manager_->ToggleBrushTool();
  EXPECT_EQ(current_mode_, EditingMode::DRAW_TILE);
  manager_->ToggleBrushTool();
  EXPECT_EQ(current_mode_, EditingMode::MOUSE);
}

// ===========================================================================
// ActivateFillTool
// ===========================================================================

TEST_F(TilePaintingManagerTest, ActivateFillFromDrawTileSwitchesToFill) {
  current_mode_ = EditingMode::DRAW_TILE;
  manager_->ActivateFillTool();
  EXPECT_EQ(current_mode_, EditingMode::FILL_TILE);
}

TEST_F(TilePaintingManagerTest, ActivateFillFromFillSwitchesToDrawTile) {
  current_mode_ = EditingMode::FILL_TILE;
  manager_->ActivateFillTool();
  EXPECT_EQ(current_mode_, EditingMode::DRAW_TILE);
}

TEST_F(TilePaintingManagerTest, ActivateFillFromMouseSwitchesToFill) {
  current_mode_ = EditingMode::MOUSE;
  manager_->ActivateFillTool();
  EXPECT_EQ(current_mode_, EditingMode::FILL_TILE);
}

TEST_F(TilePaintingManagerTest, ActivateFillRoundTrips) {
  current_mode_ = EditingMode::DRAW_TILE;
  manager_->ActivateFillTool();
  EXPECT_EQ(current_mode_, EditingMode::FILL_TILE);
  manager_->ActivateFillTool();
  EXPECT_EQ(current_mode_, EditingMode::DRAW_TILE);
}

TEST_F(TilePaintingManagerTest,
       ToggleAndFillClearEntityEditModeAndInvokeHostCleanupCallbacks) {
  EntityEditMode entity_mode = EntityEditMode::ENTRANCES;
  int drag_cancels = 0;
  int annotation_stops = 0;
  int split_syncs = 0;
  std::vector<EditingMode> delegated_modes;

  deps_.entity_edit_mode = &entity_mode;
  callbacks_.cancel_entity_drag = [&] {
    ++drag_cancels;
  };
  callbacks_.stop_annotations = [&] {
    ++annotation_stops;
  };
  callbacks_.sync_split_canvas_settings = [&] {
    ++split_syncs;
  };
  manager_ = std::make_unique<TilePaintingManager>(deps_, callbacks_);

  manager_->ToggleBrushTool();
  EXPECT_EQ(current_mode_, EditingMode::DRAW_TILE);
  EXPECT_EQ(entity_mode, EntityEditMode::NONE);
  EXPECT_EQ(drag_cancels, 1);
  EXPECT_EQ(annotation_stops, 1);
  EXPECT_EQ(split_syncs, 1);

  entity_mode = EntityEditMode::ITEMS;
  manager_->ActivateFillTool();
  EXPECT_EQ(current_mode_, EditingMode::FILL_TILE);
  EXPECT_EQ(entity_mode, EntityEditMode::NONE);
  EXPECT_EQ(drag_cancels, 2);
  EXPECT_EQ(annotation_stops, 2);
  EXPECT_EQ(split_syncs, 2);

  // When set_editing_mode is wired, mode switches delegate there directly.
  callbacks_.set_editing_mode = [&](EditingMode m) {
    current_mode_ = m;
    delegated_modes.push_back(m);
  };
  manager_ = std::make_unique<TilePaintingManager>(deps_, callbacks_);
  manager_->ToggleBrushTool();
  EXPECT_EQ(delegated_modes,
            (std::vector<EditingMode>{EditingMode::DRAW_TILE}));
}

// Exercise real canvas input and the production mutation path with synthetic
// world tiles. No ROM file or renderer is needed for these gesture tests.
class TilePaintingManagerGestureTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gfx::Arena::Get().ClearTextureQueue();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800, 600);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigInputTrickleEventQueue = false;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    canvas_.Init("PaintGestureCanvas", ImVec2(256, 256));
    canvas_.GetConfig().is_draggable = false;
    overworld_ = std::make_unique<zelda3::Overworld>(&rom_);
    zelda3::OverworldModelTestPeer::InitializeMapSlots(
        *overworld_, zelda3::kNumOverworldMaps);
    auto& tiles = *overworld_->mutable_map_tiles();
    tiles.light_world.assign(256, std::vector<uint16_t>(256, 0));
    tiles.dark_world = tiles.light_world;
    tiles.special_world = tiles.light_world;
    tiles.light_world[0][0] = 1;
    tiles.light_world[1][0] = 2;
    initial_tiles_ = tiles;

    blockset_.tile_size = {16, 16};
    blockset_.map_size = {5, 1};
    std::vector<uint8_t> atlas_pixels(80 * 16);
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 80; ++x) {
        atlas_pixels[y * 80 + x] = (x / 16) * 0x11;
      }
    }
    blockset_.atlas.Create(80, 16, 8, atlas_pixels);
    ASSERT_TRUE(blockset_.atlas.is_active());
    maps_ =
        std::make_unique<std::array<gfx::Bitmap, zelda3::kExpandedMapCount>>();
    initial_pixels_.assign(512 * 512, 0);
    InitializeMapBitmap(0);

    TilePaintingDependencies deps;
    deps.ow_map_canvas = &canvas_;
    deps.overworld = overworld_.get();
    deps.maps_bmp = maps_.get();
    deps.tile16_blockset = &blockset_;
    deps.current_tile16 = &current_tile_;
    deps.selected_tile16_ids = &selected_ids_;
    deps.current_map = &current_map_;
    deps.current_world = &current_world_;
    deps.current_mode = &current_mode_;
    deps.rom = &rom_;
    TilePaintingCallbacks callbacks;
    callbacks.create_undo_point = [this](int map, int world, int x, int y,
                                         int old_id) {
      undo_points_.push_back({map, world, x, y, old_id});
    };
    callbacks.cancel_paint_operation = [this] {
      ++cancel_count_;
    };
    callbacks.finalize_paint_operation = [this] {
      ++finalize_count_;
    };
    callbacks.refresh_overworld_map_on_demand = [this](int map) {
      ++refresh_count_;
      refreshed_maps_.push_back(map);
    };
    callbacks.scroll_blockset_to_current_tile = [] {
    };
    callbacks.request_tile16_selection = [this](int tile_id) {
      current_tile_ = tile_id;
    };
    select_map_hook_ = [this](int map) {
      current_map_ = map;
    };
    callbacks.select_map_for_editing = [this](int map) {
      selected_maps_.push_back(map);
      if (select_map_hook_) {
        select_map_hook_(map);
      }
    };
    callbacks.is_project_tile = [this](int world, int x, int y) {
      return project_document_ && world == 2 && x >= 0 && x < 256 && y >= 128 &&
             y < 256;
    };
    callbacks.read_project_tile = [this](int, int x, int y) {
      return project_document_->tile(x, y - 128);
    };
    callbacks.paint_project_pattern = [this](const TileBrush& brush, int x,
                                             int y, int width, int height,
                                             bool finalize) -> absl::Status {
      ++project_paint_calls_;
      if (project_write_error_)
        return absl::FailedPreconditionError("Fixture project write refused");
      for (int id : brush.tile_ids) {
        if (id >= project_document_->profile().tile_count)
          return absl::OutOfRangeError("Fixture tile is outside project atlas");
      }
      if (!project_document_->stroke_active()) {
        auto status = project_document_->BeginStroke();
        if (!status.ok())
          return status;
      }
      for (int dy = 0; dy < height; ++dy) {
        for (int dx = 0; dx < width; ++dx) {
          if (x + dx < 0 || x + dx >= 256 || y + dy < 128 || y + dy >= 256)
            continue;
          auto status = project_document_->Paint(
              x + dx, y + dy - 128,
              brush.at(dx % brush.width, dy % brush.height));
          if (!status.ok())
            return status;
        }
      }
      if (finalize)
        FinishProjectPaint();
      return absl::OkStatus();
    };
    callbacks.finalize_project_paint = [this] {
      FinishProjectPaint();
    };
    callbacks.project_tile_atlas = [this](int) {
      return &blockset_.atlas;
    };
    callbacks.allocated_rows = [this](int world) {
      return world == 2 && !project_document_ ? 4 : 8;
    };
    callbacks.canvas_layout = [this]() {
      return OverworldCanvasLayout(layout_mode_);
    };
    callbacks.is_event_overlay_edit_mode = [this] {
      return event_edit_;
    };
    callbacks.is_event_overlay_preview_enabled = [this] {
      return event_preview_;
    };
    callbacks.paint_event_overlay_tile = [this](int, int, int, uint16_t) {
      ++event_writes_;
      return absl::OkStatus();
    };
    callbacks.show_toast = [this](const std::string& message, ToastType type) {
      toasts_.emplace_back(message, type);
    };
    manager_ = std::make_unique<TilePaintingManager>(deps, callbacks);

    // Establish the window before delivering input to its canvas item.
    Frame(ImVec2(-100, -100));
    Frame(ImVec2(-100, -100));
  }

  void TearDown() override {
    gfx::Arena::Get().ClearTextureQueue();
    if (manager_ && DestinationTexture().texture() == &texture_tag_)
      DestinationTexture().set_texture(nullptr);
    manager_.reset();
    ImGui::DestroyContext(context_);
  }

  void Frame(ImVec2 mouse, bool left_down = false, bool right_down = false,
             const std::function<void()>& after_draw = {}) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, left_down);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, right_down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(80, 40), ImGuiCond_Always);
    ImGui::SetNextWindowSize(host_size_, ImGuiCond_Always);
    ImGui::Begin("PaintGestureHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    canvas_.DrawBackground(ImVec2(256, 256));
    if (suspend_canvas_gestures_) {
      manager_->SuspendCanvasGestures();
    } else {
      manager_->CheckForOverworldEdits();
    }
    if (after_draw) {
      after_draw();
    }
    ImGui::End();
    ImGui::Render();
  }

  ImVec2 At(float x, float y) const {
    return ImVec2(canvas_.zero_point().x + x, canvas_.zero_point().y + y);
  }

  ImVec2 Outside() const { return At(-60, 112); }

  // The fixture owns these non-const model and preview objects. Give page
  // zero its own 128px atlas, distinct from the 80px pinned atlas.
  void BindDestinationGraphics() {
    auto* map = overworld_->mutable_overworld_map(0);
    auto& pixels =
        const_cast<std::vector<uint8_t>&>(map->current_tile16_blockset());
    pixels.resize(128 * 16);
    for (int y = 0; y < 16; ++y)
      for (int x = 0; x < 128; ++x)
        pixels[y * 128 + x] = x / 16;
    *map->mutable_current_palette() =
        gfx::SnesPalette(std::vector<uint16_t>{0, 1, 2, 3, 4, 5, 6, 7});
  }
  int texture_tag_ = 0;
  gfx::Bitmap& DestinationTexture() {
    return const_cast<gfx::Bitmap&>(manager_->map_brush_preview(0));
  }

  void InitializeMapBitmap(int map) {
    (*maps_)[map].Create(512, 512, 8, initial_pixels_);
    ASSERT_TRUE((*maps_)[map].is_active());
    (*maps_)[map].set_modified(false);
  }

  void SetView(float scale, ImVec2 world_origin) {
    canvas_.set_global_scale(scale);
    canvas_.set_scrolling(
        ImVec2(-world_origin.x * scale, -world_origin.y * scale));
  }

  ImVec2 AtWorld(float x, float y) const {
    return At(x * canvas_.global_scale() + canvas_.scrolling().x,
              y * canvas_.global_scale() + canvas_.scrolling().y);
  }

  // Populate four distinct IDs and select them through the same right-drag
  // used by the editor. This supports both a 2x2 pattern and a 4x1 strip.
  void SelectFourTileBrush(int width = 2, int height = 2) {
    ASSERT_EQ(width * height, 4);
    auto& world = overworld_->mutable_map_tiles()->light_world;
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        world[x][y] = y * width + x + 1;
      }
    }
    initial_tiles_ = *overworld_->mutable_map_tiles();
    const ImVec2 start = AtWorld(8, 8);
    const ImVec2 end = AtWorld((width - 1) * 16 + 8, (height - 1) * 16 + 8);
    Frame(start);
    Frame(start, false, true);
    Frame(end, false, true);
    Frame(end);
    ASSERT_TRUE(canvas_.select_rect_active());
    ASSERT_EQ(selected_ids_, (std::vector<int>{1, 2, 3, 4}));
    ExpectBrush(width, height, {1, 2, 3, 4});
    ExpectUnchanged();
  }

  void ExpectBrush(int width, int height, const std::vector<int>& ids) {
    const auto* brush = manager_->selection_brush();
    ASSERT_NE(brush, nullptr);
    EXPECT_EQ(brush->width, width);
    EXPECT_EQ(brush->height, height);
    EXPECT_EQ(brush->tile_ids, ids);
  }

  absl::Status PasteAt(ImVec2 mouse, const TileBrush& brush) {
    absl::Status result = absl::UnknownError("Paste callback did not run");
    Frame(mouse, false, false, [&] { result = manager_->PasteBrush(brush); });
    return result;
  }

  void ClickWorld(float x, float y) {
    const ImVec2 mouse = AtWorld(x, y);
    Frame(mouse);
    Frame(mouse, true);
    ASSERT_TRUE(canvas_.IsMouseHovering());
    Frame(mouse);
  }

  void ExpectPreview(float x, float y, float last_x, float last_y) {
    const auto points = canvas_.selected_points();
    ASSERT_EQ(points.size(), 2);
    EXPECT_FLOAT_EQ(points[0].x, x);
    EXPECT_FLOAT_EQ(points[0].y, y);
    EXPECT_FLOAT_EQ(points[1].x, last_x);
    EXPECT_FLOAT_EQ(points[1].y, last_y);
  }

  void SelectTwoTileBrush() {
    Frame(At(8, 8));
    Frame(At(8, 8), false, true);
    Frame(At(24, 8), false, true);
    Frame(At(24, 8));
    ASSERT_TRUE(canvas_.select_rect_active());
    ASSERT_EQ(selected_ids_, (std::vector<int>{1, 2}));
    ExpectUnchanged();
  }

  void ExpectUnchanged() {
    const auto& tiles = *overworld_->mutable_map_tiles();
    EXPECT_EQ(tiles.light_world, initial_tiles_.light_world);
    EXPECT_EQ(tiles.dark_world, initial_tiles_.dark_world);
    EXPECT_EQ(tiles.special_world, initial_tiles_.special_world);
    EXPECT_EQ((*maps_)[0].vector(), initial_pixels_);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_TRUE(undo_points_.empty());
    EXPECT_EQ(finalize_count_, 0);
    EXPECT_EQ(refresh_count_, 0);
  }

  void EnableProjectTerrain() {
    core::LyraTerrainProfile profile;
    profile.tile_count = 5;
    profile.tile16_definition_fingerprint = "fixture:tiles";
    profile.graphics_fingerprint = "fixture:gfx";
    profile.palette_fingerprint = "fixture:palette";
    profile.animation_fingerprint = "fixture:animation";
    auto created = core::LyraTerrainDocument::Create(profile);
    ASSERT_TRUE(created.ok());
    project_document_ =
        std::make_unique<core::LyraTerrainDocument>(std::move(*created));
    current_world_ = 2;
    current_map_ = 0xA0;
    SetView(1.0f, ImVec2(0, 2048));
  }

  void FinishProjectPaint() {
    if (!project_document_ || !project_document_->stroke_active())
      return;
    auto stroke = project_document_->EndStroke();
    ASSERT_TRUE(stroke.ok());
    if (!stroke->empty())
      project_strokes_.push_back(std::move(*stroke));
  }

  void SelectProjectSeamBrush(float scale) {
    ASSERT_NE(project_document_, nullptr);
    ASSERT_TRUE(project_document_->BeginStroke().ok());
    for (int y = 0; y < 2; ++y) {
      for (int x = 0; x < 2; ++x) {
        ASSERT_TRUE(
            project_document_->Paint(31 + x, 31 + y, y * 2 + x + 1).ok());
      }
    }
    ASSERT_TRUE(project_document_->EndStroke().ok());
    project_document_->MarkSaved();
    SetView(scale, ImVec2(448, 2496));
    const ImVec2 start = AtWorld(31 * 16 + 8, 159 * 16 + 8);
    const ImVec2 end = AtWorld(32 * 16 + 8, 160 * 16 + 8);
    Frame(start);
    Frame(start, false, true);
    Frame(end, false, true);
    Frame(end);
    ASSERT_TRUE(canvas_.select_rect_active());
    ExpectBrush(2, 2, {1, 2, 3, 4});
    EXPECT_EQ(selected_ids_, (std::vector<int>{1, 2, 3, 4}));
    EXPECT_FALSE(project_document_->dirty());
    EXPECT_TRUE(project_strokes_.empty());
    ExpectUnchanged();
  }

  ImGuiContext* context_ = nullptr;
  ImVec2 host_size_ = ImVec2(400, 400);
  gui::Canvas canvas_;
  Rom rom_;
  std::unique_ptr<zelda3::Overworld> overworld_;
  std::unique_ptr<std::array<gfx::Bitmap, zelda3::kExpandedMapCount>> maps_;
  gfx::Tilemap blockset_{};
  zelda3::OverworldMapTiles initial_tiles_;
  std::vector<uint8_t> initial_pixels_;
  std::vector<int> selected_ids_;
  std::vector<std::array<int, 5>> undo_points_;
  std::vector<int> refreshed_maps_;
  std::vector<int> selected_maps_;
  std::function<void(int)> select_map_hook_;
  int current_tile_ = 2;
  int current_map_ = 0;
  int current_world_ = 0;
  EditingMode current_mode_ = EditingMode::DRAW_TILE;
  int finalize_count_ = 0;
  int cancel_count_ = 0;
  int refresh_count_ = 0;
  bool suspend_canvas_gestures_ = false;
  bool event_edit_ = false;
  bool event_preview_ = false;
  int event_writes_ = 0;
  std::unique_ptr<core::LyraTerrainDocument> project_document_;
  std::vector<core::LyraTerrainStroke> project_strokes_;
  int project_paint_calls_ = 0;
  bool project_write_error_ = false;
  OverworldCanvasLayoutMode layout_mode_ =
      OverworldCanvasLayoutMode::kSingleWorld;
  std::vector<std::pair<std::string, ToastType>> toasts_;
  std::unique_ptr<TilePaintingManager> manager_;
};

TEST_F(TilePaintingManagerGestureTest,
       DragonShipQuadrantsPickCaptureAndPasteAtZoomAndPan) {
  for (float scale : {0.5f, 1.0f, 2.0f}) {
    SCOPED_TRACE(scale);
    canvas_.ClearSelection();
    auto& world = overworld_->mutable_map_tiles()->light_world;
    for (int y = 0; y < 2; ++y) {
      for (int x = 0; x < 2; ++x)
        world[31 + x][223 + y] = 1 + x + y * 2;
    }
    SetView(scale, ImVec2(464, 3536));
    current_map_ = 0x30;
    for (int y = 0; y < 2; ++y) {
      for (int x = 0; x < 2; ++x) {
        Frame(AtWorld(504 + x * 16, 3576 + y * 16), false, false,
              [&] { EXPECT_TRUE(manager_->PickTile16FromHoveredCanvas()); });
        EXPECT_EQ(current_tile_, 1 + x + y * 2);
      }
    }
    Frame(AtWorld(504, 3576));
    Frame(AtWorld(504, 3576), false, true);
    Frame(AtWorld(520, 3592), false, true);
    Frame(AtWorld(520, 3592));
    ASSERT_NE(manager_->selection_brush(), nullptr);
    const TileBrush captured = *manager_->selection_brush();
    EXPECT_EQ(captured.tile_ids, (std::vector<int>{1, 2, 3, 4}));
    Frame(AtWorld(536, 3608));
    ExpectPreview(528, 3600, 544, 3616);
    EXPECT_EQ(manager_->selection_brush()->tile_ids, captured.tile_ids);
    for (int y = 225; y <= 226; ++y) {
      for (int x = 33; x <= 34; ++x)
        world[x][y] = 0;
    }
    Frame(AtWorld(536, 3608), false, false,
          [&] { EXPECT_TRUE(manager_->PasteBrush(captured).ok()); });
    for (int y = 0; y < 2; ++y) {
      for (int x = 0; x < 2; ++x)
        EXPECT_EQ(world[33 + x][225 + y], captured.at(x, y));
    }
    EXPECT_EQ(current_map_, 0x39);
  }
}

TEST_F(TilePaintingManagerGestureTest,
       ProjectRectangleCapturesAndStampsAcrossNeighboringMaps) {
  EnableProjectTerrain();
  SelectProjectSeamBrush(1.0f);
  SetView(1.0f, ImVec2(448, 3008));
  ClickWorld(504, 3064);
  ExpectBrush(2, 2, {1, 2, 3, 4});
  ExpectPreview(496, 3056, 512, 3072);
  EXPECT_EQ(*project_document_->tile(31, 63), 1);
  EXPECT_EQ(*project_document_->tile(32, 63), 2);
  EXPECT_EQ(*project_document_->tile(31, 64), 3);
  EXPECT_EQ(*project_document_->tile(32, 64), 4);
  ASSERT_EQ(project_strokes_.size(), 1u);
  EXPECT_EQ(project_strokes_[0].changes.size(), 4u);
  EXPECT_TRUE(project_document_->dirty());
  EXPECT_TRUE(project_document_->ApplyStroke(project_strokes_[0], true).ok());
  EXPECT_FALSE(project_document_->dirty());
  EXPECT_TRUE(project_document_->ApplyStroke(project_strokes_[0], false).ok());
  EXPECT_EQ(*project_document_->tile(32, 64), 4);
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest,
       ProjectCaptureAndPasteRetainWorldCoordinatesAtEveryZoom) {
  for (float scale : {0.5f, 1.0f, 2.0f}) {
    SCOPED_TRACE(scale);
    canvas_.ClearSelection();
    project_strokes_.clear();
    EnableProjectTerrain();
    SelectProjectSeamBrush(scale);
    const TileBrush captured = *manager_->selection_brush();
    SetView(scale, ImVec2(448, 3008));
    ASSERT_TRUE(PasteAt(AtWorld(504, 3064), captured).ok());
    EXPECT_EQ(*project_document_->tile(31, 63), 1);
    EXPECT_EQ(*project_document_->tile(32, 64), 4);
    ASSERT_EQ(project_strokes_.size(), 1u);
    EXPECT_EQ(project_strokes_[0].changes.size(), 4u);
    ExpectBrush(2, 2, {1, 2, 3, 4});
    ExpectUnchanged();
  }
}

TEST_F(TilePaintingManagerGestureTest,
       ProjectFillRepeatsCapturedPatternWithinOneScreen) {
  EnableProjectTerrain();
  SelectProjectSeamBrush(1.0f);
  SetView(1.0f, ImVec2(0, 3072));
  current_mode_ = EditingMode::FILL_TILE;
  ClickWorld(8, 3080);
  for (int y = 64; y < 96; ++y) {
    for (int x = 0; x < 32; ++x) {
      EXPECT_EQ(*project_document_->tile(x, y), (y % 2) * 2 + x % 2 + 1);
    }
  }
  EXPECT_EQ(*project_document_->tile(32, 64), 0);
  EXPECT_EQ(*project_document_->tile(0, 63), 0);
  EXPECT_EQ(*project_document_->tile(0, 96), 0);
  ASSERT_EQ(project_strokes_.size(), 1u);
  EXPECT_EQ(project_strokes_[0].changes.size(), 1024u);
  EXPECT_TRUE(project_document_->ApplyStroke(project_strokes_[0], true).ok());
  EXPECT_FALSE(project_document_->dirty());
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest,
       LegacyCapturedBrushPastesIntoProjectAndClipsAtBF) {
  SelectFourTileBrush();
  const TileBrush captured = *manager_->selection_brush();
  EnableProjectTerrain();
  SetView(1.0f, ImVec2(3968, 3968));
  ASSERT_TRUE(PasteAt(AtWorld(4095, 4095), captured).ok());
  EXPECT_EQ(*project_document_->tile(255, 127), 1);
  EXPECT_EQ(*project_document_->tile(0, 0), 0);
  ASSERT_EQ(project_strokes_.size(), 1u);
  EXPECT_EQ(project_strokes_[0].changes.size(), 1u);
  ExpectBrush(2, 2, {1, 2, 3, 4});
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest,
       ProjectPastePropagatesRefusalWithoutFallingBackToRom) {
  EnableProjectTerrain();
  project_write_error_ = true;
  auto status = PasteAt(AtWorld(8, 2056), TileBrush{2, 1, {1, 2}});
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  project_write_error_ = false;
  status = PasteAt(AtWorld(8, 2056), TileBrush{2, 1, {1, 5}});
  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange);
  EXPECT_EQ(project_paint_calls_, 2);
  EXPECT_EQ(*project_document_->tile(0, 0), 0);
  EXPECT_FALSE(project_document_->dirty());
  EXPECT_TRUE(project_strokes_.empty());
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest,
       ProjectAndLegacyGesturesCannotTransferAcrossStorageBoundary) {
  EnableProjectTerrain();
  current_map_ = 0x98;
  InitializeMapBitmap(current_map_);
  SetView(1.0f, ImVec2(0, 1920));
  const ImVec2 legacy = AtWorld(8, 2040);
  const ImVec2 project = AtWorld(8, 2056);
  Frame(legacy);
  Frame(legacy, true);
  ASSERT_EQ(undo_points_.size(), 1u);
  Frame(project, true);
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(project_paint_calls_, 0);
  Frame(AtWorld(24, 2040), true);
  Frame(AtWorld(24, 2040));
  EXPECT_EQ(undo_points_.size(), 1u);

  const auto legacy_after = overworld_->mutable_map_tiles()->special_world;
  rom_.ClearDirty();
  Frame(project);
  Frame(project, true);
  Frame(AtWorld(24, 2040), true);
  ASSERT_EQ(project_strokes_.size(), 1u);
  Frame(AtWorld(24, 2056), true);
  Frame(AtWorld(24, 2056));
  EXPECT_EQ(project_paint_calls_, 1);
  EXPECT_EQ(*project_document_->tile(0, 0), 2);
  EXPECT_EQ(*project_document_->tile(1, 0), 0);
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world, legacy_after);
  EXPECT_EQ(undo_points_.size(), 1u);
  EXPECT_FALSE(rom_.dirty());

  // Only a fresh press may acquire the project destination again.
  ClickWorld(24, 2056);
  EXPECT_EQ(*project_document_->tile(1, 0), 2);
  EXPECT_EQ(project_strokes_.size(), 2u);
}

TEST_F(TilePaintingManagerGestureTest,
       LegacyPatternClipsProjectCellsEvenWhenBrushOverlapsBoundary) {
  EnableProjectTerrain();
  current_map_ = 0x98;
  InitializeMapBitmap(current_map_);
  SetView(1.0f, ImVec2(0, 1920));
  ASSERT_TRUE(PasteAt(AtWorld(8, 2040), TileBrush{1, 2, {1, 2}}).ok());
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world[0][127], 1);
  EXPECT_EQ(*project_document_->tile(0, 0), 0);
  EXPECT_EQ(project_paint_calls_, 0);
  EXPECT_TRUE(project_strokes_.empty());
  EXPECT_EQ(undo_points_.size(), 1u);
  EXPECT_EQ(finalize_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       ProjectDragDepartureCannotBridgeOnHeldReentry) {
  for (bool outside_document : {false, true}) {
    SCOPED_TRACE(outside_document);
    project_strokes_.clear();
    project_paint_calls_ = 0;
    EnableProjectTerrain();
    SetView(1.0f, ImVec2(3968, 2048));
    const ImVec2 start = AtWorld(4088, 2056);
    const ImVec2 reentry = AtWorld(4088, 2088);
    Frame(start);
    Frame(start, true);
    ASSERT_EQ(project_paint_calls_, 1);
    ASSERT_TRUE(project_document_->stroke_active());

    // Both an occluded/outside canvas and an out-of-document tile inside the
    // canvas must end interpolation before a distant held reentry.
    Frame(outside_document ? AtWorld(4104, 2056) : Outside(), true);
    EXPECT_EQ(canvas_.IsMouseHovering(), outside_document);
    ASSERT_EQ(project_strokes_.size(), 1u);
    EXPECT_FALSE(project_document_->stroke_active());
    Frame(reentry, true);
    Frame(reentry);
    EXPECT_EQ(project_paint_calls_, 1);
    EXPECT_EQ(*project_document_->tile(255, 0), 2);
    EXPECT_EQ(*project_document_->tile(255, 1), 0);
    EXPECT_EQ(*project_document_->tile(255, 2), 0);

    Frame(reentry, true);
    Frame(reentry);
    EXPECT_EQ(project_strokes_.size(), 2u);
    EXPECT_EQ(*project_document_->tile(255, 2), 2);
    ExpectUnchanged();
  }
}

TEST_F(TilePaintingManagerGestureTest,
       OutsideClickAndDragLeaveActiveBrushUntouched) {
  SelectTwoTileBrush();
  Frame(Outside(), true);
  Frame(At(-60, 160), true);
  Frame(At(-60, 160));
  EXPECT_FALSE(canvas_.IsMouseHovering());
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest,
       DragStartingOutsideCannotStampAfterEnteringCanvas) {
  SelectTwoTileBrush();
  Frame(Outside(), true);
  Frame(At(128, 128), true);
  Frame(At(160, 128), true);
  Frame(At(160, 128));
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest, CanvasClickAndDragStampSelectedTiles) {
  SelectTwoTileBrush();
  Frame(At(128, 128));
  Frame(At(128, 128), true);
  ASSERT_TRUE(canvas_.IsMouseHovering());
  Frame(At(160, 128), true);
  Frame(At(160, 128));

  const auto& world = overworld_->mutable_map_tiles()->light_world;
  EXPECT_EQ(world[8][8], 1);
  EXPECT_EQ(world[9][8], 2);
  EXPECT_EQ(world[10][8], 1);
  EXPECT_EQ(world[11][8], 2);
  EXPECT_EQ(world[0][0], 1);
  EXPECT_EQ(world[1][0], 2);
  EXPECT_EQ((*maps_)[0].vector()[128 * 512 + 128], 0x11);
  EXPECT_EQ((*maps_)[0].vector()[128 * 512 + 144], 0x22);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(undo_points_.size(), 4);
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(refresh_count_, 2);
}

TEST_F(TilePaintingManagerGestureTest,
       CanvasDragPausesOutsideAndResumesOnReturn) {
  SelectTwoTileBrush();
  Frame(At(128, 128));
  Frame(At(128, 128), true);
  const auto after_click = overworld_->mutable_map_tiles()->light_world;
  const auto pixels_after_click = (*maps_)[0].vector();
  ASSERT_EQ(undo_points_.size(), 2);

  Frame(Outside(), true);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world, after_click);
  EXPECT_EQ((*maps_)[0].vector(), pixels_after_click);
  EXPECT_EQ(undo_points_.size(), 2);
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_EQ(refresh_count_, 1);

  Frame(At(160, 128), true);
  Frame(At(160, 128));
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[10][8], 1);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[11][8], 2);
  EXPECT_EQ(undo_points_.size(), 4);
  EXPECT_EQ(finalize_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       ReleaseOutsideDoesNotAuthorizeNextOutsideDrag) {
  SelectTwoTileBrush();
  Frame(At(128, 128));
  Frame(At(128, 128), true);
  Frame(Outside());
  const auto after_click = overworld_->mutable_map_tiles()->light_world;
  const auto pixels_after_click = (*maps_)[0].vector();
  ASSERT_EQ(undo_points_.size(), 2);
  rom_.ClearDirty();

  Frame(Outside(), true);
  Frame(At(160, 128), true);
  Frame(At(160, 128));
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world, after_click);
  EXPECT_EQ((*maps_)[0].vector(), pixels_after_click);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(undo_points_.size(), 2);
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(refresh_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest, OutsideDragCannotPaintSingleTiles) {
  ASSERT_FALSE(canvas_.select_rect_active());
  Frame(Outside(), true);
  Frame(At(128, 128), true);
  Frame(At(160, 128), true);
  Frame(At(160, 128));
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest,
       SuspendedLegacyStrokeCannotAuthorizeProjectOriginDrag) {
  SelectTwoTileBrush();
  current_world_ = 2;
  current_map_ = 0x98;
  InitializeMapBitmap(current_map_);
  // Show the last ROM-backed row and the first project-terrain row in the
  // same canvas. Only the production input dispatcher changes at Y=2048.
  SetView(1.0f, ImVec2(0, 1920));
  const ImVec2 legacy_start = AtWorld(128, 2000);
  const ImVec2 project_cell = AtWorld(128, 2080);
  const ImVec2 legacy_return = AtWorld(160, 2000);
  Frame(legacy_start);
  Frame(legacy_start, true);
  ASSERT_EQ(undo_points_.size(), 2u);
  ASSERT_EQ(finalize_count_, 0);
  const auto after_legacy_press =
      overworld_->mutable_map_tiles()->special_world;
  const auto pixels_after_legacy_press = (*maps_)[0x98].vector();

  // The legacy handler does not see the release or next press: the lower
  // Special World rows dispatch those frames to the project terrain owner.
  suspend_canvas_gestures_ = true;
  Frame(project_cell, true);
  EXPECT_EQ(finalize_count_, 1);
  Frame(project_cell);
  Frame(project_cell, true);
  ExpectBrush(2, 1, {1, 2});
  rom_.ClearDirty();

  suspend_canvas_gestures_ = false;
  Frame(legacy_return, true);
  Frame(AtWorld(192, 2000), true);
  Frame(AtWorld(192, 2000));
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world, after_legacy_press);
  EXPECT_EQ((*maps_)[0x98].vector(), pixels_after_legacy_press);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(undo_points_.size(), 2u);
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(refresh_count_, 1);
  ExpectBrush(2, 1, {1, 2});

  // A new press actually owned by the legacy canvas still stamps the saved
  // brush, proving suspension did not disable editing or erase the pattern.
  Frame(legacy_return);
  Frame(legacy_return, true);
  Frame(legacy_return);
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world[10][125], 1);
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world[11][125], 2);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(undo_points_.size(), 4u);
  EXPECT_EQ(finalize_count_, 2);
}

TEST_F(TilePaintingManagerGestureTest, CanvasSingleTileClickAndDragStillPaint) {
  Frame(At(128, 128));
  Frame(At(128, 128), true);
  Frame(At(160, 128), true);
  Frame(At(160, 128));
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[8][8], 2);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[10][8], 2);
  EXPECT_EQ((*maps_)[0].vector()[128 * 512 + 128], 0x22);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(undo_points_.size(), 2);
}

TEST_F(TilePaintingManagerGestureTest, FillOnlyRespondsToCanvasClick) {
  current_mode_ = EditingMode::FILL_TILE;
  Frame(Outside(), true);
  Frame(At(128, 128), true);
  Frame(At(128, 128));
  ExpectUnchanged();

  Frame(At(128, 128), true);
  Frame(At(128, 128));
  const auto& world = overworld_->mutable_map_tiles()->light_world;
  for (int x = 0; x < 32; ++x) {
    for (int y = 0; y < 32; ++y) {
      ASSERT_EQ(world[x][y], 2) << "Tile " << x << "," << y;
    }
  }
  EXPECT_EQ(world[32][0], 0);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(undo_points_.size(), 1023);
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(refresh_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       FillDistantMapRepeatsCapturedSourceInsteadOfDestination) {
  SelectFourTileBrush();
  InitializeMapBitmap(9);
  auto& world = overworld_->mutable_map_tiles()->light_world;
  // The cursor destination contains the reverse of the selected pattern.
  world[34][34] = 4;
  world[35][34] = 3;
  world[34][35] = 2;
  world[35][35] = 1;
  auto expected = world;
  for (int y = 32; y < 64; ++y) {
    for (int x = 32; x < 64; ++x) {
      expected[x][y] = (y % 2) * 2 + (x % 2) + 1;
    }
  }

  current_mode_ = EditingMode::FILL_TILE;
  SetView(1.0f, ImVec2(512, 512));
  ClickWorld(552, 552);

  EXPECT_EQ(world, expected);
  EXPECT_EQ(selected_ids_, (std::vector<int>{1, 2, 3, 4}));
  EXPECT_EQ(overworld_->mutable_map_tiles()->dark_world,
            initial_tiles_.dark_world);
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world,
            initial_tiles_.special_world);
  EXPECT_EQ(current_map_, 9);
  EXPECT_TRUE((*maps_)[9].modified());
  EXPECT_EQ((*maps_)[9].vector()[0], 0x11);
  EXPECT_EQ((*maps_)[9].vector()[16], 0x22);
  EXPECT_EQ((*maps_)[9].vector()[16 * 512], 0x33);
  EXPECT_EQ((*maps_)[9].vector()[16 * 512 + 16], 0x44);
  EXPECT_EQ((*maps_)[0].vector(), initial_pixels_);
  EXPECT_TRUE(rom_.dirty());
  ASSERT_EQ(undo_points_.size(), 1024);
  for (const auto& point : undo_points_) {
    EXPECT_EQ(point[0], 9);
    EXPECT_EQ(point[1], 0);
    EXPECT_GE(point[2], 32);
    EXPECT_LT(point[2], 64);
    EXPECT_GE(point[3], 32);
    EXPECT_LT(point[3], 64);
  }
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(refreshed_maps_, (std::vector<int>{9}));
}

TEST_F(TilePaintingManagerGestureTest,
       OverlappingStampKeepsCapturedBrushForNextPlacement) {
  SelectFourTileBrush();
  ClickWorld(24, 8);
  auto& world = overworld_->mutable_map_tiles()->light_world;
  ASSERT_EQ(world[1][0], 1);
  ASSERT_EQ(world[1][1], 3);
  EXPECT_EQ(selected_ids_, (std::vector<int>{1, 2, 3, 4}));
  ExpectBrush(2, 2, {1, 2, 3, 4});

  auto expected = world;
  expected[8][8] = 1;
  expected[9][8] = 2;
  expected[8][9] = 3;
  expected[9][9] = 4;
  ClickWorld(136, 136);

  EXPECT_EQ(world, expected);
  EXPECT_EQ(selected_ids_, (std::vector<int>{1, 2, 3, 4}));
  ExpectBrush(2, 2, {1, 2, 3, 4});
  EXPECT_EQ((*maps_)[0].vector()[128 * 512 + 128], 0x11);
  EXPECT_EQ((*maps_)[0].vector()[128 * 512 + 144], 0x22);
  EXPECT_EQ((*maps_)[0].vector()[144 * 512 + 128], 0x33);
  EXPECT_EQ((*maps_)[0].vector()[144 * 512 + 144], 0x44);
  EXPECT_EQ(undo_points_.size(), 8);
  EXPECT_EQ(finalize_count_, 2);
}

TEST_F(TilePaintingManagerGestureTest,
       ReselectingSameSourceCapturesItsCurrentTiles) {
  SelectFourTileBrush();
  ClickWorld(24, 8);
  // The overlapping stamp changed the original source to [1,1;3,3]. A new
  // selection at those same coordinates must replace the old snapshot.
  Frame(AtWorld(8, 8), false, true);
  Frame(AtWorld(24, 24), false, true);
  Frame(AtWorld(24, 24));
  ASSERT_EQ(selected_ids_, (std::vector<int>{1, 1, 3, 3}));

  ClickWorld(136, 136);
  const auto& world = overworld_->mutable_map_tiles()->light_world;
  EXPECT_EQ(world[8][8], 1);
  EXPECT_EQ(world[9][8], 1);
  EXPECT_EQ(world[8][9], 3);
  EXPECT_EQ(world[9][9], 3);
}

class TilePaintingManagerZoomGestureTest
    : public TilePaintingManagerGestureTest,
      public ::testing::WithParamInterface<float> {};

TEST_P(TilePaintingManagerZoomGestureTest,
       PreviewAndStampUseSameWorldCoordinates) {
  SelectFourTileBrush(4, 1);
  SetView(GetParam(), ImVec2(128, 128));
  const ImVec2 mouse = AtWorld(250, 249);
  Frame(mouse);
  ASSERT_TRUE(canvas_.IsMouseHovering());
  // One hover frame must move the preview to the destination. Four tile
  // origins occupy x=240,256,272,288 irrespective of the viewport zoom.
  ExpectPreview(240, 240, 288, 240);
  ExpectBrush(4, 1, {1, 2, 3, 4});
  auto expected = overworld_->mutable_map_tiles()->light_world;
  expected[15][15] = 1;
  expected[16][15] = 2;
  expected[17][15] = 3;
  expected[18][15] = 4;

  Frame(mouse, true);
  Frame(mouse);

  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world, expected);
  ExpectPreview(240, 240, 288, 240);
  EXPECT_EQ((*maps_)[0].vector()[240 * 512 + 240], 0x11);
  EXPECT_EQ((*maps_)[0].vector()[240 * 512 + 256], 0x22);
  EXPECT_EQ((*maps_)[0].vector()[240 * 512 + 272], 0x33);
  EXPECT_EQ((*maps_)[0].vector()[240 * 512 + 288], 0x44);
  EXPECT_EQ(undo_points_, (std::vector<std::array<int, 5>>{{0, 0, 15, 15, 0},
                                                           {0, 0, 16, 15, 0},
                                                           {0, 0, 17, 15, 0},
                                                           {0, 0, 18, 15, 0}}));
}

volatile int g_fake_sampler_callback = 0;

void FakeSetSamplerNearest(const ImDrawList*, const ImDrawCmd*) {
  g_fake_sampler_callback = 1;
}

void FakeSetSamplerLinear(const ImDrawList*, const ImDrawCmd*) {
  g_fake_sampler_callback = 2;
}

TEST_P(TilePaintingManagerZoomGestureTest,
       SingleSelectHoverHighlightAndPaintAgreeAcrossZoomAndScroll) {
  canvas_.SetCanvasSize(ImVec2(1024, 1024));
  host_size_ = ImVec2(520, 460);
  const float scale = GetParam();
  auto& world = overworld_->mutable_map_tiles()->light_world;
  world[12][10] = 3;  // Source Tile16 at world (192, 160).
  initial_tiles_ = *overworld_->mutable_map_tiles();

  SetView(scale, ImVec2(144.0f, 112.0f));
  const ImVec2 pick_pos = AtWorld(12 * 16 + 3, 10 * 16 + 12);
  Frame(pick_pos);
  ASSERT_TRUE(canvas_.IsMouseHovering());
  EXPECT_EQ(manager_->HoveredTile().x, 12);
  EXPECT_EQ(manager_->HoveredTile().y, 10);
  ASSERT_EQ(canvas_.points().size(), 2);
  EXPECT_FLOAT_EQ(canvas_.points()[0].x, 12 * 16 * scale);
  EXPECT_FLOAT_EQ(canvas_.points()[0].y, 10 * 16 * scale);
  EXPECT_FLOAT_EQ(canvas_.points()[1].x, 13 * 16 * scale);
  EXPECT_FLOAT_EQ(canvas_.points()[1].y, 11 * 16 * scale);

  // Right-click eyedrops tile 3; releasing a single-tile right-click leaves a
  // 1x1 brush or clears cleanly after hover move, then left-click paints at
  // the exact hovered destination cell.
  Frame(pick_pos, false, true);
  EXPECT_EQ(current_tile_, 3);
  Frame(pick_pos, false, false);
  manager_->ClearSelectionBrush();

  const ImVec2 paint_pos = AtWorld(15 * 16 + 13, 13 * 16 + 2);
  Frame(paint_pos);
  EXPECT_EQ(manager_->HoveredTile().x, 15);
  EXPECT_EQ(manager_->HoveredTile().y, 13);
  ASSERT_EQ(canvas_.points().size(), 2);
  EXPECT_FLOAT_EQ(canvas_.points()[0].x, 15 * 16 * scale);
  EXPECT_FLOAT_EQ(canvas_.points()[0].y, 13 * 16 * scale);
  EXPECT_FLOAT_EQ(canvas_.points()[1].x, 16 * 16 * scale);
  EXPECT_FLOAT_EQ(canvas_.points()[1].y, 14 * 16 * scale);

  Frame(paint_pos, true, false);
  Frame(paint_pos, false, false);

  EXPECT_EQ(world[15][13], 3);
  EXPECT_EQ((*maps_)[0].vector()[13 * 16 * 512 + 15 * 16], 0x33);
  EXPECT_EQ(undo_points_, (std::vector<std::array<int, 5>>{{0, 0, 15, 13, 0}}));
}

TEST_P(TilePaintingManagerZoomGestureTest,
       MultiSelectDragRectCapturePreviewAndStampRoundTripAcrossZoomAndScroll) {
  canvas_.SetCanvasSize(ImVec2(1024, 1024));
  host_size_ = ImVec2(520, 460);
  const float scale = GetParam();
  auto& world = overworld_->mutable_map_tiles()->light_world;
  // Populate 3x2 distinct Tile16 IDs at tiles [10..12] x [8..9].
  world[10][8] = 1;
  world[11][8] = 2;
  world[12][8] = 3;
  world[10][9] = 4;
  world[11][9] = 2;
  world[12][9] = 1;
  initial_tiles_ = *overworld_->mutable_map_tiles();

  SetView(scale, ImVec2(144.0f, 112.0f));
  const ImVec2 origin(canvas_.zero_point().x + canvas_.scrolling().x,
                      canvas_.zero_point().y + canvas_.scrolling().y);
  const ImVec2 drag_start = AtWorld(12 * 16 + 11, 9 * 16 + 11);
  const ImVec2 drag_end = AtWorld(10 * 16 + 2, 8 * 16 + 3);

  Frame(drag_start);
  Frame(drag_start, false, true);
  // Reverse drag up-left: verify live DrawSelectRect outline covers
  // [10..12] x [8..9] inclusive in screen space while dragging.
  Frame(drag_end, false, true);
  const auto* draw_data = ImGui::GetDrawData();
  ASSERT_NE(draw_data, nullptr);
  const ImVec2 expected_drag_min(origin.x + 10 * 16 * scale,
                                 origin.y + 8 * 16 * scale);
  const ImVec2 expected_drag_max(origin.x + 13 * 16 * scale,
                                 origin.y + 10 * 16 * scale);
  bool found_drag_rect = false;
  for (const auto* draw_list : draw_data->CmdLists) {
    ImVec2 bmin(std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max());
    ImVec2 bmax(std::numeric_limits<float>::lowest(),
                std::numeric_limits<float>::lowest());
    for (int i = 0; i < draw_list->VtxBuffer.Size; ++i) {
      const ImVec2& p = draw_list->VtxBuffer[i].pos;
      if (std::abs(p.x - expected_drag_min.x) < 1.5f &&
          std::abs(p.y - expected_drag_min.y) < 1.5f) {
        for (int j = i; j < draw_list->VtxBuffer.Size; ++j) {
          bmin.x = std::min(bmin.x, draw_list->VtxBuffer[j].pos.x);
          bmin.y = std::min(bmin.y, draw_list->VtxBuffer[j].pos.y);
          bmax.x = std::max(bmax.x, draw_list->VtxBuffer[j].pos.x);
          bmax.y = std::max(bmax.y, draw_list->VtxBuffer[j].pos.y);
        }
        if (std::abs(bmin.x - expected_drag_min.x) <= 1.5f &&
            std::abs(bmin.y - expected_drag_min.y) <= 1.5f &&
            std::abs(bmax.x - expected_drag_max.x) >= 0.0f) {
          found_drag_rect = true;
          break;
        }
      }
    }
  }
  EXPECT_TRUE(found_drag_rect);

  Frame(drag_end, false, false);
  ASSERT_TRUE(canvas_.select_rect_active());
  ASSERT_EQ(canvas_.selected_tiles().size(), 6u);
  ExpectPreview(10 * 16, 8 * 16, 12 * 16, 9 * 16);
  ExpectBrush(3, 2, {1, 2, 3, 4, 2, 1});
  ExpectUnchanged();

  // Hover and stamp at a scrolled destination (14, 11) -> [14..16] x [11..12].
  const ImVec2 dest_hover = AtWorld(14 * 16 + 13, 11 * 16 + 1);
  Frame(dest_hover);
  ExpectPreview(14 * 16, 11 * 16, 16 * 16, 12 * 16);

  Frame(dest_hover, true, false);
  Frame(dest_hover, false, false);
  EXPECT_EQ(world[14][11], 1);
  EXPECT_EQ(world[15][11], 2);
  EXPECT_EQ(world[16][11], 3);
  EXPECT_EQ(world[14][12], 4);
  EXPECT_EQ(world[15][12], 2);
  EXPECT_EQ(world[16][12], 1);
  EXPECT_EQ((*maps_)[0].vector()[11 * 16 * 512 + 14 * 16], 0x11);
  EXPECT_EQ((*maps_)[0].vector()[12 * 16 * 512 + 16 * 16], 0x11);
}

TEST_F(TilePaintingManagerGestureTest,
       BrushPreviewWrapsImagesInNearestSamplingAtFractionalZoom) {
  SelectFourTileBrush();
  canvas_.SetCanvasSize(ImVec2(1024, 1024));
  host_size_ = ImVec2(520, 460);
  SetView(1.5f, ImVec2(96.0f, 80.0f));

  ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
  const ImDrawCallback saved_nearest =
      platform_io.DrawCallback_SetSamplerNearest;
  const ImDrawCallback saved_linear = platform_io.DrawCallback_SetSamplerLinear;
  platform_io.DrawCallback_SetSamplerNearest = &FakeSetSamplerNearest;
  platform_io.DrawCallback_SetSamplerLinear = &FakeSetSamplerLinear;

  int texture_tag = 0;
  struct ScopedGuard {
    gfx::Bitmap& bitmap;
    ImGuiPlatformIO& pio;
    ImDrawCallback nearest;
    ImDrawCallback linear;
    ~ScopedGuard() {
      bitmap.set_texture(nullptr);
      pio.DrawCallback_SetSamplerNearest = nearest;
      pio.DrawCallback_SetSamplerLinear = linear;
    }
  } guard{blockset_.atlas, platform_io, saved_nearest, saved_linear};

  blockset_.atlas.set_texture(&texture_tag);
  const ImTextureID preview_texture = (ImTextureID)(intptr_t)&texture_tag;
  Frame(AtWorld(200, 180));

  std::string seq;
  const auto* draw_data = ImGui::GetDrawData();
  ASSERT_NE(draw_data, nullptr);
  for (const auto* draw_list : draw_data->CmdLists) {
    for (const auto& cmd : draw_list->CmdBuffer) {
      if (cmd.UserCallback == &FakeSetSamplerNearest) {
        seq += 'N';
      } else if (cmd.UserCallback == &FakeSetSamplerLinear) {
        seq += 'L';
      } else if (cmd.UserCallback == nullptr && cmd.ElemCount > 0 &&
                 cmd.TexRef._TexData == nullptr &&
                 cmd.GetTexID() == preview_texture) {
        seq += 'I';
      }
    }
  }
  EXPECT_EQ(seq, "NIL");
}

TEST_P(TilePaintingManagerZoomGestureTest,
       SingleClickMultiTilePatternBrushStampsExactTilesWithNearestPreview) {
  canvas_.SetCanvasSize(ImVec2(1024, 1024));
  host_size_ = ImVec2(640, 640);
  const float scale = GetParam();
  SetView(scale, ImVec2(64.0f, 64.0f));

  const auto pattern_brush =
      TilePaintingManager::CreateBrushFromTiles(2, 3, {1, 2, 3, 4, 2, 1});
  ASSERT_TRUE(pattern_brush.ok()) << pattern_brush.status();
  manager_->SetSelectionBrush(*pattern_brush);

  ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
  const ImDrawCallback saved_nearest =
      platform_io.DrawCallback_SetSamplerNearest;
  const ImDrawCallback saved_linear = platform_io.DrawCallback_SetSamplerLinear;
  platform_io.DrawCallback_SetSamplerNearest = &FakeSetSamplerNearest;
  platform_io.DrawCallback_SetSamplerLinear = &FakeSetSamplerLinear;

  int texture_tag = 0;
  struct ScopedGuard {
    gfx::Bitmap& bitmap;
    ImGuiPlatformIO& pio;
    ImDrawCallback nearest;
    ImDrawCallback linear;
    ~ScopedGuard() {
      bitmap.set_texture(nullptr);
      pio.DrawCallback_SetSamplerNearest = nearest;
      pio.DrawCallback_SetSamplerLinear = linear;
    }
  } guard{blockset_.atlas, platform_io, saved_nearest, saved_linear};
  blockset_.atlas.set_texture(&texture_tag);
  const ImTextureID preview_texture = (ImTextureID)(intptr_t)&texture_tag;

  const ImVec2 hover_pos = AtWorld(6 * 16 + 5, 5 * 16 + 9);
  Frame(hover_pos);
  ASSERT_TRUE(canvas_.IsMouseHovering());
  ExpectPreview(6 * 16, 5 * 16, 7 * 16, 7 * 16);
  ExpectUnchanged();

  std::string seq;
  const auto* draw_data = ImGui::GetDrawData();
  ASSERT_NE(draw_data, nullptr);
  for (const auto* draw_list : draw_data->CmdLists) {
    for (const auto& cmd : draw_list->CmdBuffer) {
      if (cmd.UserCallback == &FakeSetSamplerNearest) {
        seq += 'N';
      } else if (cmd.UserCallback == &FakeSetSamplerLinear) {
        seq += 'L';
      } else if (cmd.UserCallback == nullptr && cmd.ElemCount > 0 &&
                 cmd.TexRef._TexData == nullptr &&
                 cmd.GetTexID() == preview_texture) {
        seq += 'I';
      }
    }
  }
  EXPECT_EQ(seq, "NIL");

  Frame(hover_pos, true, false);
  Frame(hover_pos, false, false);

  const auto& world = overworld_->mutable_map_tiles()->light_world;
  EXPECT_EQ(world[6][5], 1);
  EXPECT_EQ(world[7][5], 2);
  EXPECT_EQ(world[6][6], 3);
  EXPECT_EQ(world[7][6], 4);
  EXPECT_EQ(world[6][7], 2);
  EXPECT_EQ(world[7][7], 1);
  EXPECT_EQ(undo_points_.size(), 6u);
  EXPECT_EQ(finalize_count_, 1);
}

TEST_P(TilePaintingManagerZoomGestureTest,
       HorizontalDragRepeatTilesBrushCleanlyAsSingleUndoBatch) {
  canvas_.SetCanvasSize(ImVec2(1024, 1024));
  host_size_ = ImVec2(640, 640);
  const float scale = GetParam();
  SetView(scale, ImVec2(64.0f, 64.0f));

  const auto brush =
      TilePaintingManager::CreateBrushFromTiles(2, 2, {1, 2, 3, 4});
  ASSERT_TRUE(brush.ok()) << brush.status();
  manager_->SetBrushDragMode(TilePaintingManager::BrushDragMode::kStrideRepeat);
  manager_->SetSelectionBrush(*brush);

  // Start at (6, 6) and drag horizontally across +6 tiles with a 1-tile
  // vertical wobble (dx=6 > dy=1). Should lock Horizontal and stamp at
  // x = 6, 8, 10, 12 at fixed y = 6, without intermediate smears or y drift.
  Frame(AtWorld(6 * 16 + 8, 6 * 16 + 8));
  Frame(AtWorld(6 * 16 + 8, 6 * 16 + 8), true, false);
  EXPECT_TRUE(manager_->is_drag_repeat_active());
  EXPECT_EQ(finalize_count_, 0);

  // Move within first footprint (x=7, y=6): should not smear at x=7.
  Frame(AtWorld(7 * 16 + 4, 6 * 16 + 8), true, false);
  EXPECT_EQ(manager_->drag_repeat_axis(),
            TilePaintingManager::DragRepeatAxis::kNone);

  // Drag right to x=12 with vertical wobble y=7 (jumps past x=8 and x=10).
  Frame(AtWorld(12 * 16 + 4, 7 * 16 + 4), true, false);
  EXPECT_EQ(manager_->drag_repeat_axis(),
            TilePaintingManager::DragRepeatAxis::kHorizontal);
  EXPECT_EQ(finalize_count_, 0);

  // Release -> commits all 4 repeats as one undo batch.
  Frame(AtWorld(12 * 16 + 4, 7 * 16 + 4), false, false);
  EXPECT_FALSE(manager_->is_drag_repeat_active());
  EXPECT_EQ(finalize_count_, 1);

  const auto& world = overworld_->mutable_map_tiles()->light_world;
  for (int rep = 0; rep < 4; ++rep) {
    const int bx = 6 + rep * 2;
    EXPECT_EQ(world[bx][6], 1) << "rep=" << rep;
    EXPECT_EQ(world[bx + 1][6], 2) << "rep=" << rep;
    EXPECT_EQ(world[bx][7], 3) << "rep=" << rep;
    EXPECT_EQ(world[bx + 1][7], 4) << "rep=" << rep;
    EXPECT_EQ(world[bx][8], 0) << "wobble leaked to y=8 at rep=" << rep;
  }
  EXPECT_EQ(world[14][6], 0);
  EXPECT_EQ(undo_points_.size(), 16u);

  // Also verify negative horizontal drag (dragging LEFT from (12, 10) to (8, 10)).
  undo_points_.clear();
  finalize_count_ = 0;
  Frame(AtWorld(12 * 16 + 8, 10 * 16 + 8));
  Frame(AtWorld(12 * 16 + 8, 10 * 16 + 8), true, false);
  Frame(AtWorld(8 * 16 + 8, 10 * 16 + 8), true, false);
  EXPECT_EQ(manager_->drag_repeat_axis(),
            TilePaintingManager::DragRepeatAxis::kHorizontal);
  Frame(AtWorld(8 * 16 + 8, 10 * 16 + 8), false, false);
  EXPECT_EQ(finalize_count_, 1);
  for (int rep = 0; rep < 3; ++rep) {
    const int bx = 8 + rep * 2;
    EXPECT_EQ(world[bx][10], 1) << "left rep=" << rep;
    EXPECT_EQ(world[bx + 1][10], 2) << "left rep=" << rep;
    EXPECT_EQ(world[bx][11], 3) << "left rep=" << rep;
    EXPECT_EQ(world[bx + 1][11], 4) << "left rep=" << rep;
  }
  EXPECT_EQ(undo_points_.size(), 12u);
}

TEST_P(TilePaintingManagerZoomGestureTest,
       VerticalDragRepeatTilesBrushCleanlyAsSingleUndoBatch) {
  canvas_.SetCanvasSize(ImVec2(1024, 1024));
  host_size_ = ImVec2(640, 640);
  const float scale = GetParam();
  SetView(scale, ImVec2(64.0f, 64.0f));

  const auto brush =
      TilePaintingManager::CreateBrushFromTiles(2, 2, {1, 2, 3, 4});
  ASSERT_TRUE(brush.ok()) << brush.status();
  manager_->SetBrushDragMode(TilePaintingManager::BrushDragMode::kStrideRepeat);
  manager_->SetSelectionBrush(*brush);

  // Start at (6, 6) and drag vertically down across +4 tiles with 1-tile X
  // wobble (dy=4 > dx=1). Should lock Vertical and stamp y = 6, 8, 10 at x=6.
  Frame(AtWorld(6 * 16 + 8, 6 * 16 + 8));
  Frame(AtWorld(6 * 16 + 8, 6 * 16 + 8), true, false);
  Frame(AtWorld(7 * 16 + 4, 10 * 16 + 4), true, false);
  EXPECT_EQ(manager_->drag_repeat_axis(),
            TilePaintingManager::DragRepeatAxis::kVertical);
  EXPECT_EQ(finalize_count_, 0);

  Frame(AtWorld(7 * 16 + 4, 10 * 16 + 4), false, false);
  EXPECT_FALSE(manager_->is_drag_repeat_active());
  EXPECT_EQ(finalize_count_, 1);

  const auto& world = overworld_->mutable_map_tiles()->light_world;
  for (int rep = 0; rep < 3; ++rep) {
    const int by = 6 + rep * 2;
    EXPECT_EQ(world[6][by], 1) << "rep=" << rep;
    EXPECT_EQ(world[7][by], 2) << "rep=" << rep;
    EXPECT_EQ(world[6][by + 1], 3) << "rep=" << rep;
    EXPECT_EQ(world[7][by + 1], 4) << "rep=" << rep;
    EXPECT_EQ(world[8][by], 0) << "wobble leaked to x=8 at rep=" << rep;
  }
  EXPECT_EQ(world[6][12], 0);
  EXPECT_EQ(undo_points_.size(), 12u);

  // Also verify negative vertical drag (dragging UP from (10, 10) to (10, 6)).
  undo_points_.clear();
  finalize_count_ = 0;
  Frame(AtWorld(10 * 16 + 8, 10 * 16 + 8));
  Frame(AtWorld(10 * 16 + 8, 10 * 16 + 8), true, false);
  Frame(AtWorld(10 * 16 + 8, 6 * 16 + 8), true, false);
  EXPECT_EQ(manager_->drag_repeat_axis(),
            TilePaintingManager::DragRepeatAxis::kVertical);
  Frame(AtWorld(10 * 16 + 8, 6 * 16 + 8), false, false);
  EXPECT_EQ(finalize_count_, 1);
  for (int rep = 0; rep < 3; ++rep) {
    const int by = 6 + rep * 2;
    EXPECT_EQ(world[10][by], 1) << "up rep=" << rep;
    EXPECT_EQ(world[11][by], 2) << "up rep=" << rep;
    EXPECT_EQ(world[10][by + 1], 3) << "up rep=" << rep;
    EXPECT_EQ(world[11][by + 1], 4) << "up rep=" << rep;
  }
  EXPECT_EQ(undo_points_.size(), 12u);
}

INSTANTIATE_TEST_SUITE_P(ZoomLevels, TilePaintingManagerZoomGestureTest,
                         ::testing::Values(0.5f, 0.75f, 1.0f, 1.5f, 2.0f,
                                           3.0f));

TEST_F(TilePaintingManagerGestureTest,
       FullPageSkyAndWaterStayInsideOneSyntheticPageThroughHistory) {
  // This fixture has no project or cartridge. Exercise the normal stamp path,
  // not the formation checker (which requires a one-cell border).
  canvas_.SetCanvasSize(ImVec2(2048, 2048));
  SetView(1.0f, ImVec2(448, 448));
  InitializeMapBitmap(9);
  blockset_.map_size = {8, 128};
  std::vector<uint8_t> atlas(128 * 2048);
  for (int id : {0x128, 0x2C3}) {
    for (int y = 0; y < 16; ++y) {
      const int off = (id / 8 * 16 + y) * 128 + id % 8 * 16;
      std::fill_n(atlas.begin() + off, 16, id == 0x128 ? 3 : 7);
    }
  }
  blockset_.atlas.Create(128, 2048, 8, atlas);
  auto& grid = overworld_->mutable_map_tiles()->light_world;
  const auto before = grid;
  auto sky = grid;
  auto water = grid;
  for (int x = 32; x < 64; ++x)
    for (int y = 32; y < 64; ++y) {
      sky[x][y] = 0x128;
      water[x][y] = 0x2C3;
    }
  UndoManager history;
  const auto stamp = [&](int id, int color) {
    undo_points_.clear();
    const int prior = finalize_count_;
    manager_->SetSelectionBrush({32, 32, std::vector<int>(1024, id)});
    Frame(AtWorld(520, 520));
    ExpectPreview(512, 512, 1008, 1008);
    EXPECT_TRUE(undo_points_.empty());
    ClickWorld(520, 520);
    ASSERT_EQ(undo_points_.size(), 1024u);
    ASSERT_EQ(finalize_count_, prior + 1);
    std::vector<OverworldTileChange> changes;
    for (const auto& [map, world, x, y, old] : undo_points_) {
      ASSERT_EQ(map, 9);
      ASSERT_EQ(world, 0);
      changes.push_back({x, y, old, grid[x][y]});
    }
    const auto& pixels = (*maps_)[9].vector();
    ASSERT_EQ(pixels.size(), 512u * 512u);
    EXPECT_TRUE(std::all_of(pixels.begin(), pixels.end(),
                            [color](auto pixel) { return pixel == color; }));
    history.Push(std::make_unique<OverworldTilePaintAction>(
        9, 0, std::move(changes), overworld_.get(), std::function<void()>{},
        std::function<void(int)>{}, false));
  };
  stamp(0x128, 3);
  ASSERT_EQ(grid, sky);
  stamp(0x2C3, 7);
  ASSERT_EQ(grid, water);
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(grid, sky);
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(grid, before);
  ASSERT_TRUE(history.Redo().ok());
  EXPECT_EQ(grid, sky);
  ASSERT_TRUE(history.Redo().ok());
  EXPECT_EQ(grid, water);
}

TEST_F(TilePaintingManagerGestureTest,
       StampAcrossFourScreensWritesEachDestinationBitmapAndUndoMap) {
  SelectFourTileBrush();
  InitializeMapBitmap(1);
  InitializeMapBitmap(8);
  InitializeMapBitmap(9);
  SetView(1.0f, ImVec2(384, 384));
  Frame(AtWorld(503, 503));
  ExpectPreview(496, 496, 512, 512);
  auto expected = overworld_->mutable_map_tiles()->light_world;
  expected[31][31] = 1;
  expected[32][31] = 2;
  expected[31][32] = 3;
  expected[32][32] = 4;

  ClickWorld(503, 503);

  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world, expected);
  EXPECT_EQ((*maps_)[0].vector()[496 * 512 + 496], 0x11);
  EXPECT_EQ((*maps_)[1].vector()[496 * 512], 0x22);
  EXPECT_EQ((*maps_)[8].vector()[496], 0x33);
  EXPECT_EQ((*maps_)[9].vector()[0], 0x44);
  // The three other screen corners must not be painted into map zero.
  EXPECT_EQ((*maps_)[0].vector()[496 * 512], 0);
  EXPECT_EQ((*maps_)[0].vector()[496], 0);
  EXPECT_EQ((*maps_)[0].vector()[0], 0);
  EXPECT_EQ(undo_points_, (std::vector<std::array<int, 5>>{{0, 0, 31, 31, 0},
                                                           {1, 0, 32, 31, 0},
                                                           {8, 0, 31, 32, 0},
                                                           {9, 0, 32, 32, 0}}));
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_TRUE(rom_.dirty());
}

TEST_F(TilePaintingManagerGestureTest,
       WorldBottomRightClipsOverflowCellsWithoutMovingOrWrappingStamp) {
  SelectFourTileBrush();
  InitializeMapBitmap(63);
  SetView(1.0f, ImVec2(3968, 3968));
  Frame(AtWorld(4095, 4095));
  ExpectPreview(4080, 4080, 4096, 4096);
  auto expected = overworld_->mutable_map_tiles()->light_world;
  expected[255][255] = 1;

  ClickWorld(4095, 4095);

  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world, expected);
  EXPECT_EQ((*maps_)[63].vector()[496 * 512 + 496], 0x11);
  EXPECT_EQ((*maps_)[0].vector(), initial_pixels_);
  EXPECT_EQ(selected_ids_, (std::vector<int>{1, 2, 3, 4}));
  EXPECT_EQ(undo_points_,
            (std::vector<std::array<int, 5>>{{63, 0, 255, 255, 0}}));
  EXPECT_EQ(finalize_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       NegativeOriginClipsCellsAndKeepsTheirPatternOffsets) {
  SelectFourTileBrush();
  SetView(1.0f, ImVec2(-128, -128));
  Frame(AtWorld(-8, -8));
  ExpectPreview(-16, -16, 0, 0);
  auto expected = overworld_->mutable_map_tiles()->light_world;
  expected[0][0] = 4;

  ClickWorld(-8, -8);

  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world, expected);
  EXPECT_EQ((*maps_)[0].vector()[0], 0x44);
  EXPECT_EQ(selected_ids_, (std::vector<int>{1, 2, 3, 4}));
  EXPECT_EQ(undo_points_, (std::vector<std::array<int, 5>>{{0, 0, 0, 0, 1}}));
  EXPECT_EQ(finalize_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       PasteUsesHoveredSeamInsteadOfStaleMapAndDrawnPosition) {
  // Paint a single tile at (64,64), then move to a different world position
  // without another left press. (Single-tile painting no longer goes through
  // Canvas::DrawTilemapPainter, so there is no drawn position to go stale.)
  ClickWorld(72, 72);
  ASSERT_EQ(overworld_->mutable_map_tiles()->light_world[4][4], 2);
  undo_points_.clear();
  finalize_count_ = 0;
  refresh_count_ = 0;
  refreshed_maps_.clear();
  rom_.ClearDirty();

  InitializeMapBitmap(1);
  InitializeMapBitmap(8);
  InitializeMapBitmap(9);
  SetView(1.0f, ImVec2(384, 384));
  current_map_ = 42;
  auto expected = overworld_->mutable_map_tiles()->light_world;
  expected[31][31] = 1;
  expected[32][31] = 2;
  expected[31][32] = 3;
  expected[32][32] = 4;

  const auto status = PasteAt(AtWorld(503, 503), TileBrush{2, 2, {1, 2, 3, 4}});

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world, expected);
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ((*maps_)[0].vector()[496 * 512 + 496], 0x11);
  EXPECT_EQ((*maps_)[1].vector()[496 * 512], 0x22);
  EXPECT_EQ((*maps_)[8].vector()[496], 0x33);
  EXPECT_EQ((*maps_)[9].vector()[0], 0x44);
  EXPECT_EQ(undo_points_, (std::vector<std::array<int, 5>>{{0, 0, 31, 31, 0},
                                                           {1, 0, 32, 31, 0},
                                                           {8, 0, 31, 32, 0},
                                                           {9, 0, 32, 32, 0}}));
  EXPECT_EQ(refreshed_maps_, (std::vector<int>{0, 1, 8, 9}));
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_TRUE(rom_.dirty());
}

TEST_F(TilePaintingManagerGestureTest,
       PasteDelegatesMapSelectionWithoutWritingCurrentMap) {
  InitializeMapBitmap(0x31);
  SetView(1.0f, ImVec2(512, 3072));
  current_map_ = 0x30;
  selected_maps_.clear();
  select_map_hook_ = [](int) {
  };

  const auto status = PasteAt(AtWorld(520, 3080), TileBrush{1, 1, {7}});

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(selected_maps_, (std::vector<int>{0x31}));
  EXPECT_EQ(current_map_, 0x30);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[32][192], 7);
}

TEST_F(TilePaintingManagerGestureTest,
       InvalidPasteBrushesLeaveTilesHistoryAndSelectionUnchanged) {
  SelectFourTileBrush();
  const std::vector<TileBrush> invalid_brushes{
      {0, 1, {}},        {1, 0, {}},
      {-1, 1, {1}},      {2, 2, {1, 2, 3}},
      {1, 1, {1, 2}},    {1, 1, {-1}},
      {1, 1, {0x10000}}, {257, 1, std::vector<int>(257, 1)},
  };
  for (const auto& brush : invalid_brushes) {
    SCOPED_TRACE(::testing::Message()
                 << "Dimensions " << brush.width << "x" << brush.height
                 << ", entries " << brush.tile_ids.size());
    const auto status = PasteAt(AtWorld(136, 136), brush);
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument) << status;
    ExpectUnchanged();
    ExpectBrush(2, 2, {1, 2, 3, 4});
  }
}

TEST_F(TilePaintingManagerGestureTest, PasteOutsideCanvasDoesNotEdit) {
  SelectFourTileBrush();
  const auto status = PasteAt(Outside(), TileBrush{2, 2, {1, 2, 3, 4}});
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  ExpectUnchanged();
  ExpectBrush(2, 2, {1, 2, 3, 4});
}

TEST_F(TilePaintingManagerGestureTest,
       SpecialWorldLastScreenClipsPaddedRowsWithoutWrapping) {
  SelectFourTileBrush();
  InitializeMapBitmap(159);
  current_world_ = 2;
  current_map_ = 128;
  SetView(1.0f, ImVec2(3968, 1920));
  Frame(AtWorld(4095, 2047));
  ExpectPreview(4080, 2032, 4096, 2048);
  auto expected = overworld_->mutable_map_tiles()->special_world;
  expected[255][127] = 1;

  ClickWorld(4095, 2047);

  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world, expected);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world,
            initial_tiles_.light_world);
  EXPECT_EQ(overworld_->mutable_map_tiles()->dark_world,
            initial_tiles_.dark_world);
  EXPECT_EQ((*maps_)[159].vector()[496 * 512 + 496], 0x11);
  EXPECT_EQ((*maps_)[0].vector(), initial_pixels_);
  EXPECT_EQ(current_map_, 159);
  ExpectBrush(2, 2, {1, 2, 3, 4});
  EXPECT_EQ(undo_points_,
            (std::vector<std::array<int, 5>>{{159, 2, 255, 127, 0}}));
  EXPECT_EQ(refreshed_maps_, (std::vector<int>{159}));
  EXPECT_EQ(finalize_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       ZoomedPreviewDrawCommandsCoverTheActualStampFootprint) {
  SelectFourTileBrush();
  host_size_ = ImVec2(600, 540);
  SetView(2.0f, ImVec2(0, 0));

  // ImGui only records this identity in draw commands. No graphics backend is
  // invoked, and the fake handle is removed before the bitmap can be destroyed.
  int texture_tag = 0;
  struct ScopedTextureReset {
    gfx::Bitmap& bitmap;
    ~ScopedTextureReset() { bitmap.set_texture(nullptr); }
  } reset{blockset_.atlas};
  blockset_.atlas.set_texture(&texture_tag);
  const ImTextureID preview_texture = (ImTextureID)(intptr_t)&texture_tag;
  Frame(AtWorld(168, 168));
  blockset_.atlas.set_texture(nullptr);

  const ImVec2 top_left = AtWorld(160, 160);
  const ImVec2 bottom_right = AtWorld(192, 192);
  const auto* draw_data = ImGui::GetDrawData();
  ASSERT_NE(draw_data, nullptr);
  int image_indices = 0;
  ImVec2 min_vertex(std::numeric_limits<float>::max(),
                    std::numeric_limits<float>::max());
  ImVec2 max_vertex(std::numeric_limits<float>::lowest(),
                    std::numeric_limits<float>::lowest());
  for (const auto* draw_list : draw_data->CmdLists) {
    for (const auto& command : draw_list->CmdBuffer) {
      // This fixture has no renderer to upload the font atlas. Its commands
      // cannot use ImDrawCmd::GetTexID until a backend assigns a texture ID.
      if (command.TexRef._TexData != nullptr &&
          command.TexRef._TexData->GetTexID() == ImTextureID_Invalid) {
        continue;
      }
      if (command.GetTexID() != preview_texture) {
        continue;
      }
      EXPECT_LE(command.ClipRect.x, top_left.x);
      EXPECT_LE(command.ClipRect.y, top_left.y);
      EXPECT_GE(command.ClipRect.z, bottom_right.x);
      EXPECT_GE(command.ClipRect.w, bottom_right.y);
      image_indices += command.ElemCount;
      for (unsigned int i = 0; i < command.ElemCount; ++i) {
        const auto vertex_index =
            command.VtxOffset + draw_list->IdxBuffer[command.IdxOffset + i];
        const ImVec2 position = draw_list->VtxBuffer[vertex_index].pos;
        min_vertex.x = std::min(min_vertex.x, position.x);
        min_vertex.y = std::min(min_vertex.y, position.y);
        max_vertex.x = std::max(max_vertex.x, position.x);
        max_vertex.y = std::max(max_vertex.y, position.y);
      }
    }
  }
  ASSERT_EQ(image_indices, 24);  // Four image quads, six indices each.
  EXPECT_FLOAT_EQ(min_vertex.x, top_left.x);
  EXPECT_FLOAT_EQ(min_vertex.y, top_left.y);
  EXPECT_FLOAT_EQ(max_vertex.x, bottom_right.x);
  EXPECT_FLOAT_EQ(max_vertex.y, bottom_right.y);
  ExpectPreview(160, 160, 176, 176);
  ExpectUnchanged();

  ClickWorld(168, 168);
  const auto& world = overworld_->mutable_map_tiles()->light_world;
  EXPECT_EQ(world[10][10], 1);
  EXPECT_EQ(world[11][10], 2);
  EXPECT_EQ(world[10][11], 3);
  EXPECT_EQ(world[11][11], 4);
}

TEST_F(TilePaintingManagerGestureTest,
       SingleTileHeldStrokeFinalizesOneUndoBatchOnRelease) {
  Frame(At(128, 128));
  Frame(At(128, 128), true);
  Frame(At(160, 128), true);
  Frame(At(192, 128), true);
  EXPECT_EQ(undo_points_.size(), 3);
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[8][8], 2);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[10][8], 2);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[12][8], 2);

  Frame(At(192, 128));
  EXPECT_EQ(finalize_count_, 1);
  Frame(At(192, 128));
  EXPECT_EQ(finalize_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       GuardedStencilAppliesAllCellsAsOneUndoStep) {
  // Map 1 starts at world cell (32,0); the unchanged cell is a guard only.
  auto& world = overworld_->mutable_map_tiles()->light_world;
  world[32][0] = 1;
  world[33][0] = 2;
  initial_tiles_ = *overworld_->mutable_map_tiles();

  const auto changed = manager_->ApplyGuardedCells(
      1, {{0, 0, 1, 3}, {1, 0, 2, 2}, {31, 31, 0, 4}});
  ASSERT_TRUE(changed.ok()) << changed.status();
  EXPECT_EQ(*changed, 2);
  EXPECT_EQ(world[32][0], 3);
  EXPECT_EQ(world[33][0], 2);
  EXPECT_EQ(world[63][31], 4);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(undo_points_.size(), 2);
  EXPECT_EQ(undo_points_[0], (std::array<int, 5>{1, 0, 32, 0, 1}));
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(refreshed_maps_, (std::vector<int>{1}));
}

TEST_F(TilePaintingManagerGestureTest,
       GuardedStencilRefusesEveryCellWhenOneGuardDiffers) {
  const auto changed =
      manager_->ApplyGuardedCells(0, {{0, 0, 1, 3}, {1, 0, 4, 3}});
  ASSERT_FALSE(changed.ok());
  EXPECT_TRUE(absl::IsFailedPrecondition(changed.status()));
  EXPECT_NE(changed.status().message().find(
                "1 cell(s); first (1,0) expected 0x004, found 0x002"),
            std::string_view::npos)
      << changed.status();
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest, GuardedStencilRejectsInvalidCells) {
  EXPECT_TRUE(absl::IsInvalidArgument(
      manager_->ApplyGuardedCells(0, {{0, 0, 1, 3}, {0, 0, 1, 3}}).status()));
  EXPECT_TRUE(absl::IsInvalidArgument(
      manager_->ApplyGuardedCells(0, {{32, 0, 0, 3}}).status()));
  EXPECT_TRUE(absl::IsInvalidArgument(
      manager_->ApplyGuardedCells(0, {{0, 0, 1, 0x1000}}).status()));
  EXPECT_TRUE(
      absl::IsInvalidArgument(manager_->ApplyGuardedCells(0, {}).status()));
  EXPECT_TRUE(absl::IsFailedPrecondition(
      manager_->ApplyGuardedCells(0x40, {{0, 0, 0, 3}}).status()));
  EXPECT_TRUE(absl::IsOutOfRange(
      manager_->ApplyGuardedCells(zelda3::kNumOverworldMaps, {{0, 0, 0, 3}})
          .status()));
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerGestureTest, ReadMapCellReadsMapLocalWorldCells) {
  auto& world = overworld_->mutable_map_tiles()->light_world;
  world[33][2] = 7;
  auto tile = manager_->ReadMapCell(1, 1, 2);
  ASSERT_TRUE(tile.ok()) << tile.status();
  EXPECT_EQ(*tile, 7);
  EXPECT_TRUE(absl::IsOutOfRange(manager_->ReadMapCell(1, 32, 0).status()));
  EXPECT_TRUE(absl::IsOutOfRange(manager_->ReadMapCell(-1, 0, 0).status()));
  EXPECT_TRUE(absl::IsOutOfRange(
      manager_->ReadMapCell(zelda3::kNumOverworldMaps, 0, 0).status()));
}

TEST_F(TilePaintingManagerGestureTest,
       LiveProposalGhostDrawsOnlyTileCellsAndWritesNothing) {
  int texture_tag = 0;
  struct ScopedTextureReset {
    gfx::Bitmap& bitmap;
    ~ScopedTextureReset() { bitmap.set_texture(nullptr); }
  } reset{blockset_.atlas};
  blockset_.atlas.set_texture(&texture_tag);
  const ImTextureID atlas_texture = (ImTextureID)(intptr_t)&texture_tag;
  const auto count_images = [&] {
    int indices = 0;
    const auto* draw_data = ImGui::GetDrawData();
    for (const auto* draw_list : draw_data->CmdLists) {
      for (const auto& command : draw_list->CmdBuffer) {
        if (command.TexRef._TexData != nullptr &&
            command.TexRef._TexData->GetTexID() == ImTextureID_Invalid) {
          continue;
        }
        if (command.GetTexID() == atlas_texture)
          indices += command.ElemCount;
      }
    }
    return indices;
  };
  const std::vector<GhostCell> cells = {
      {0, 0, 3, true, 0, IM_COL32(0, 200, 255, 255)},
      {2, 1, 4, true, IM_COL32(0, 200, 255, 70), IM_COL32(0, 200, 255, 255)},
      {5, 5, 2, false, 0, IM_COL32(255, 64, 64, 255)}};

  Frame(Outside(), false, false,
        [&] { manager_->DrawMapCellsGhost(0, cells, 255); });
  EXPECT_EQ(count_images(), 12);  // Two tile quads; the outline-only cell
                                  // and the bounding-box gap draw no image.

  // A map in another world is not on screen: nothing draws.
  Frame(Outside(), false, false,
        [&] { manager_->DrawMapCellsGhost(0x40, cells, 255); });
  EXPECT_EQ(count_images(), 0);

  ExpectUnchanged();
  EXPECT_TRUE(undo_points_.empty());
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_FALSE(rom_.dirty());
}

// v1-shaped cells on ROM map 1, one implicit group.
std::vector<LiveProposalCell> MapOneCells(
    const std::vector<GuardedTileCell>& cells) {
  std::vector<LiveProposalCell> out;
  for (const auto& cell : cells) {
    LiveProposalCell one;
    static_cast<GuardedTileCell&>(one) = cell;
    one.map_id = 1;
    out.push_back(one);
  }
  return out;
}

TEST_F(TilePaintingManagerGestureTest,
       LiveProposalPartialAcceptSkipsConflictsInOneUndoStep) {
  auto& world = overworld_->mutable_map_tiles()->light_world;
  world[32][0] = 1;  // ready: expected 1
  world[33][0] = 9;  // conflict: expected 2, someone painted 9
  world[34][0] = 5;  // already applied: proposed 5
  initial_tiles_ = *overworld_->mutable_map_tiles();
  LiveProposal proposal;
  proposal.id = "partial";
  proposal.map_id = 1;
  proposal.cells = MapOneCells({{0, 0, 1, 3}, {1, 0, 2, 4}, {2, 0, 0, 5}});
  proposal.groups = {LiveProposalGroup{.id = "all", .label = "all"}};
  const auto classification =
      ClassifyLiveProposal(proposal, [&](int map_id, int x, int y) -> uint16_t {
        return *manager_->ReadMapCell(map_id, x, y);
      });
  EXPECT_EQ(classification.ready, 1);
  EXPECT_EQ(classification.conflicts, 1);
  EXPECT_EQ(classification.already_applied, 1);
  ASSERT_EQ(classification.conflict_cells.size(), 1u);
  EXPECT_EQ(classification.conflict_cells[0].found, 9);

  const auto changed = manager_->ApplyGuardedCells(
      1, std::vector<GuardedTileCell>(classification.ready_cells.begin(),
                                      classification.ready_cells.end()));
  ASSERT_TRUE(changed.ok()) << changed.status();
  EXPECT_EQ(*changed, 1);
  EXPECT_EQ(world[32][0], 3);
  EXPECT_EQ(world[33][0], 9);  // the person's edit survives
  EXPECT_EQ(world[34][0], 5);
  EXPECT_EQ(undo_points_.size(), 1u);
  EXPECT_EQ(finalize_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       LiveProposalAcceptUndoAndDirtyBitOnTheRealManager) {
  auto& world = overworld_->mutable_map_tiles()->light_world;
  world[32][0] = 1;  // ready
  world[33][0] = 2;  // ready at offer time; the person paints it before Accept
  world[34][0] = 5;  // already applied
  initial_tiles_ = *overworld_->mutable_map_tiles();
  LiveProposal proposal;
  proposal.id = "real-manager";
  proposal.map_id = 1;
  proposal.cells = MapOneCells({{0, 0, 1, 3}, {1, 0, 2, 4}, {2, 0, 0, 5}});
  proposal.groups = {LiveProposalGroup{.id = "all", .label = "all"}};

  std::vector<LiveProposalFeedbackEntry> history;
  absl::Status write_error = absl::OkStatus();
  LiveProposalHooks hooks;
  hooks.read = [&](int map_id, int x, int y) {
    return manager_->ReadMapCell(map_id, x, y);
  };
  hooks.apply = [&](const std::vector<LiveProposalCell>& cells) {
    std::vector<GuardedMapCell> map_cells;
    for (const auto& cell : cells)
      map_cells.push_back({cell.map_id, cell});
    return manager_->ApplyGuardedMapCells(map_cells);
  };
  hooks.write_feedback = [&](const LiveProposal&,
                             const LiveProposalFeedbackEntry& entry) {
    if (!write_error.ok())
      return write_error;
    history.push_back(entry);
    return absl::OkStatus();
  };

  auto offered = ClassifyLiveProposalWith(proposal, hooks);
  ASSERT_TRUE(offered.ok());
  EXPECT_EQ(offered->ready, 2);

  // An edit between the offer and Accept.
  world[33][0] = 9;

  // A failed feedback write changes no tile and leaves the ROM clean.
  write_error = absl::PermissionDeniedError("read-only folder");
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, hooks).ok());
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_EQ(world[32][0], 1);
  EXPECT_TRUE(undo_points_.empty());
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_FALSE(rom_.dirty());

  write_error = absl::OkStatus();
  auto applied = AcceptLiveProposalWith(proposal, hooks);
  ASSERT_TRUE(applied.ok()) << applied.status();
  EXPECT_EQ(*applied, 1);
  EXPECT_EQ(world[32][0], 3);
  EXPECT_EQ(world[33][0], 9);  // conflict left as the person painted it
  EXPECT_EQ(world[34][0], 5);  // already applied, untouched
  ASSERT_EQ(undo_points_.size(), 1u);
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_TRUE(rom_.dirty());
  ASSERT_EQ(history.size(), 1u);
  EXPECT_EQ(history[0].decision, "accepted");
  EXPECT_EQ(history[0].cells_applied, 1);
  EXPECT_EQ(history[0].already_applied, 1);
  ASSERT_EQ(history[0].conflicts.size(), 1u);
  EXPECT_EQ(history[0].conflicts[0].found, 9);

  // Undo restores each recorded old tile; the proposal returns to pending,
  // so the ghost (drawn for pending proposals only) shows again.
  for (const auto& point : undo_points_)
    world[point[2]][point[3]] = static_cast<uint16_t>(point[4]);
  ASSERT_TRUE(SyncLiveProposalWith(proposal, hooks));
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_TRUE(proposal.groups[0].undone);
  EXPECT_EQ(history.back().decision, "undone");
  EXPECT_EQ(world[33][0], 9);

  // Accept with nothing left to write changes nothing and keeps the ROM
  // clean.
  world[32][0] = 3;
  rom_.ClearDirty();
  const size_t points = undo_points_.size();
  auto none = AcceptLiveProposalWith(proposal, hooks);
  ASSERT_TRUE(none.ok()) << none.status();
  EXPECT_EQ(*none, 0);
  EXPECT_EQ(undo_points_.size(), points);
  EXPECT_FALSE(rom_.dirty());
}

TEST_F(TilePaintingManagerGestureTest,
       UnifiedTilePaintMatchesSingleModeOnLwDwAndSpecialMaps) {
  // Safe non-Fortress maps across all 3 worlds: LW $00, DW $40, SW $80.
  InitializeMapBitmap(0x00);
  InitializeMapBitmap(0x40);
  InitializeMapBitmap(0x80);

  // 1. Paint in Single mode on $00 (3,5)->2, $40 (4,6)->3, $80 (2,7)->4.
  layout_mode_ = OverworldCanvasLayoutMode::kSingleWorld;
  current_mode_ = EditingMode::DRAW_TILE;
  SetView(1.0f, ImVec2(0.0f, 0.0f));

  current_world_ = 0;
  current_map_ = 0x00;
  current_tile_ = 2;
  ClickWorld(3 * 16 + 8, 5 * 16 + 8);

  current_world_ = 1;
  current_map_ = 0x40;
  current_tile_ = 3;
  ClickWorld(4 * 16 + 8, 6 * 16 + 8);

  current_world_ = 2;
  current_map_ = 0x80;
  current_tile_ = 4;
  ClickWorld(2 * 16 + 8, 7 * 16 + 8);

  const auto single_tiles = *overworld_->mutable_map_tiles();
  const auto single_bmp_00 = (*maps_)[0x00].vector();
  const auto single_bmp_40 = (*maps_)[0x40].vector();
  const auto single_bmp_80 = (*maps_)[0x80].vector();
  const auto single_undo = undo_points_;
  ASSERT_EQ(single_undo.size(), 3u);

  // Reset model, bitmaps, and undo state back to initial baseline.
  *overworld_->mutable_map_tiles() = initial_tiles_;
  InitializeMapBitmap(0x00);
  InitializeMapBitmap(0x40);
  InitializeMapBitmap(0x80);
  rom_.ClearDirty();
  undo_points_.clear();
  finalize_count_ = 0;
  refresh_count_ = 0;
  refreshed_maps_.clear();

  // 2. Paint the same three cells in Unified mode while current_world_ stays 0
  // (simulating a pinned LW map or cross-world click before world switch).
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  layout_mode_ = OverworldCanvasLayoutMode::kUnified;
  canvas_.SetCanvasSize(unified.CanvasSize());
  current_world_ = 0;
  current_map_ = 0x00;

  const auto paint_unified = [&](int map_id, int tx, int ty, int tile_id) {
    const ImVec2 origin = unified.MapOrigin(map_id);
    SetView(1.0f, origin);
    current_tile_ = tile_id;
    ClickWorld(origin.x + tx * 16 + 8, origin.y + ty * 16 + 8);
  };
  paint_unified(0x00, 3, 5, 2);
  paint_unified(0x40, 4, 6, 3);
  paint_unified(0x80, 2, 7, 4);

  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world,
            single_tiles.light_world);
  EXPECT_EQ(overworld_->mutable_map_tiles()->dark_world,
            single_tiles.dark_world);
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world,
            single_tiles.special_world);
  EXPECT_EQ((*maps_)[0x00].vector(), single_bmp_00);
  EXPECT_EQ((*maps_)[0x40].vector(), single_bmp_40);
  EXPECT_EQ((*maps_)[0x80].vector(), single_bmp_80);
  EXPECT_EQ(undo_points_, single_undo);
  EXPECT_TRUE(rom_.dirty());
}

TEST_F(TilePaintingManagerGestureTest,
       UnifiedCrossGutterStrokeAndBrushWriteOnlyStartMap) {
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  layout_mode_ = OverworldCanvasLayoutMode::kUnified;
  canvas_.SetCanvasSize(unified.CanvasSize());
  InitializeMapBitmap(0x07);
  InitializeMapBitmap(0x80);
  current_world_ = 0;
  current_map_ = 0x07;
  current_mode_ = EditingMode::DRAW_TILE;
  current_tile_ = 3;

  // Center viewport across the LW $07 -> 32px gutter [4096,4128) -> SW $80 seam.
  SetView(1.0f, ImVec2(4000.0f, 0.0f));
  const ImVec2 start_lw = AtWorld(4088.0f, 40.0f);   // LW $07 tile (255, 2)
  const ImVec2 in_gutter = AtWorld(4112.0f, 40.0f);  // Gutter x=4112
  const ImVec2 on_sw = AtWorld(4136.0f, 40.0f);      // SW $80 tile (0, 2)
  const ImVec2 back_lw = AtWorld(4072.0f, 40.0f);    // LW $07 tile (254, 2)

  Frame(start_lw);
  Frame(start_lw, /*left_down=*/true);
  Frame(in_gutter, /*left_down=*/true);
  Frame(on_sw, /*left_down=*/true);
  // Returning to LW without releasing must NOT resume a stopped stroke.
  Frame(back_lw, /*left_down=*/true);
  Frame(back_lw, /*left_down=*/false);

  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[255][2], 3);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[254][2],
            initial_tiles_.light_world[254][2]);
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world,
            initial_tiles_.special_world);
  EXPECT_EQ(overworld_->mutable_map_tiles()->dark_world,
            initial_tiles_.dark_world);
  EXPECT_EQ(undo_points_,
            (std::vector<std::array<int, 5>>{{0x07, 0, 255, 2, 0}}));
  EXPECT_EQ(finalize_count_, 1);

  // A 2x2 paste anchored at the east edge of LW $07 clips at x=255 and never
  // spills into SW $80.
  const TileBrush two_by_two{2, 2, {1, 2, 3, 4}};
  ASSERT_TRUE(PasteAt(AtWorld(4088.0f, 80.0f), two_by_two).ok());
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[255][5], 1);
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[255][6], 3);
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world,
            initial_tiles_.special_world);
}

TEST_F(TilePaintingManagerGestureTest,
       UnifiedGutterAndSouthEastQuadrantClicksWriteNothing) {
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  layout_mode_ = OverworldCanvasLayoutMode::kUnified;
  canvas_.SetCanvasSize(unified.CanvasSize());
  current_world_ = 0;
  current_map_ = 0x00;
  current_tile_ = 3;

  const std::vector<ImVec2> dead_zones = {
      ImVec2(4112.0f, 64.0f),    // Vertical gutter between LW and SW
      ImVec2(64.0f, 4112.0f),    // Horizontal gutter between LW and DW
      ImVec2(4112.0f, 4112.0f),  // Gutter intersection
      ImVec2(4200.0f, 4200.0f),  // Empty south-east quadrant
  };

  for (const ImVec2& pt : dead_zones) {
    SetView(1.0f, ImVec2(pt.x - 64.0f, pt.y - 64.0f));
    current_mode_ = EditingMode::DRAW_TILE;
    ClickWorld(pt.x, pt.y);
    ExpectUnchanged();

    current_mode_ = EditingMode::FILL_TILE;
    ClickWorld(pt.x, pt.y);
    ExpectUnchanged();

    toasts_.clear();
    ASSERT_TRUE(
        PasteAt(AtWorld(pt.x, pt.y), TileBrush{2, 2, {1, 2, 3, 4}}).ok());
    ExpectUnchanged();
    ASSERT_EQ(toasts_.size(), 1u);
    EXPECT_EQ(toasts_[0].first, "No map under cursor");
    EXPECT_EQ(toasts_[0].second, ToastType::kInfo);
  }

  // PlaceBrushAt on gutter (tile 256, 0 -> px 4096, 0) and SE quadrant (300, 300).
  toasts_.clear();
  ASSERT_TRUE(manager_->PlaceBrushAt({1, 1, {3}}, 256, 0).ok());
  ASSERT_TRUE(manager_->PlaceBrushAt({1, 1, {3}}, 300, 300).ok());
  ExpectUnchanged();
  ASSERT_EQ(toasts_.size(), 2u);
  EXPECT_EQ(toasts_[0].first, "No map under cursor");
  EXPECT_EQ(toasts_[0].second, ToastType::kInfo);
  EXPECT_EQ(toasts_[1].first, "No map under cursor");
  EXPECT_EQ(toasts_[1].second, ToastType::kInfo);

  // Valid-map PlaceBrushAt and PasteBrush do not emit the no-map toast.
  toasts_.clear();
  InitializeMapBitmap(0x00);
  ASSERT_TRUE(manager_->PlaceBrushAt({1, 1, {3}}, 1, 1).ok());
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[1][1], 3);
  SetView(1.0f, ImVec2(0.0f, 0.0f));
  ASSERT_TRUE(PasteAt(AtWorld(40.0f, 40.0f), TileBrush{1, 1, {5}}).ok());
  EXPECT_EQ(overworld_->mutable_map_tiles()->light_world[2][2], 5);
  EXPECT_TRUE(toasts_.empty());
}

TEST_F(TilePaintingManagerGestureTest,
       UnifiedModeSupportsToolsEyedropperGuardedCellsAndCrossWorldGhost) {
  layout_mode_ = OverworldCanvasLayoutMode::kUnified;
  current_world_ = 0;
  current_map_ = 0;
  InitializeMapBitmap(0x40);
  InitializeMapBitmap(0x80);
  auto& dark = overworld_->mutable_map_tiles()->dark_world;
  dark[0][0] = 4;
  initial_tiles_ = *overworld_->mutable_map_tiles();

  // Tool toggles enable DRAW_TILE and FILL_TILE in Unified without blocking.
  current_mode_ = EditingMode::MOUSE;
  manager_->ToggleBrushTool();
  EXPECT_EQ(current_mode_, EditingMode::DRAW_TILE);
  manager_->ActivateFillTool();
  EXPECT_EQ(current_mode_, EditingMode::FILL_TILE);
  EXPECT_TRUE(toasts_.empty());
  current_mode_ = EditingMode::MOUSE;

  // Eyedropper works read-only across DW block when current_world_ == 0.
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  const ImVec2 dw_origin = unified.BlockOrigin(1);
  SetView(0.25f, ImVec2(dw_origin.x, dw_origin.y));
  bool picked = false;
  Frame(At(2, 2), false, false,
        [&] { picked = manager_->PickTile16FromHoveredCanvas(); });
  EXPECT_TRUE(picked);
  EXPECT_EQ(current_tile_, 4);
  ExpectUnchanged();

  // DrawMapCellsGhost draws the cross-world ghost for DW map $40 even while
  // current_world==0, using the Unified block origin and without mutating map tiles.
  int texture_tag = 0;
  struct ScopedTextureReset {
    gfx::Bitmap& bitmap;
    ~ScopedTextureReset() { bitmap.set_texture(nullptr); }
  } reset{blockset_.atlas};
  blockset_.atlas.set_texture(&texture_tag);
  const ImTextureID atlas_texture = (ImTextureID)(intptr_t)&texture_tag;
  const auto count_images = [&] {
    int indices = 0;
    const auto* draw_data = ImGui::GetDrawData();
    for (const auto* draw_list : draw_data->CmdLists) {
      for (const auto& command : draw_list->CmdBuffer) {
        if (command.TexRef._TexData != nullptr &&
            command.TexRef._TexData->GetTexID() == ImTextureID_Invalid) {
          continue;
        }
        if (command.GetTexID() == atlas_texture)
          indices += command.ElemCount;
      }
    }
    return indices;
  };
  canvas_.SetCanvasSize(unified.CanvasSize());
  SetView(1.0f, ImVec2(0.0f, 0.0f));
  Frame(Outside(), false, false, [&] {
    manager_->DrawMapCellsGhost(0x40, {{0, 0, 3, true, 0, 0}}, 180);
  });
  EXPECT_EQ(count_images(), 6);
  ExpectUnchanged();

  // ApplyGuardedCells in Unified addresses the proposal's map_id directly
  // without requiring current_world_ == WorldForMap(map_id).
  const auto applied_dw = manager_->ApplyGuardedCells(0x40, {{0, 0, 4, 2}});
  ASSERT_TRUE(applied_dw.ok()) << applied_dw.status();
  EXPECT_EQ(*applied_dw, 1);
  EXPECT_EQ(overworld_->mutable_map_tiles()->dark_world[0][0], 2);

  const auto applied_sw = manager_->ApplyGuardedCells(0x80, {{1, 1, 0, 3}});
  ASSERT_TRUE(applied_sw.ok()) << applied_sw.status();
  EXPECT_EQ(*applied_sw, 1);
  EXPECT_EQ(overworld_->mutable_map_tiles()->special_world[1][1], 3);
}

TEST(PatternBrushBrowserTest, CuratedCrenelAndKalyxoPatternsAreValidAndTagged) {
  const auto& builtins = BuiltinCrenelAndKalyxoPatterns();
  ASSERT_FALSE(builtins.empty());
  for (const auto& preset : builtins) {
    EXPECT_TRUE(preset.valid()) << preset.id;
    EXPECT_TRUE(preset.AsBrush().valid()) << preset.id;
  }

  const ShapePreset* cliff_a =
      FindBuiltinPatternPreset("builtin-crenel-cliff-5tier-a");
  ASSERT_NE(cliff_a, nullptr);
  EXPECT_EQ(cliff_a->width, 1);
  EXPECT_EQ(cliff_a->height, 5);
  EXPECT_EQ(cliff_a->tiles,
            (std::vector<int>{0x46E, 0x3C6, 0x3C2, 0x54B, 0x766}));
  EXPECT_EQ(InferPatternBrushCategory(*cliff_a), PatternBrushCategory::kCliff);

  const ShapePreset* drop_l =
      FindBuiltinPatternPreset("builtin-crenel-drop-left");
  ASSERT_NE(drop_l, nullptr);
  EXPECT_EQ(drop_l->tiles,
            (std::vector<int>{0xC16, 0x935, 0xB26, 0xB26, 0x90C}));
  EXPECT_EQ(InferPatternBrushCategory(*drop_l), PatternBrushCategory::kCorner);

  const ShapePreset* drop_r =
      FindBuiltinPatternPreset("builtin-crenel-drop-right");
  ASSERT_NE(drop_r, nullptr);
  EXPECT_EQ(drop_r->tiles,
            (std::vector<int>{0xC72, 0x9D7, 0xD05, 0xD05, 0x6FC}));
  EXPECT_EQ(InferPatternBrushCategory(*drop_r), PatternBrushCategory::kCorner);

  const ShapePreset* stairs =
      FindBuiltinPatternPreset("builtin-crenel-stairs-2x5");
  ASSERT_NE(stairs, nullptr);
  EXPECT_EQ(stairs->width, 2);
  EXPECT_EQ(stairs->height, 5);
  EXPECT_EQ(stairs->tiles,
            (std::vector<int>{0x70F, 0x802, 0x9D5, 0x933, 0xAA1, 0x70A, 0xBBE,
                              0x70A, 0x9C8, 0xA8B}));
  EXPECT_EQ(InferPatternBrushCategory(*stairs), PatternBrushCategory::kStair);

  const ShapePreset* bridge =
      FindBuiltinPatternPreset("builtin-wood-bridge-1x3");
  ASSERT_NE(bridge, nullptr);
  EXPECT_EQ(bridge->width, 1);
  EXPECT_EQ(bridge->height, 3);
  EXPECT_EQ(bridge->tiles, (std::vector<int>{0xA4B, 0xA4A, 0xA43}));
  EXPECT_EQ(InferPatternBrushCategory(*bridge), PatternBrushCategory::kBridge);

  // Validate CreateBrushFromTiles error guards.
  EXPECT_FALSE(TilePaintingManager::CreateBrushFromTiles(0, 1, {}).ok());
  EXPECT_FALSE(TilePaintingManager::CreateBrushFromTiles(2, 2, {1, 2}).ok());
  EXPECT_FALSE(TilePaintingManager::CreateBrushFromTiles(1, 1, {-1}).ok());
  EXPECT_FALSE(TilePaintingManager::CreateBrushFromTiles(1, 1, {0x10000}).ok());
  EXPECT_TRUE(TilePaintingManager::CreateBrushFromTiles(1, 2, {1, -1}).ok());
}

TEST_F(TilePaintingManagerGestureTest,
       SaveSelectionAsBrushCapturesSelectionAndRoundTripsJson) {
  canvas_.SetCanvasSize(ImVec2(1024, 1024));
  host_size_ = ImVec2(640, 640);
  auto& world = overworld_->mutable_map_tiles()->light_world;
  const std::vector<int> expected_tiles = {
      0x70F, 0x802, 0x9D5, 0x933, 0xAA1, 0x70A, 0xBBE, 0x70A, 0x9C8, 0xA8B,
  };
  for (int y = 0; y < 5; ++y) {
    for (int x = 0; x < 2; ++x) {
      world[4 + x][4 + y] = static_cast<uint16_t>(expected_tiles[y * 2 + x]);
    }
  }
  initial_tiles_ = *overworld_->mutable_map_tiles();

  SetView(1.5f, ImVec2(32.0f, 32.0f));
  const ImVec2 drag_start = AtWorld(4 * 16 + 4, 4 * 16 + 4);
  const ImVec2 drag_end = AtWorld(5 * 16 + 10, 8 * 16 + 12);
  Frame(drag_start);
  Frame(drag_start, false, true);
  Frame(drag_end, false, true);
  Frame(drag_end, false, false);
  ASSERT_TRUE(canvas_.select_rect_active());
  EXPECT_EQ(canvas_.selected_tiles().size(), 10u);

  const auto captured = manager_->CreateBrushFromSelection();
  ASSERT_TRUE(captured.ok()) << captured.status();
  EXPECT_EQ(captured->width, 2);
  EXPECT_EQ(captured->height, 5);
  EXPECT_EQ(captured->tile_ids, expected_tiles);
  EXPECT_EQ(manager_->ActiveSelectionWorld(), 0);

  const auto nonce = static_cast<uint64_t>(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  const auto temp_dir = std::filesystem::temp_directory_path() /
                        ("tile_paint_brush_rt_" + std::to_string(nonce));
  std::filesystem::create_directories(temp_dir);
  const auto json_path = temp_dir / "overworld_shape_presets.json";

  ShapePresetLibrary library;
  ASSERT_TRUE(library.LoadScope(ShapePresetScope::kProject, json_path).ok());

  SaveSelectionBrushOptions opts;
  opts.name = "Red Rock Stairs";
  opts.category = PatternBrushCategory::kStair;
  opts.extra_tags = {"crenel", "2x5"};
  opts.area_gfx = 0x42;
  opts.note = "Saved from selection";
  opts.scope = ShapePresetScope::kProject;

  const auto saved = SaveManagerSelectionAsBrush(library, *manager_, opts);
  ASSERT_TRUE(saved.ok()) << saved.status();
  EXPECT_EQ(saved->name, "Red Rock Stairs");
  EXPECT_EQ(saved->width, 2);
  EXPECT_EQ(saved->height, 5);
  EXPECT_EQ(saved->tiles, expected_tiles);
  EXPECT_EQ(InferPatternBrushCategory(*saved), PatternBrushCategory::kStair);
  EXPECT_EQ(saved->compatibility.world, 0);
  EXPECT_EQ(saved->compatibility.area_gfx, 0x42);
  EXPECT_TRUE(std::filesystem::exists(json_path));

  ShapePresetLibrary reloaded;
  ASSERT_TRUE(reloaded.LoadScope(ShapePresetScope::kProject, json_path).ok());
  const ShapePreset* round_tripped =
      reloaded.Find(ShapePresetScope::kProject, saved->id);
  ASSERT_NE(round_tripped, nullptr);
  EXPECT_EQ(*round_tripped, *saved);

  const auto stair_items = FilterPatternBrushItems(
      reloaded, std::nullopt, /*include_library=*/true,
      /*include_builtin=*/true, PatternBrushCategory::kStair, "", "Red Rock");
  ASSERT_EQ(stair_items.size(), 1u);
  EXPECT_FALSE(stair_items[0].is_builtin);
  EXPECT_EQ(stair_items[0].preset->id, saved->id);

  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
}

TEST_F(TilePaintingManagerGestureTest,
       MultiTileBrushDefaultsToFreeDragAndSupportsShiftStrideRepeat) {
  current_mode_ = EditingMode::DRAW_TILE;
  EXPECT_EQ(manager_->brush_drag_mode(),
            TilePaintingManager::BrushDragMode::kFree);
  EXPECT_FALSE(manager_->is_stride_repeat_mode());

  // 2x1 brush [3, 4].
  manager_->SetSelectionBrush(TileBrush{2, 1, {3, 4}});

  // Default Free mode: plain drag from tile (2, 2) to (3, 2) paints freely at
  // every hovered tile (1-tile step, overwriting (3, 2) with 3 and (4, 2)=4).
  Frame(At(2 * 16 + 4, 2 * 16 + 4), /*left_down=*/false);
  Frame(At(2 * 16 + 4, 2 * 16 + 4), /*left_down=*/true);
  EXPECT_FALSE(manager_->is_drag_repeat_active());
  Frame(At(3 * 16 + 4, 2 * 16 + 4), /*left_down=*/true);
  Frame(At(3 * 16 + 4, 2 * 16 + 4), /*left_down=*/false);

  const auto& lw = overworld_->GetMapTiles(0);
  EXPECT_EQ(lw[2][2], 3);
  EXPECT_EQ(lw[3][2], 3);
  EXPECT_EQ(lw[4][2], 4);

  // Shift+drag in Free mode: axis-locked stride repeat (stride = 2 tiles).
  // Dragging from (2, 5) through (3, 5) to (4, 6) stays locked to y=5 and
  // stamps cleanly at x=2 and x=4 without smudging x=3.
  ImGuiIO& io = ImGui::GetIO();
  io.AddKeyEvent(ImGuiMod_Shift, true);
  Frame(At(2 * 16 + 4, 5 * 16 + 4), /*left_down=*/false);
  Frame(At(2 * 16 + 4, 5 * 16 + 4), /*left_down=*/true);
  EXPECT_TRUE(manager_->is_drag_repeat_active());
  EXPECT_EQ(manager_->drag_repeat_axis(),
            TilePaintingManager::DragRepeatAxis::kNone);
  Frame(At(3 * 16 + 4, 5 * 16 + 4), /*left_down=*/true);
  EXPECT_EQ(lw[2][5], 3);
  EXPECT_EQ(lw[3][5], 4);
  EXPECT_EQ(lw[4][5], 0);
  Frame(At(4 * 16 + 4, 6 * 16 + 4), /*left_down=*/true);
  EXPECT_EQ(manager_->drag_repeat_axis(),
            TilePaintingManager::DragRepeatAxis::kHorizontal);
  Frame(At(4 * 16 + 4, 6 * 16 + 4), /*left_down=*/false);
  io.AddKeyEvent(ImGuiMod_Shift, false);

  EXPECT_FALSE(manager_->is_drag_repeat_active());
  EXPECT_EQ(lw[2][5], 3);
  EXPECT_EQ(lw[3][5], 4);
  EXPECT_EQ(lw[4][5], 3);
  EXPECT_EQ(lw[5][5], 4);
  EXPECT_EQ(lw[4][6], 0);
}

TEST_F(TilePaintingManagerGestureTest,
       StrideRepeatToggleDragsSymmetricallyWithoutShift) {
  current_mode_ = EditingMode::DRAW_TILE;
  manager_->ToggleBrushDragMode();
  EXPECT_TRUE(manager_->is_stride_repeat_mode());

  // 2x1 brush [1, 2], dragging LEFT from x=6 without Shift.
  manager_->SetSelectionBrush(TileBrush{2, 1, {1, 2}});
  Frame(At(6 * 16 + 4, 8 * 16 + 4), /*left_down=*/false);
  Frame(At(6 * 16 + 4, 8 * 16 + 4), /*left_down=*/true);
  EXPECT_TRUE(manager_->is_drag_repeat_active());

  // Moving 1 tile left (dx = -1) must NOT prematurely stamp (symmetric with +1).
  Frame(At(5 * 16 + 4, 8 * 16 + 4), /*left_down=*/true);
  const auto& lw = overworld_->GetMapTiles(0);
  EXPECT_EQ(lw[4][8], 0);
  EXPECT_EQ(lw[5][8], 0);
  EXPECT_EQ(lw[6][8], 1);
  EXPECT_EQ(lw[7][8], 2);

  // Moving a full 2-tile stride left (dx = -2) stamps cleanly at x=4.
  Frame(At(4 * 16 + 4, 8 * 16 + 4), /*left_down=*/true);
  Frame(At(4 * 16 + 4, 8 * 16 + 4), /*left_down=*/false);
  EXPECT_EQ(lw[4][8], 1);
  EXPECT_EQ(lw[5][8], 2);
  EXPECT_EQ(lw[6][8], 1);
  EXPECT_EQ(lw[7][8], 2);

  manager_->ToggleBrushDragMode();
  EXPECT_FALSE(manager_->is_stride_repeat_mode());
}

TEST_F(TilePaintingManagerGestureTest,
       EscDuringStrideRepeatDragRollsBackAllPartialTilesWithoutCommit) {
  current_mode_ = EditingMode::DRAW_TILE;
  manager_->SetBrushDragMode(TilePaintingManager::BrushDragMode::kStrideRepeat);
  manager_->SetSelectionBrush(TileBrush{2, 1, {3, 4}});

  const auto& lw = overworld_->GetMapTiles(0);
  ASSERT_EQ(lw[2][5], 0);
  ASSERT_EQ(lw[3][5], 0);
  ASSERT_EQ(lw[4][5], 0);
  ASSERT_EQ(lw[5][5], 0);

  // Start stride-repeat drag and stamp two brush footprints across x=2..5.
  Frame(At(2 * 16 + 4, 5 * 16 + 4), /*left_down=*/false);
  Frame(At(2 * 16 + 4, 5 * 16 + 4), /*left_down=*/true);
  Frame(At(4 * 16 + 4, 5 * 16 + 4), /*left_down=*/true);
  ASSERT_TRUE(manager_->is_drag_repeat_active());
  ASSERT_EQ(lw[2][5], 3);
  ASSERT_EQ(lw[5][5], 4);

  // Press Escape mid-drag while left button is still held: abort & roll back.
  ImGuiIO& io = ImGui::GetIO();
  io.AddKeyEvent(ImGuiKey_Escape, true);
  Frame(At(4 * 16 + 4, 5 * 16 + 4), /*left_down=*/true);
  io.AddKeyEvent(ImGuiKey_Escape, false);

  EXPECT_FALSE(manager_->HasActiveGesture());
  EXPECT_FALSE(manager_->is_drag_repeat_active());
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_EQ(lw[2][5], 0);
  EXPECT_EQ(lw[3][5], 0);
  EXPECT_EQ(lw[4][5], 0);
  EXPECT_EQ(lw[5][5], 0);

  // Continued hold + release after cancel must not repaint or finalize.
  Frame(At(6 * 16 + 4, 5 * 16 + 4), /*left_down=*/true);
  Frame(At(6 * 16 + 4, 5 * 16 + 4), /*left_down=*/false);
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_EQ(lw[6][5], 0);
}

TEST_F(TilePaintingManagerGestureTest,
       RightClickDuringLeftDragPaintCancelsAndRollsBackWithoutSampling) {
  current_mode_ = EditingMode::DRAW_TILE;
  current_tile_ = 4;
  manager_->SetSelectionBrush(TileBrush{2, 1, {3, 4}});

  const auto& lw = overworld_->GetMapTiles(0);
  Frame(At(2 * 16 + 4, 2 * 16 + 4), /*left_down=*/false);
  Frame(At(2 * 16 + 4, 2 * 16 + 4), /*left_down=*/true);
  Frame(At(3 * 16 + 4, 2 * 16 + 4), /*left_down=*/true);
  ASSERT_EQ(lw[2][2], 3);
  ASSERT_EQ(lw[3][2], 3);
  ASSERT_EQ(lw[4][2], 4);

  // Right-click while left-dragging cancels paint and rolls back mutations
  // without triggering eyedropper sampling of the tile underneath.
  Frame(At(3 * 16 + 4, 2 * 16 + 4), /*left_down=*/true, /*right_down=*/true);
  Frame(At(3 * 16 + 4, 2 * 16 + 4), /*left_down=*/false, /*right_down=*/false);

  EXPECT_FALSE(manager_->HasActiveGesture());
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_EQ(current_tile_, 4);
  EXPECT_EQ(lw[2][2], 0);
  EXPECT_EQ(lw[3][2], 0);
  EXPECT_EQ(lw[4][2], 0);
}

TEST_F(TilePaintingManagerGestureTest,
       DragHysteresisIgnoresSubThresholdBorderJitter) {
  current_mode_ = EditingMode::DRAW_TILE;
  current_tile_ = 3;
  manager_->SetDragHysteresis(4.0f);

  const auto& lw = overworld_->GetMapTiles(0);
  ASSERT_EQ(lw[0][0], 1);
  ASSERT_EQ(lw[1][0], 2);

  // Click near the right border of tile (0, 0) at x=15, then jitter 2px into
  // tile (1, 0) at x=17 while holding left-mouse (< 4px deadband).
  Frame(At(15.0f, 8.0f), /*left_down=*/false);
  Frame(At(15.0f, 8.0f), /*left_down=*/true);
  EXPECT_EQ(lw[0][0], 3);
  EXPECT_FALSE(manager_->is_paint_drag_engaged());

  Frame(At(17.0f, 8.0f), /*left_down=*/true);
  EXPECT_FALSE(manager_->is_paint_drag_engaged());
  EXPECT_EQ(lw[1][0], 2);  // Neighbor tile untouched by sub-threshold jitter.

  // Drag past deadband (16px >= 4px) -> drag engages and paints tile (1, 0).
  Frame(At(24.0f, 8.0f), /*left_down=*/true);
  EXPECT_TRUE(manager_->is_paint_drag_engaged());
  EXPECT_EQ(lw[1][0], 3);

  Frame(At(24.0f, 8.0f), /*left_down=*/false);
  EXPECT_EQ(finalize_count_, 1);
}

// ===========================================================================
// Verified brush: fail-closed paste guard (formation placement binding)
// ===========================================================================

namespace {
TilePaintingManager::VerifiedVerdict MakeVerdict(bool allowed,
                                                 uint64_t fingerprint) {
  TilePaintingManager::VerifiedVerdict v;
  v.allowed = allowed;
  v.fingerprint = fingerprint;
  v.headline = allowed ? "Verified" : "Blocked: test";
  return v;
}
}  // namespace

TEST_F(TilePaintingManagerGestureTest,
       EventEditConsumesPasteWithoutTerrainWrites) {
  const TileBrush raw{1, 1, {2}};
  const TileBrush checked{2, 1, {3, 4}};
  const auto mouse = At(36, 36);
  event_preview_ = event_edit_ = true;
  auto expect_denied = [&](const TileBrush& brush) {
    toasts_.clear();
    ASSERT_TRUE(PasteAt(mouse, brush).ok());
    ExpectUnchanged();
    EXPECT_EQ(event_writes_, 0);
    EXPECT_EQ(project_paint_calls_, 0);
    ASSERT_EQ(toasts_.size(), 1u);
    EXPECT_NE(toasts_[0].first.find("event editing"), std::string::npos);
    EXPECT_EQ(toasts_[0].second, ToastType::kInfo);
  };
  expect_denied(raw);
  manager_->SetVerifiedBrush(
      checked, [](int, TilePaintingManager::TilePosition, const TileBrush&, int,
                  int, bool) { return MakeVerdict(true, 1); });
  for (auto layout : {OverworldCanvasLayoutMode::kSingleWorld,
                      OverworldCanvasLayoutMode::kUnified}) {
    layout_mode_ = layout;
    expect_denied(raw);
    expect_denied(checked);
    EXPECT_TRUE(manager_->verified_brush_active());
  }

  // Showing the event preview alone must still allow a separate raw paste.
  event_edit_ = false;
  toasts_.clear();
  ASSERT_TRUE(PasteAt(mouse, raw).ok());
  EXPECT_TRUE(toasts_.empty());
  EXPECT_EQ(overworld_->GetMapTiles(0)[2][2], 2);
  EXPECT_EQ(undo_points_.size(), 1u);
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(event_writes_, 0);
}

TEST_F(TilePaintingManagerGestureTest,
       DestinationCancelThenRetryCommitsOnlyTheReleasedStamp) {
  BindDestinationGraphics();
  DestinationTexture().set_texture(&texture_tag_);
  current_mode_ = EditingMode::DRAW_TILE;
  manager_->SetVerifiedBrush(
      TileBrush{1, 1, {1}},
      [](int, TilePaintingManager::TilePosition, const TileBrush&, int, int,
         bool) {
        auto v = MakeVerdict(true, 11);
        v.variant = TilePaintingManager::DestinationBrush{
            TileBrush{3, 1, {3, -1, 4}}, 8, 3, 0, 0};
        return v;
      },
      true);
  const auto first = At(36, 36);
  const auto second = At(100, 84);
  const auto& tiles = overworld_->GetMapTiles(0);
  int selections = 0;
  select_map_hook_ = [&](int id) {
    EXPECT_EQ(id, 0);
    EXPECT_EQ(finalize_count_, 1);
    ++selections;
  };
  for (bool right : {false, true}) {
    // A clean document stays clean on cancel. Prior edits stay dirty.
    rom_.set_dirty(right);
    Frame(first);
    if (gfx::Arena::Get().HasPendingTextureCommand(
            gfx::Arena::TextureCommandType::UPDATE, &DestinationTexture())) {
      gfx::Arena::Get().ClearTextureQueue();
      Frame(first);
    }
    Frame(first, true);
    ASSERT_EQ(tiles[2][2], 3);
    ASSERT_EQ(tiles[3][2], 0);
    ASSERT_EQ(tiles[4][2], 4);
    EXPECT_EQ(finalize_count_, 0);
    if (!right)
      ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    Frame(first, true, right);
    if (!right)
      ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    Frame(second, true, right);
    Frame(second);
    EXPECT_EQ(tiles[2][2], 0);
    EXPECT_EQ(tiles[4][2], 0);
    EXPECT_EQ(tiles[6][5], 0);
    EXPECT_EQ(rom_.dirty(), right);
    EXPECT_EQ(selections, 0);
    EXPECT_EQ(finalize_count_, 0);
    EXPECT_TRUE(manager_->destination_brush_active());
  }
  EXPECT_EQ(cancel_count_, 2);
  // The map preview is provisional until the original release. Opening
  // Plan Art, hiding the pane or changing tools cannot commit it.
  for (int interruption = 0; interruption < 3; ++interruption) {
    SCOPED_TRACE(interruption);
    rom_.set_dirty(false);
    Frame(first);
    Frame(first, true);
    ASSERT_EQ(tiles[2][2], 3);
    if (interruption == 0) {
      suspend_canvas_gestures_ = true;
      Frame(first, true);
      suspend_canvas_gestures_ = false;
    } else if (interruption == 1) {
      ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
      ImGui::NewFrame();
      ImGui::Render();
    } else {
      current_mode_ = EditingMode::FILL_TILE;
    }
    Frame(first);
    current_mode_ = EditingMode::DRAW_TILE;
    EXPECT_EQ(tiles[2][2], 0);
    EXPECT_EQ(tiles[3][2], 0);
    EXPECT_EQ(tiles[4][2], 0);
    EXPECT_FALSE(rom_.dirty());
    EXPECT_EQ(finalize_count_, 0);
    EXPECT_EQ(selections, 0);
    EXPECT_EQ(cancel_count_, 3 + interruption);
    EXPECT_TRUE(manager_->destination_brush_active());
  }
  rom_.set_dirty(false);
  Frame(second);
  Frame(second, true);
  Frame(first, true);
  EXPECT_EQ(finalize_count_, 0);
  Frame(first);
  Frame(first);
  EXPECT_EQ(tiles[6][5], 3);
  EXPECT_EQ(tiles[7][5], 0);
  EXPECT_EQ(tiles[8][5], 4);
  EXPECT_EQ(tiles[2][2], 0);
  EXPECT_EQ(finalize_count_, 1);
  EXPECT_EQ(selections, 1);
  EXPECT_EQ(cancel_count_, 5);
  EXPECT_TRUE(rom_.dirty());
}

TEST_F(TilePaintingManagerGestureTest,
       DestinationPreservesNewerCellsOnRelease) {
  BindDestinationGraphics();
  DestinationTexture().set_texture(&texture_tag_);
  current_mode_ = EditingMode::DRAW_TILE;
  const auto arm = [&] {
    manager_->SetVerifiedBrush(
        TileBrush{1, 1, {1}},
        [](int, TilePaintingManager::TilePosition, const TileBrush&, int, int,
           bool) {
          auto v = MakeVerdict(true, 11);
          v.variant = TilePaintingManager::DestinationBrush{
              TileBrush{3, 1, {3, -1, 4}}, 8, 3, 0, 0};
          return v;
        },
        true);
  };
  auto& tiles = overworld_->GetMapTiles(0);
  const auto at = At(36, 36);
  for (int scenario = 0; scenario < 5; ++scenario) {
    SCOPED_TRACE(scenario);
    arm();
    tiles[2][2] = 0;
    tiles[3][2] = 0;
    tiles[4][2] = scenario == 1 ? 4 : 0;
    rom_.set_dirty(false);
    Frame(at);
    gfx::Arena::Get().ClearTextureQueue();
    Frame(at);
    undo_points_.clear();
    Frame(at, true);
    ASSERT_EQ(tiles[2][2], 3);
    EXPECT_EQ(undo_points_.size(), scenario == 1 ? 1u : 2u);
    ASSERT_EQ(tiles[4][2], 4);
    if (scenario == 3) {
      EXPECT_FALSE(manager_->PlaceBrushAt(TileBrush{1, 1, {1}}, 8, 8).ok());
      EXPECT_FALSE(manager_->PasteBrush(TileBrush{1, 1, {1}}).ok());
    }
    ASSERT_EQ(tiles[8][8], 0);
    if (scenario == 3) {
      manager_->ClearSelectionBrush();
    } else {
      // A change inside the transparent hole is independent of the stamp.
      tiles[scenario == 4 ? 3 : 4][2] = 2;
      rom_.set_dirty(true);
      if (scenario == 2)
        manager_->CancelActiveGesture();
    }
    Frame(at);
    EXPECT_EQ(tiles[2][2], scenario == 4 ? 3 : 0);
    EXPECT_EQ(tiles[3][2], scenario == 4 ? 2 : 0);
    EXPECT_EQ(tiles[4][2], scenario == 4 ? 4 : scenario == 3 ? 0 : 2);
    EXPECT_EQ(rom_.dirty(), scenario != 3);
    EXPECT_EQ(finalize_count_, scenario == 4 ? 1 : 0);
    EXPECT_EQ(cancel_count_, std::min(scenario + 1, 4));
    EXPECT_EQ(selected_maps_.size(), scenario == 4 ? 1u : 0u);
  }
  // Two consecutive releases remain separate actions. The first stamp
  // has a hole. The second has a matching cell that belongs to the painter.
  UndoManager history;
  const auto remember = [&] {
    std::vector<OverworldTileChange> changes;
    for (const auto& [map, world, x, y, old] : undo_points_) {
      ASSERT_EQ(map, 0);
      ASSERT_EQ(world, 0);
      changes.push_back({x, y, old, tiles[x][y]});
    }
    history.Push(std::make_unique<OverworldTilePaintAction>(
        0, 0, std::move(changes), overworld_.get(), std::function<void()>{},
        std::function<void(int)>{}, false));
    undo_points_.clear();
  };
  ASSERT_EQ(undo_points_.size(), 2u);
  ASSERT_NO_FATAL_FAILURE(remember());
  tiles[8][5] = 4;
  const auto next = At(100, 84);
  Frame(next);
  gfx::Arena::Get().ClearTextureQueue();
  Frame(next);
  Frame(next, true);
  Frame(next);
  ASSERT_EQ(finalize_count_, 2);
  ASSERT_EQ(undo_points_.size(), 1u);
  ASSERT_EQ(tiles[6][5], 3);
  ASSERT_NO_FATAL_FAILURE(remember());
  tiles[8][5] = 2;
  auto both = tiles;
  auto first = both;
  first[6][5] = 0;
  auto neither = first;
  neither[2][2] = neither[4][2] = 0;
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(tiles, first);
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(tiles, neither);
  EXPECT_FALSE(history.CanUndo());
  ASSERT_TRUE(history.Redo().ok());
  EXPECT_EQ(tiles, first);
  ASSERT_TRUE(history.Redo().ok());
  EXPECT_EQ(tiles, both);
  EXPECT_FALSE(history.CanRedo());
}

TEST_F(TilePaintingManagerGestureTest,
       DestinationRequiresPreviewInReceivingPane) {
  const TileBrush seed{1, 1, {1}};
  manager_->SetVerifiedBrush(
      seed,
      [](int, TilePaintingManager::TilePosition, const TileBrush&, int, int,
         bool) {
        auto v = MakeVerdict(true, 11);
        v.variant = TilePaintingManager::DestinationBrush{TileBrush{1, 1, {3}},
                                                          8, 3, 0, 0};
        return v;
      },
      true);
  gui::Canvas other;
  other.Init("destination_second_canvas", ImVec2(512, 512));
  const auto denied = [&] {
    return manager_->VerifiedPasteDenialForTest(0, seed, {2, 2}, 1, 1);
  };
  manager_->RecordVerifiedPreviewForTest(0, {2, 2});
  EXPECT_FALSE(denied().has_value());
  manager_->SetTargetContext(&other, &current_world_, &current_map_, false);
  EXPECT_TRUE(denied().has_value());
  manager_->RecordVerifiedPreviewForTest(0, {2, 2});
  EXPECT_FALSE(denied().has_value());
  manager_->SetTargetContext(&canvas_, &current_world_, &current_map_, false);
  EXPECT_TRUE(denied().has_value());
  EXPECT_TRUE(manager_->destination_brush_active());
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_TRUE(undo_points_.empty());
}

TEST_F(TilePaintingManagerGestureTest,
       DestinationNeedsHoverAfterTransformOrHiddenFrame) {
  current_mode_ = EditingMode::DRAW_TILE;
  const TileBrush seed{1, 1, {1}};
  manager_->SetVerifiedBrush(
      seed,
      [](int, TilePaintingManager::TilePosition, const TileBrush&, int, int,
         bool) {
        auto v = MakeVerdict(true, 11);
        v.variant = TilePaintingManager::DestinationBrush{TileBrush{1, 1, {3}},
                                                          8, 3, 0, 0};
        return v;
      },
      true);
  const auto denied = [&] {
    return manager_->VerifiedPasteDenialForTest(0, seed, {2, 2}, 1, 1);
  };
  const auto hover = [&] {
    manager_->RecordVerifiedPreviewForTest(0, {2, 2});
    EXPECT_FALSE(denied().has_value());
  };
  hover();
  canvas_.set_scrolling(ImVec2(-3, -5));
  EXPECT_TRUE(denied().has_value());
  hover();
  canvas_.set_global_scale(2.0f);
  EXPECT_TRUE(denied().has_value());
  hover();
  // The canvas is absent for a frame. No mouse-leave event is available.
  for (int i = 0; i < 2; ++i) {
    ImGui::NewFrame();
    EXPECT_EQ(denied().has_value(), i == 1);
    ImGui::Render();
  }
  hover();
  EXPECT_TRUE(undo_points_.empty());
  EXPECT_EQ(finalize_count_, 0);
}

TEST_F(TilePaintingManagerGestureTest,
       DestinationSparseStampNeedsVisiblePaint) {
  BindDestinationGraphics();
  current_mode_ = EditingMode::DRAW_TILE;
  manager_->SetVerifiedBrush(
      TileBrush{1, 1, {1}},
      [](int, TilePaintingManager::TilePosition, const TileBrush&, int, int,
         bool) {
        auto v = MakeVerdict(true, 11);
        v.variant = TilePaintingManager::DestinationBrush{
            TileBrush{6, 1, {-1, -1, -1, -1, -1, 4}}, 8, 3, 0, 0};
        return v;
      },
      true);
  host_size_.x = 152;
  const auto cursor = At(100, 36);
  const auto& tiles = overworld_->GetMapTiles(0);
  Frame(cursor);
  ASSERT_TRUE(DestinationTexture().is_active());
  DestinationTexture().set_texture(&texture_tag_);
  gfx::Arena::Get().ClearTextureQueue();
  Frame(cursor, false, false, [&] {
    EXPECT_TRUE(canvas_.IsMouseHovering());
    EXPECT_LE(canvas_.draw_list()->GetClipRectMax().x, At(176, 36).x);
  });
  EXPECT_EQ(manager_->verified_last_headline(),
            "Move the painted tiles into view");
  Frame(cursor, true);
  Frame(cursor);
  EXPECT_EQ(tiles[11][2], 0);
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_TRUE(undo_points_.empty());

  // A pane can shrink on the click frame. Its logical canvas stays 256.
  host_size_.x = 400;
  Frame(cursor);
  Frame(cursor);
  host_size_.x = 152;
  Frame(cursor, true);
  Frame(cursor);
  EXPECT_EQ(tiles[11][2], 0);
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_TRUE(undo_points_.empty());

  host_size_.x = 400;
  Frame(cursor);
  Frame(cursor);
  Frame(cursor, true);
  Frame(cursor);
  EXPECT_EQ(tiles[6][2], 0);
  EXPECT_EQ(tiles[11][2], 4);
  EXPECT_EQ(finalize_count_, 1);
}

TEST_F(TilePaintingManagerGestureTest,
       DestinationUsesExactPreviewNotSeedBrush) {
  current_mode_ = EditingMode::DRAW_TILE;
  TileBrush destination{3, 1, {3, -1, 4}};
  bool bound = true;
  manager_->SetVerifiedBrush(
      TileBrush{1, 1, {1}},
      [&](int, TilePaintingManager::TilePosition, const TileBrush&, int, int,
          bool) {
        auto v = MakeVerdict(bound, 11);
        if (bound)
          v.variant =
              TilePaintingManager::DestinationBrush{destination, 8, 3, 0, 0};
        return v;
      },
      true);
  const auto first = At(2 * 16 + 4, 2 * 16 + 4);
  const auto second = At(6 * 16 + 4, 5 * 16 + 4);
  const auto& tiles = overworld_->GetMapTiles(0);
  // Neither the selected atlas nor an upload still in the queue is proof.
  Frame(first);
  Frame(first, true);
  Frame(first);
  EXPECT_EQ(tiles[2][2], 0);
  EXPECT_EQ(finalize_count_, 0);
  BindDestinationGraphics();
  Frame(first);
  ASSERT_TRUE(DestinationTexture().is_active());
  ASSERT_EQ(DestinationTexture().texture(), nullptr);
  EXPECT_EQ(DestinationTexture().vector()[0], 3);
  EXPECT_EQ(DestinationTexture().vector()[32], 4);
  Frame(first, true);
  Frame(first);
  EXPECT_EQ(tiles[2][2], 0);
  EXPECT_EQ(finalize_count_, 0);
  DestinationTexture().set_texture(&texture_tag_);
  gfx::Arena::Get().ClearTextureQueue();
  Frame(first);
  auto& color =
      (*overworld_->mutable_overworld_map(0)->mutable_current_palette())[3];
  const bool transparent = color.is_transparent();
  color.set_transparent(!transparent);
  Frame(first, true);
  Frame(first);
  EXPECT_EQ(tiles[2][2], 0);
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_EQ(DestinationTexture().palette()[3].is_transparent(), !transparent);
  EXPECT_TRUE(gfx::Arena::Get().HasPendingTextureCommand(
      gfx::Arena::TextureCommandType::UPDATE, &DestinationTexture()));
  Frame(first, true);
  Frame(first);
  EXPECT_EQ(finalize_count_, 0);
  color.set_transparent(transparent);
  Frame(first);
  gfx::Arena::Get().ClearTextureQueue();
  Frame(first);
  // Last pixel of the far tile changes without a new variant or palette.
  auto& atlas = const_cast<std::vector<uint8_t>&>(
      overworld_->mutable_overworld_map(0)->current_tile16_blockset());
  constexpr size_t last = 15 * 128 + 4 * 16 + 15;
  ASSERT_EQ(atlas.at(last), 4);
  atlas[last] = 7;
  Frame(first, true);
  Frame(first);
  EXPECT_EQ(tiles[2][2], 0);
  EXPECT_EQ(tiles[4][2], 0);
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_EQ(DestinationTexture().vector().at(15 * 512 + 47), 7);
  gfx::Arena::Get().ClearTextureQueue();
  Frame(first);
  // A new renderer handle has not been seen under this cursor yet,
  // even when every CPU pixel, palette entry and generation still matches.
  int replacement = 0;
  const auto generation = DestinationTexture().generation();
  DestinationTexture().set_texture(&replacement);
  EXPECT_EQ(DestinationTexture().generation(), generation);
  Frame(first, true);
  DestinationTexture().set_texture(&texture_tag_);
  EXPECT_EQ(tiles[2][2], 0);
  EXPECT_EQ(tiles[4][2], 0);
  EXPECT_NE(manager_->verified_last_denial().find("graphics changed"),
            std::string::npos);
  Frame(first);
  EXPECT_EQ(finalize_count_, 0);
  EXPECT_FALSE(manager_->verified_last_denial().empty());
  gfx::Arena::Get().ClearTextureQueue();
  Frame(first);
  EXPECT_TRUE(manager_->verified_last_denial().empty());
  EXPECT_EQ(manager_->verified_last_headline(), "Verified");
  Frame(Outside());
  EXPECT_TRUE(manager_->verified_last_headline().empty());
  Frame(first);
  EXPECT_EQ(manager_->verified_last_headline(), "Verified");
  EXPECT_EQ(finalize_count_, 0);
  // An unrelated tile in the same atlas must not invalidate the stamp.
  atlas[0] = 5;
  Frame(first, true);
  Frame(first, false);
  EXPECT_EQ(tiles[2][2], 3);
  EXPECT_EQ(tiles[3][2], 0);
  EXPECT_EQ(tiles[4][2], 4);
  EXPECT_EQ(finalize_count_, 1);
  Frame(second);
  destination = TileBrush{1, 2, {4, 3}};
  // Deliberately keep the evaluator fingerprint identical.
  Frame(second, true);
  Frame(second, false);
  EXPECT_EQ(tiles[6][5], 0);
  EXPECT_EQ(finalize_count_, 1);
  gfx::Arena::Get().ClearTextureQueue();
  Frame(second);
  Frame(second, true);
  Frame(second, false);
  EXPECT_EQ(tiles[6][5], 4);
  EXPECT_EQ(tiles[6][6], 3);
  EXPECT_EQ(finalize_count_, 2);
  bound = false;
  Frame(first);
  Frame(first, true);
  Frame(first, false);
  EXPECT_EQ(tiles[2][2], 3);
  EXPECT_EQ(finalize_count_, 2);
  manager_->SetSelectionBrush(TileBrush{1, 1, {1}});
  EXPECT_FALSE(manager_->destination_brush_active());
  EXPECT_FALSE(manager_->verified_brush_active());
}

TEST_F(TilePaintingManagerGestureTest,
       VerifiedPlacementRejectsStaleSecondClickThenRetries) {
  current_mode_ = EditingMode::DRAW_TILE;
  uint64_t revision = 1;
  manager_->SetVerifiedBrush(
      TileBrush{2, 1, {3, 4}},
      [&](int, TilePaintingManager::TilePosition, const TileBrush&, int, int,
          bool) { return MakeVerdict(true, revision); });
  const auto first = At(2 * 16 + 4, 2 * 16 + 4);
  const auto second = At(6 * 16 + 4, 5 * 16 + 4);
  const auto& tiles = overworld_->GetMapTiles(0);
  Frame(first);
  Frame(first, true);
  Frame(first, false);
  ASSERT_EQ(tiles[2][2], 3);
  ASSERT_EQ(tiles[3][2], 4);
  ASSERT_EQ(undo_points_.size(), 2u);
  ASSERT_EQ(finalize_count_, 1);
  Frame(second);
  ++revision;
  Frame(second, true);
  Frame(second, false);
  EXPECT_NE(manager_->verified_last_denial().find("changed"),
            std::string::npos);
  EXPECT_EQ(tiles[6][5], 0);
  EXPECT_EQ(tiles[7][5], 0);
  EXPECT_EQ(undo_points_.size(), 2u);
  EXPECT_EQ(finalize_count_, 1);
  Frame(second);
  Frame(second, true);
  Frame(second, false);
  EXPECT_TRUE(manager_->verified_last_denial().empty());
  EXPECT_EQ(tiles[6][5], 3);
  EXPECT_EQ(tiles[7][5], 4);
  EXPECT_EQ(tiles[2][2], 3);
  EXPECT_EQ(tiles[3][2], 4);
  EXPECT_EQ(undo_points_.size(), 4u);
  EXPECT_EQ(finalize_count_, 2);
}

TEST_F(TilePaintingManagerGestureTest, IdenticalManualSampleReplacesStamp) {
  manager_->SetSelectionBrush(TileBrush{2, 2, {1, 2, 3, 4}});
  const auto stamp = manager_->selection_id();
  ASSERT_NE(stamp, 0u);
  SelectFourTileBrush();
  const auto sample = manager_->selection_id();
  ASSERT_NE(sample, 0u);
  EXPECT_NE(sample, stamp);
  gui::Canvas other;
  other.Init("second_canvas", ImVec2(512, 512));
  manager_->SetTargetContext(&other, &current_world_, &current_map_);
  EXPECT_EQ(manager_->selection_id(), sample);
  ExpectBrush(2, 2, {1, 2, 3, 4});
  manager_->SetTargetContext(&canvas_, &current_world_, &current_map_);
  EXPECT_EQ(manager_->selection_id(), sample);
  manager_->ClearSelectionBrush();
  EXPECT_EQ(manager_->selection_id(), 0u);
  ExpectUnchanged();
}

TEST_F(TilePaintingManagerTest, ReloadingIdenticalStampGetsFreshIdentity) {
  const TileBrush stamp{2, 1, {3, 4}};
  manager_->SetSelectionBrush(stamp);
  const auto first = manager_->selection_id();
  ASSERT_NE(first, 0u);
  manager_->SetSelectionBrush(stamp);
  const auto second = manager_->selection_id();
  ASSERT_NE(second, 0u);
  EXPECT_NE(second, first);
  manager_ = std::make_unique<TilePaintingManager>(deps_, callbacks_);
  EXPECT_EQ(manager_->selection_id(), 0u);
  manager_->SetSelectionBrush(stamp);
  EXPECT_NE(manager_->selection_id(), first);
  EXPECT_NE(manager_->selection_id(), second);
  manager_->SetSelectionBrush(TileBrush{});
  EXPECT_EQ(manager_->selection_id(), 0u);
}

TEST_F(TilePaintingManagerGestureTest, SampleRectDisarmsVerifiedFormation) {
  canvas_.SetCanvasSize(ImVec2(1024, 1024));
  host_size_ = ImVec2(640, 640);
  SetView(1.5f, ImVec2(32.0f, 32.0f));
  const TileBrush verified{2, 1, {3, 4}};
  manager_->SetVerifiedBrush(
      verified, [](int, TilePaintingManager::TilePosition, const TileBrush&,
                   int, int, bool) { return MakeVerdict(false, 5); });
  ASSERT_TRUE(manager_->verified_brush_active());
  const ImVec2 start = AtWorld(4 * 16 + 4, 4 * 16 + 4);
  const ImVec2 end = AtWorld(5 * 16 + 10, 8 * 16 + 12);
  Frame(start);
  Frame(start, false, true);
  Frame(end, false, true);
  Frame(end, false, false);
  ASSERT_TRUE(canvas_.select_rect_active());
  ASSERT_NE(manager_->selection_brush(), nullptr);
  EXPECT_EQ(manager_->selection_brush()->tile_ids.size(), 10u);
  EXPECT_FALSE(manager_->verified_brush_active());
}

TEST_F(TilePaintingManagerTest,
       VerifiedBrushDeniesPasteWithoutPreviewAtCursor) {
  const TileBrush brush{2, 2, {1, 2, 3, 4}};
  manager_->SetVerifiedBrush(
      brush, [](int, TilePaintingManager::TilePosition, const TileBrush&, int,
                int, bool) { return MakeVerdict(true, 11); });
  ASSERT_TRUE(manager_->verified_brush_active());
  const auto denied =
      manager_->VerifiedPasteDenialForTest(2, brush, {10, 10}, 2, 2);
  ASSERT_TRUE(denied.has_value());
  EXPECT_NE(denied->find("no verified preview"), std::string::npos) << *denied;
}

TEST_F(TilePaintingManagerTest, VerifiedBrushAllowsOnlyThePreviewedVerdict) {
  const TileBrush brush{2, 2, {1, 2, 3, 4}};
  uint64_t fingerprint = 11;
  bool allowed = true;
  manager_->SetVerifiedBrush(
      brush, [&](int, TilePaintingManager::TilePosition, const TileBrush&, int,
                 int, bool) { return MakeVerdict(allowed, fingerprint); });
  manager_->RecordVerifiedPreviewForTest(2, {10, 10});
  // Same cursor, same verdict: allowed.
  EXPECT_FALSE(manager_->VerifiedPasteDenialForTest(2, brush, {10, 10}, 2, 2)
                   .has_value());
  // A different anchor than the one previewed: refused.
  EXPECT_TRUE(manager_->VerifiedPasteDenialForTest(2, brush, {11, 10}, 2, 2)
                  .has_value());
  // Border / graphics changed after the preview (fingerprint moved): stale.
  fingerprint = 12;
  const auto stale =
      manager_->VerifiedPasteDenialForTest(2, brush, {10, 10}, 2, 2);
  ASSERT_TRUE(stale.has_value());
  EXPECT_NE(stale->find("changed since the preview"), std::string::npos)
      << *stale;
  // Verdict turned blocked at paste time: refused with its headline.
  fingerprint = 11;
  allowed = false;
  const auto blocked =
      manager_->VerifiedPasteDenialForTest(2, brush, {10, 10}, 2, 2);
  ASSERT_TRUE(blocked.has_value());
  EXPECT_NE(blocked->find("Blocked"), std::string::npos) << *blocked;
  EXPECT_FALSE(manager_->verified_last_denial().empty());
}

TEST_F(TilePaintingManagerTest,
       VerifiedBrushRefusesTiledPasteAndRawBrushIsSeparate) {
  const TileBrush brush{2, 2, {1, 2, 3, 4}};
  manager_->SetVerifiedBrush(
      brush, [](int, TilePaintingManager::TilePosition, const TileBrush&,
                int width, int height, bool) {
        // The real evaluator refuses anything but the 1:1 footprint.
        return MakeVerdict(width == 2 && height == 2, 5);
      });
  manager_->RecordVerifiedPreviewForTest(0, {4, 4});
  EXPECT_TRUE(manager_->VerifiedPasteDenialForTest(0, brush, {4, 4}, 32, 32)
                  .has_value());

  // A different (raw/manual) brush is not the verified one: never guarded.
  const TileBrush raw{1, 1, {9}};
  EXPECT_FALSE(
      manager_->VerifiedPasteDenialForTest(0, raw, {4, 4}, 1, 1).has_value());

  // Loading any plain selection brush disarms verified mode entirely.
  manager_->SetSelectionBrush(brush);
  EXPECT_FALSE(manager_->verified_brush_active());
  EXPECT_FALSE(manager_->VerifiedPasteDenialForTest(0, brush, {99, 99}, 2, 2)
                   .has_value());
  manager_->SetVerifiedBrush(
      brush, [](int, TilePaintingManager::TilePosition, const TileBrush&, int,
                int, bool) { return MakeVerdict(true, 1); });
  ASSERT_TRUE(manager_->verified_brush_active());
  manager_->ClearSelectionBrush();
  EXPECT_FALSE(manager_->verified_brush_active());
}

TEST_F(TilePaintingManagerTest,
       VerifiedBrushFailsClosedOnInvalidBrushOrMissingEvaluator) {
  const TileBrush invalid{};
  manager_->SetVerifiedBrush(
      invalid, [](int, TilePaintingManager::TilePosition, const TileBrush&, int,
                  int, bool) { return MakeVerdict(true, 1); });
  EXPECT_FALSE(manager_->verified_brush_active());  // invalid brush never arms
  const TileBrush brush{1, 1, {3}};
  manager_->SetVerifiedBrush(brush, nullptr);
  EXPECT_FALSE(manager_->verified_brush_active());  // no evaluator never arms
  EXPECT_EQ(manager_->selection_brush(), nullptr);
}

}  // namespace
}  // namespace yaze::editor
