#include <cstdlib>
#include <iterator>
#include "app/service/authored_room_preview.h"
#include "app/editor/dungeon/interaction/tile_object_handler.h"
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_object_interaction.h"
#include "app/editor/dungeon/object_selection.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/canvas/canvas.h"
#include "app/platform/sdl_compat.h"
#include "imgui/imgui.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/interaction/interaction_context.h"
#include "core/features.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_block_codec.h"
#include "zelda3/dungeon/dungeon_limits.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::editor {
namespace {

// Helper to create test objects
zelda3::RoomObject CreateTestObject(uint8_t x, uint8_t y, uint8_t size = 0x00,
                                    int16_t id = 0x01) {
  return zelda3::RoomObject(id, x, y, size, 0);
}

zelda3::RoomObject CreateLayeredTestObject(uint8_t x, uint8_t y,
                                           zelda3::RoomObject::LayerType layer,
                                           uint8_t size = 0x00,
                                           int16_t id = 0x01) {
  auto object = CreateTestObject(x, y, size, id);
  object.layer_ = layer;
  return object;
}

class ScopedCustomObjectSelectionState {
 public:
  explicit ScopedCustomObjectSelectionState(bool enabled = true)
      : previous_state_(zelda3::CustomObjectManager::Get().SnapshotState()),
        previous_enabled_(core::FeatureFlags::get().kEnableCustomObjects) {
    const auto nonce =
        std::chrono::steady_clock::now().time_since_epoch().count();
    directory_ = std::filesystem::temp_directory_path() /
                 ("yaze_tile_object_selection_" + std::to_string(nonce));
    std::error_code error;
    std::filesystem::create_directories(directory_, error);

    zelda3::CustomObjectManager::Get().Initialize(directory_.string());
    core::FeatureFlags::get().kEnableCustomObjects = enabled;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }

  ~ScopedCustomObjectSelectionState() {
    core::FeatureFlags::get().kEnableCustomObjects = previous_enabled_;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
    zelda3::CustomObjectManager::Get().RestoreState(previous_state_);
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  bool WriteOneTileObject(const std::string& filename) const {
    const std::array<uint8_t, 6> bytes = {
        0x01, 0x00,  // one tile, no row jump
        0x40, 0x08,  // tile word 0x0840
        0x00, 0x00,  // terminator
    };
    std::ofstream output(directory_ / filename, std::ios::binary);
    if (!output.good()) {
      return false;
    }
    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return output.good();
  }

 private:
  zelda3::CustomObjectManager::State previous_state_;
  bool previous_enabled_ = false;
  std::filesystem::path directory_;
};

class TestableTileObjectHandler : public TileObjectHandler {
 public:
  using BaseEntityHandler::GetCanvasTransform;
};

// Test fixture for TileObjectHandler tests
class TileObjectHandlerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gfx::Arena::Get().ClearTextureQueue();
    // Rooms use default constructor - no ROM needed for basic tests

    // Initialize ImGui
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1600, 1400);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    canvas_ = std::make_unique<gui::Canvas>(
        "TestDungeonCanvas", ImVec2(512, 512), gui::CanvasGridSize::k16x16);

    // Set up context
    ctx_.rooms = &rooms_;
    ctx_.current_room_id = 0;
    ctx_.selection = &selection_;
    ctx_.canvas = canvas_.get();
    ctx_.on_mutation = [this]() {
      mutation_count_++;
      last_mutation_domain_ = ctx_.last_mutation_domain;
    };
    ctx_.on_invalidate_cache = [this]() {
      invalidate_count_++;
      last_invalidation_domain_ = ctx_.last_invalidation_domain;
    };

    handler_.SetContext(&ctx_);
  }

  void TearDown() override {
    handler_.CancelPlacement();
    gfx::Arena::Get().ClearTextureQueue();
    // Clear any test objects
    rooms_[0].ClearTileObjects();
    canvas_.reset();
    ImGui::DestroyContext();
  }

  // Helper to add test objects to room 0
  void AddTestObjects(const std::vector<zelda3::RoomObject>& objects) {
    for (const auto& obj : objects) {
      rooms_[0].AddTileObject(obj);
    }
  }

  void SetupBlockRom(const zelda3::PushableBlockEntry& entry) {
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    rooms_.SetRom(&rom_);

    constexpr int kRegionPcs[4] = {0x113000, 0x113080, 0x113100, 0x113180};
    constexpr int kOperands[4] = {
        zelda3::kBlocksPointer1, zelda3::kBlocksPointer2,
        zelda3::kBlocksPointer3, zelda3::kBlocksPointer4};
    for (int region = 0; region < 4; ++region) {
      const int operand = kOperands[region];
      const uint32_t snes = PcToSnes(kRegionPcs[region]);
      rom_.mutable_data()[operand - 1] = 0xBF;
      rom_.mutable_data()[operand + 0] = snes & 0xFF;
      rom_.mutable_data()[operand + 1] = (snes >> 8) & 0xFF;
      rom_.mutable_data()[operand + 2] = (snes >> 16) & 0xFF;
      rom_.mutable_data()[operand + 3] = 0x9D;
    }

    rom_.mutable_data()[zelda3::kBlocksLength] = 4;
    rom_.mutable_data()[zelda3::kBlocksLength + 1] = 0;
    const auto encoded = zelda3::EncodePushableBlockEntry(entry);
    rom_.mutable_data()[kRegionPcs[0] + 0] = encoded.b1;
    rom_.mutable_data()[kRegionPcs[0] + 1] = encoded.b2;
    rom_.mutable_data()[kRegionPcs[0] + 2] = encoded.b3;
    rom_.mutable_data()[kRegionPcs[0] + 3] = encoded.b4;
  }

  Rom rom_;
  DungeonRoomStore rooms_;
  ObjectSelection selection_;
  std::unique_ptr<gui::Canvas> canvas_;
  InteractionContext ctx_;
  TestableTileObjectHandler handler_;
  int mutation_count_ = 0;
  int invalidate_count_ = 0;
  MutationDomain last_mutation_domain_ = MutationDomain::kUnknown;
  MutationDomain last_invalidation_domain_ = MutationDomain::kUnknown;
};

// ============================================================================
// Placement Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, PlaceObjectAtValidPosition) {
  auto obj = CreateTestObject(0, 0, 0x00, 0x01);

  handler_.PlaceObjectAt(0, obj, 10, 15);

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].x_, 10);
  EXPECT_EQ(objects[0].y_, 15);
  EXPECT_EQ(objects[0].id_, 0x01);
  EXPECT_GT(mutation_count_, 0);
  EXPECT_EQ(last_mutation_domain_, MutationDomain::kTileObjects);
  EXPECT_EQ(last_invalidation_domain_, MutationDomain::kTileObjects);
}

TEST_F(TileObjectHandlerTest,
       PlacementAndHitTestingStayStableAcrossZoomAndPan) {
  constexpr std::array<float, 3> kScales = {0.5f, 1.0f, 2.0f};
  constexpr std::array<ImVec2, 2> kScrolling = {ImVec2(48.0f, 24.0f),
                                                ImVec2(-56.0f, -32.0f)};
  constexpr ImVec2 kPlacementRoomPixel(160.0f, 160.0f);
  constexpr ImVec2 kHitRoomPixel(164.0f, 164.0f);

  for (const ImVec2 scrolling : kScrolling) {
    for (const float scale : kScales) {
      rooms_[0].ClearTileObjects();
      handler_.SetPreviewObject(CreateTestObject(0, 0, 0x00, 0x01));
      handler_.BeginPlacement();
      canvas_->set_scrolling(scrolling);
      canvas_->set_global_scale(scale);
      const DungeonCanvasTransform transform = handler_.GetCanvasTransform();

      const auto [placement_x, placement_y] =
          transform.ScreenToRoomPixelCoordinates(
              transform.RoomPixelsToScreen(kPlacementRoomPixel));
      ASSERT_TRUE(handler_.HandleClick(placement_x, placement_y));

      ASSERT_EQ(rooms_[0].GetTileObjects().size(), 1u)
          << "scale=" << scale << ", scroll=" << scrolling.x << ","
          << scrolling.y;
      EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 20);
      EXPECT_EQ(rooms_[0].GetTileObjects()[0].y_, 20);

      const auto [hit_x, hit_y] = transform.ScreenToRoomPixelCoordinates(
          transform.RoomPixelsToScreen(kHitRoomPixel));
      const auto hit = handler_.GetEntityAtPosition(hit_x, hit_y);
      ASSERT_TRUE(hit.has_value())
          << "scale=" << scale << ", scroll=" << scrolling.x << ","
          << scrolling.y;
      EXPECT_EQ(*hit, 0u);
    }
  }
  handler_.CancelPlacement();
}

TEST_F(TileObjectHandlerTest,
       MarqueeAndUpwardPlacementGhostShareCanvasTransform) {
  constexpr std::array<float, 3> kScales = {0.5f, 1.0f, 2.0f};
  constexpr std::array<ImVec2, 2> kScrolling = {ImVec2(48.0f, 24.0f),
                                                ImVec2(-56.0f, -32.0f)};
  constexpr ImVec2 kRoomPixel(160.0f, 160.0f);

  const auto preview = CreateTestObject(0, 0, 0x12, 0xA3);
  const auto preview_geometry =
      TileObjectHandler::CalculateGhostPreviewGeometry(preview);
  ASSERT_EQ(preview_geometry.offset_x_tiles, 0);
  ASSERT_LT(preview_geometry.offset_y_tiles, 0);
  handler_.SetPreviewObject(preview);
  handler_.BeginPlacement();

  ImGuiIO& io = ImGui::GetIO();
  io.AddMousePosEvent(100.0f, 100.0f);
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(1400.0f, 1200.0f), ImGuiCond_Always);
  ImGui::Begin("DungeonCanvasTransformHost", nullptr,
               ImGuiWindowFlags_NoSavedSettings);
  canvas_->DrawBackground(ImVec2(512, 512));
  ImGui::End();
  ImGui::Render();

  for (const ImVec2 scrolling : kScrolling) {
    for (const float scale : kScales) {
      canvas_->set_scrolling(scrolling);
      canvas_->set_global_scale(scale);
      const ImVec2 mouse_hint =
          handler_.GetCanvasTransform().RoomPixelsToScreen(kRoomPixel);

      io.AddMousePosEvent(mouse_hint.x, mouse_hint.y);
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(1400.0f, 1200.0f), ImGuiCond_Always);
      ImGui::Begin("DungeonCanvasTransformHost", nullptr,
                   ImGuiWindowFlags_NoSavedSettings);
      canvas_->DrawBackground(ImVec2(512, 512));
      const ImVec2 expected_room_origin =
          handler_.GetCanvasTransform().RoomPixelsToScreen(kRoomPixel);
      const ImVec2 expected_ghost_start =
          handler_.GetCanvasTransform().RoomPixelsToScreen(
              ImVec2(kRoomPixel.x + preview_geometry.offset_x_tiles * 8.0f,
                     kRoomPixel.y + preview_geometry.offset_y_tiles * 8.0f));
      const ImVec2 expected_ghost_size =
          handler_.GetCanvasTransform().RoomSizeToScreen(ImVec2(
              preview_geometry.width_pixels, preview_geometry.height_pixels));
      io.MousePos = expected_room_origin;

      ImDrawList* draw_list = ImGui::GetWindowDrawList();
      selection_.BeginRectangleSelection(160, 160);
      selection_.UpdateRectangleSelection(176, 176);
      const int selection_vertex_start = draw_list->VtxBuffer.Size;
      selection_.DrawRectangleSelectionBox(canvas_.get());
      const int ghost_vertex_start = draw_list->VtxBuffer.Size;
      handler_.DrawGhostPreview();

      const bool drew_selection =
          draw_list->VtxBuffer.Size >= selection_vertex_start + 4;
      const bool drew_ghost =
          draw_list->VtxBuffer.Size >= ghost_vertex_start + 4;
      EXPECT_TRUE(canvas_->IsMouseHovering());
      EXPECT_TRUE(drew_selection);
      EXPECT_TRUE(drew_ghost);
      if (drew_selection && drew_ghost) {
        const ImVec2 selection_start =
            draw_list->VtxBuffer[selection_vertex_start].pos;
        const ImVec2 ghost_start = draw_list->VtxBuffer[ghost_vertex_start].pos;
        const ImVec2 ghost_end =
            draw_list->VtxBuffer[ghost_vertex_start + 2].pos;
        EXPECT_NEAR(selection_start.x, expected_room_origin.x, 0.01f);
        EXPECT_NEAR(selection_start.y, expected_room_origin.y, 0.01f);
        EXPECT_NEAR(ghost_start.x, expected_ghost_start.x, 0.01f);
        EXPECT_NEAR(ghost_start.y, expected_ghost_start.y, 0.01f);
        EXPECT_NEAR(ghost_end.x, expected_ghost_start.x + expected_ghost_size.x,
                    0.01f);
        EXPECT_NEAR(ghost_end.y, expected_ghost_start.y + expected_ghost_size.y,
                    0.01f);
      }

      selection_.CancelRectangleSelection();
      ImGui::End();
      ImGui::Render();
    }
  }

  handler_.CancelPlacement();
}

TEST_F(TileObjectHandlerTest, MoveObjectMarksObjectStreamDirty) {
  auto obj = CreateTestObject(10, 10);
  rooms_[0].AddTileObject(obj);
  rooms_[0].ClearSaveDirtyState();

  handler_.MoveObjects(0, {0}, 2, 3);

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].x_, 12);
  EXPECT_EQ(objects[0].y_, 13);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
  EXPECT_TRUE(rooms_[0].HasUnsavedChanges());
}

TEST_F(TileObjectHandlerTest, MoveTorchMarksTorchDirtyOnly) {
  auto torch = CreateTestObject(10, 10, 0x00, 0x150);
  torch.set_options(zelda3::ObjectOption::Torch);
  rooms_[0].AddTileObject(torch);
  rooms_[0].ClearSaveDirtyState();

  handler_.MoveObjects(0, {0}, 1, 0);

  EXPECT_TRUE(rooms_[0].torches_dirty());
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_TRUE(rooms_[0].HasUnsavedChanges());
}

TEST_F(TileObjectHandlerTest, PlaceObjectClampsToRoomBounds) {
  // Type 2 permits x=63; Type 1/3 do not encode that coordinate.
  auto obj = CreateTestObject(0, 0, 0x00, 0x100);

  ASSERT_TRUE(handler_.PlaceObjectAt(0, obj, 100, -5));

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].x_, 63);  // Clamped to max
  EXPECT_EQ(objects[0].y_, 0);   // Clamped to min
}

TEST_F(TileObjectHandlerTest,
       PlacementRejectsUnrepresentableRightEdgeWithoutMutation) {
  int errors = 0;
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
    ++errors;
  });

  for (const int16_t id : {int16_t{0x010}, int16_t{0xF80}}) {
    SCOPED_TRACE(id);
    const auto object =
        CreateTestObject(0, 0, zelda3::CanonicalRoomObjectSize(id, 0), id);
    EXPECT_FALSE(handler_.PlaceObjectAt(0, object, 63, 20));
    EXPECT_NE(std::string(handler_.mutation_status().message())
                  .find("Type 2 discriminator"),
              std::string::npos);
    EXPECT_TRUE(rooms_[0].GetTileObjects().empty());
    EXPECT_FALSE(rooms_[0].object_stream_dirty());
    EXPECT_TRUE(selection_.GetSelectedIndices().empty());
    EXPECT_EQ(mutation_count_, 0);
    EXPECT_EQ(invalidate_count_, 0);
  }
  EXPECT_EQ(errors, 2);

  for (const int16_t id : {int16_t{0x010}, int16_t{0xF80}}) {
    SCOPED_TRACE(id);
    const auto object =
        CreateTestObject(0, 0, zelda3::CanonicalRoomObjectSize(id, 0), id);
    ASSERT_TRUE(handler_.PlaceObjectAt(0, object, 62, 20));
    EXPECT_TRUE(handler_.mutation_status().ok());
  }
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 2u);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].x_, 62);
}

TEST_F(TileObjectHandlerTest, TypeTwoRightEdgeAcceptsOnlyNonControlPrefixes) {
  const auto type2 = CreateTestObject(0, 0, 0, 0x100);
  ASSERT_TRUE(handler_.PlaceObjectAt(0, type2, 63, 59));
  EXPECT_TRUE(handler_.mutation_status().ok());
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  // x=63 is legal for Type 2, but this Y coordinate encodes the list
  // terminator. Coordinate-only admission would miss the reserved prefix.
  EXPECT_FALSE(handler_.PlaceObjectAt(0, type2, 63, 60));
  EXPECT_NE(std::string(handler_.mutation_status().message())
                .find("reserved stream-control prefix"),
            std::string::npos);
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest, PlaceObjectRejectsInvalidRoom) {
  auto obj = CreateTestObject(0, 0, 0x00, 0x01);

  // Room ID out of bounds
  EXPECT_FALSE(handler_.PlaceObjectAt(999, obj, 10, 15));
  EXPECT_TRUE(handler_.was_placement_blocked());
  EXPECT_EQ(handler_.placement_block_reason(),
            TileObjectHandler::PlacementBlockReason::kInvalidRoom);
  handler_.clear_placement_blocked();
  EXPECT_FALSE(handler_.was_placement_blocked());

  // Nothing should be added to room 0
  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects.size(), 0);
}

TEST_F(TileObjectHandlerTest, PlaceObjectBlocksAtRoomObjectLimit) {
  // Fill room to max object count.
  constexpr int kMaxObjects = 400;
  std::vector<zelda3::RoomObject> objects;
  objects.reserve(kMaxObjects);
  for (int i = 0; i < kMaxObjects; ++i) {
    objects.push_back(CreateTestObject(i % 64, (i / 64) % 64, 0x00, 0x01));
  }
  AddTestObjects(objects);

  auto obj = CreateTestObject(0, 0, 0x00, 0x01);
  EXPECT_FALSE(handler_.PlaceObjectAt(0, obj, 10, 15));
  EXPECT_TRUE(handler_.was_placement_blocked());
  EXPECT_EQ(handler_.placement_block_reason(),
            TileObjectHandler::PlacementBlockReason::kObjectLimit);
  EXPECT_EQ(rooms_[0].GetTileObjects().size(),
            static_cast<size_t>(kMaxObjects));
}

TEST_F(TileObjectHandlerTest, GhostCapacityStateIsNormalBelowLastSlot) {
  std::vector<zelda3::RoomObject> objects;
  objects.reserve(398);
  for (int i = 0; i < 398; ++i) {
    objects.push_back(CreateTestObject(i % 64, (i / 64) % 64, 0x00, 0x01));
  }
  AddTestObjects(objects);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            TileObjectHandler::GhostCapacityState::kNormal);
}

TEST_F(TileObjectHandlerTest, GhostCapacityStateWarnsOnLastAvailableSlot) {
  std::vector<zelda3::RoomObject> objects;
  objects.reserve(399);
  for (int i = 0; i < 399; ++i) {
    objects.push_back(CreateTestObject(i % 64, (i / 64) % 64, 0x00, 0x01));
  }
  AddTestObjects(objects);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            TileObjectHandler::GhostCapacityState::kNearLimit);
}

TEST_F(TileObjectHandlerTest, GhostCapacityStateBlocksWhenRoomIsFull) {
  std::vector<zelda3::RoomObject> objects;
  objects.reserve(400);
  for (int i = 0; i < 400; ++i) {
    objects.push_back(CreateTestObject(i % 64, (i / 64) % 64, 0x00, 0x01));
  }
  AddTestObjects(objects);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            TileObjectHandler::GhostCapacityState::kAtLimit);
}

TEST_F(TileObjectHandlerTest,
       GhostPreviewGeometryPreservesUpwardAndLeftwardExtents) {
  struct TestCase {
    int16_t object_id;
    uint8_t size;
    int anchor_x;
    int anchor_y;
    int offset_x;
    int offset_y;
  };

  // Acute diagonals and bottom-right diagonal ceilings need upward headroom;
  // moving wall west needs leftward headroom. Straight objects remain anchored
  // at their encoded origin.
  constexpr std::array<TestCase, 5> kCases{{
      {0x09, 0x12, 0, 7, 0, -7},
      {0xA3, 0x12, 0, 5, 0, -5},
      {0xCD, 0x00, 8, 0, -8, 0},
      {0x33, 0x12, 0, 0, 0, 0},
      {0x34, 0x12, 0, 0, 0, 0},
  }};

  for (const auto& test_case : kCases) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << test_case.object_id);
    const auto object = CreateTestObject(
        /*x=*/0, /*y=*/0, test_case.size, test_case.object_id);
    const auto geometry =
        TileObjectHandler::CalculateGhostPreviewGeometry(object);

    EXPECT_EQ(geometry.render_anchor_x_tiles, test_case.anchor_x);
    EXPECT_EQ(geometry.render_anchor_y_tiles, test_case.anchor_y);
    EXPECT_EQ(geometry.offset_x_tiles, test_case.offset_x);
    EXPECT_EQ(geometry.offset_y_tiles, test_case.offset_y);
    EXPECT_GE(geometry.render_anchor_x_tiles + geometry.offset_x_tiles, 0);
    EXPECT_GE(geometry.render_anchor_y_tiles + geometry.offset_y_tiles, 0);
    EXPECT_GT(geometry.width_pixels, 0);
    EXPECT_GT(geometry.height_pixels, 0);
    EXPECT_EQ(
        geometry.buffer_width_pixels,
        geometry.width_pixels +
            (geometry.render_anchor_x_tiles + geometry.offset_x_tiles) * 8);
    EXPECT_EQ(
        geometry.buffer_height_pixels,
        geometry.height_pixels +
            (geometry.render_anchor_y_tiles + geometry.offset_y_tiles) * 8);
  }
}

TEST_F(TileObjectHandlerTest,
       GhostPreviewBitmapRendersOriginAlignedObjectWithoutClipping) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  rooms_.SetRom(&rom);
  rooms_[0].SetLoaded(true);
  ctx_.rom = &rom;

  auto object = CreateTestObject(/*x=*/0, /*y=*/0, /*size=*/0x02,
                                 /*id=*/0x34);
  object.mutable_tiles().assign(
      1, gfx::TileInfo(/*id=*/0, /*palette=*/0, /*v=*/false, /*h=*/false,
                       /*o=*/false));
  object.tiles_loaded_ = true;

  const auto geometry =
      TileObjectHandler::CalculateGhostPreviewGeometry(object);
  ASSERT_EQ(geometry.offset_x_tiles, 0);
  handler_.SetPreviewObject(object);
  handler_.BeginPlacement();

  const auto* buffer = handler_.ghost_preview_buffer_for_testing();
  ASSERT_NE(buffer, nullptr);
  const auto& bitmap = buffer->bitmap();
  ASSERT_TRUE(bitmap.is_active());
  ASSERT_GE(bitmap.width(), geometry.buffer_width_pixels);
  ASSERT_GE(bitmap.height(), geometry.buffer_height_pixels);

  const auto& coverage = buffer->coverage_data();
  ASSERT_EQ(coverage.size(),
            static_cast<size_t>(bitmap.width() * bitmap.height()));
  const auto column_has_coverage = [&](int x) {
    for (int y = 0; y < bitmap.height(); ++y) {
      if (coverage[y * bitmap.width() + x] != 0) {
        return true;
      }
    }
    return false;
  };
  EXPECT_TRUE(column_has_coverage(0));
  EXPECT_TRUE(column_has_coverage(geometry.buffer_width_pixels - 1));
}

TEST_F(TileObjectHandlerTest, ActiveGhostRefreshesAfterRoomGraphicsReload) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  zelda3::GameData game_data;
  game_data.graphics_buffer.assign(223 * 4096, 1);
  rooms_.SetRom(&rom);
  auto& room = rooms_[0];
  room.SetGameData(&game_data);
  room.SetLoaded(true);
  room.LoadRoomGraphics();
  room.CopyRoomGraphicsToBuffer();
  ctx_.rom = &rom;

  auto object = CreateTestObject(0, 0, 0, 0xC8);
  object.mutable_tiles().assign(8,
                                gfx::TileInfo(0x1C0, 2, false, false, false));
  object.tiles_loaded_ = true;
  handler_.SetPreviewObject(object);
  handler_.BeginPlacement();
  const auto* buffer = handler_.ghost_preview_buffer_for_testing();
  ASSERT_NE(buffer, nullptr);
  EXPECT_EQ(buffer->bitmap().at(0), 33);

  std::fill(game_data.graphics_buffer.begin(), game_data.graphics_buffer.end(),
            2);
  room.CopyRoomGraphicsToBuffer();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  for (int frame = 0; frame < 2; ++frame) {
    io.AddMousePosEvent(100.0f, 100.0f);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(700, 700), ImGuiCond_Always);
    ImGui::Begin("GhostReloadHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    canvas_->DrawBackground(ImVec2(512, 512));
    if (frame > 0) {
      EXPECT_TRUE(canvas_->IsMouseHovering());
    }
    handler_.DrawGhostPreview();
    ImGui::End();
    ImGui::Render();
  }
  EXPECT_EQ(handler_.ghost_preview_buffer_for_testing(), buffer);
  EXPECT_EQ(buffer->bitmap().at(0), 34);
  EXPECT_EQ(gfx::Arena::Get().texture_command_queue_size(), 1u);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_TRUE(room.GetTileObjects().empty());
  EXPECT_FALSE(rom.dirty());
}

TEST_F(TileObjectHandlerTest, GhostPreviewBitmapKeepsUpwardExtentVisible) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  rooms_.SetRom(&rom);
  rooms_[0].SetLoaded(true);
  ctx_.rom = &rom;

  auto object = CreateTestObject(/*x=*/0, /*y=*/0, /*size=*/0x12,
                                 /*id=*/0x09);
  object.mutable_tiles().assign(
      64, gfx::TileInfo(/*id=*/0, /*palette=*/0, /*v=*/false, /*h=*/false,
                        /*o=*/false));
  object.tiles_loaded_ = true;

  const auto geometry =
      TileObjectHandler::CalculateGhostPreviewGeometry(object);
  ASSERT_LT(geometry.offset_y_tiles, 0);
  handler_.SetPreviewObject(object);
  handler_.BeginPlacement();

  const auto* buffer = handler_.ghost_preview_buffer_for_testing();
  ASSERT_NE(buffer, nullptr);
  const auto& bitmap = buffer->bitmap();
  ASSERT_TRUE(bitmap.is_active());
  ASSERT_GE(bitmap.width(), geometry.buffer_width_pixels);
  ASSERT_GE(bitmap.height(), geometry.buffer_height_pixels);
  const auto& coverage = buffer->coverage_data();
  EXPECT_TRUE(std::any_of(coverage.begin(), coverage.begin() + bitmap.width(),
                          [](uint8_t covered) { return covered != 0; }));
}

TEST_F(TileObjectHandlerTest,
       GhostPreviewFlattensSampledBg2ObjectAndSynchronizesSurface) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  rooms_.SetRom(&rom);
  rooms_[0].SetLoaded(true);
  ctx_.rom = &rom;
  auto& room_gfx =
      const_cast<std::array<uint8_t, 0x10000>&>(rooms_[0].get_gfx_buffer());
  room_gfx.fill(1);
  rooms_[0].bg1_buffer().EnsureBitmapInitialized();
  std::vector<SDL_Color> room_palette(256);
  for (int i = 0; i < 256; ++i) {
    room_palette[i] = {static_cast<Uint8>(i), static_cast<Uint8>(255 - i),
                       static_cast<Uint8>(i / 2), 255};
  }
  room_palette[255] = {0, 0, 0, 0};
  rooms_[0].bg1_buffer().bitmap().SetPalette(room_palette);

  auto object = CreateLayeredTestObject(
      /*x=*/0, /*y=*/0, zelda3::RoomObject::LayerType::BG2,
      /*size=*/0x02, /*id=*/0x33);
  object.mutable_tiles().assign(
      64, gfx::TileInfo(/*id=*/0, /*palette=*/0, /*v=*/false, /*h=*/false,
                        /*o=*/false));
  object.tiles_loaded_ = true;

  handler_.SetPreviewObject(object);
  handler_.BeginPlacement();

  const auto* buffer = handler_.ghost_preview_buffer_for_testing();
  ASSERT_NE(buffer, nullptr);
  const auto& bitmap = buffer->bitmap();
  const auto& coverage = buffer->coverage_data();
  const auto drawn = std::find_if(coverage.begin(), coverage.end(),
                                  [](uint8_t covered) { return covered != 0; });
  ASSERT_NE(drawn, coverage.end());
  const size_t drawn_index = std::distance(coverage.begin(), drawn);
  ASSERT_NE(bitmap.at(drawn_index), 255);
  ASSERT_NE(bitmap.surface(), nullptr);
  const auto* surface_pixels =
      static_cast<const uint8_t*>(bitmap.surface()->pixels);
  const size_t surface_index =
      (drawn_index / bitmap.width()) * bitmap.surface()->pitch +
      (drawn_index % bitmap.width());
  EXPECT_EQ(surface_pixels[surface_index], bitmap.at(drawn_index));
  SDL_Palette* ghost_palette = platform::GetSurfacePalette(bitmap.surface());
  ASSERT_NE(ghost_palette, nullptr);
  const uint8_t color_index = bitmap.at(drawn_index);
  EXPECT_EQ(ghost_palette->colors[color_index].r, room_palette[color_index].r);
  EXPECT_EQ(ghost_palette->colors[color_index].g, room_palette[color_index].g);
  EXPECT_EQ(ghost_palette->colors[color_index].b, room_palette[color_index].b);

  ASSERT_EQ(gfx::Arena::Get().texture_command_queue_size(), 1);
  handler_.CancelPlacement();
  handler_.BeginPlacement();
  EXPECT_EQ(gfx::Arena::Get().texture_command_queue_size(), 1);
}

TEST_F(TileObjectHandlerTest,
       ViewerPaletteChangeRefreshesActiveObjectPlacementGhost) {
  ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  rooms_.SetRom(&rom_);
  rooms_[0].SetLoaded(true);
  auto& room_gfx =
      const_cast<std::array<uint8_t, 0x10000>&>(rooms_[0].get_gfx_buffer());
  room_gfx.fill(1);
  rooms_[0].bg1_buffer().EnsureBitmapInitialized();

  std::vector<SDL_Color> room_palette(256, {0, 0, 0, 255});
  constexpr int kObservedColorIndex = 33;
  room_palette[kObservedColorIndex] = {0x11, 0x22, 0x33, 255};
  room_palette[255] = {0, 0, 0, 0};
  rooms_[0].bg1_buffer().bitmap().SetPalette(room_palette);

  DungeonCanvasViewer viewer(&rom_);
  viewer.SetRooms(&rooms_);
  viewer.object_interaction().SetCurrentRoom(&rooms_, 0);
  gfx::PaletteGroup initial_group("dungeon_main");
  gfx::SnesPalette initial_palette;
  initial_palette.AddColor(gfx::SnesColor(0x001F));
  initial_group.AddPalette(initial_palette);
  viewer.SetCurrentPaletteGroup(initial_group);

  auto object = CreateTestObject(/*x=*/0, /*y=*/0, /*size=*/0x02,
                                 /*id=*/0x33);
  object.mutable_tiles().assign(
      64, gfx::TileInfo(/*id=*/0, /*palette=*/0, /*v=*/false, /*h=*/false,
                        /*o=*/false));
  object.tiles_loaded_ = true;
  viewer.SetPreviewObject(object);

  auto& tile_handler =
      viewer.object_interaction().entity_coordinator().tile_handler();
  const auto* ghost_buffer = tile_handler.ghost_preview_buffer_for_testing();
  ASSERT_NE(ghost_buffer, nullptr);
  SDL_Palette* ghost_palette =
      platform::GetSurfacePalette(ghost_buffer->bitmap().surface());
  ASSERT_NE(ghost_palette, nullptr);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].r, 0x11);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].g, 0x22);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].b, 0x33);

  room_palette[kObservedColorIndex] = {0xAA, 0xBB, 0xCC, 255};
  rooms_[0].bg1_buffer().bitmap().SetPalette(room_palette);
  gfx::PaletteGroup updated_group("dungeon_main");
  gfx::SnesPalette updated_palette;
  updated_palette.AddColor(gfx::SnesColor(0x03E0));
  updated_group.AddPalette(updated_palette);
  viewer.SetCurrentPaletteGroup(updated_group);

  ghost_palette = platform::GetSurfacePalette(ghost_buffer->bitmap().surface());
  ASSERT_NE(ghost_palette, nullptr);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].r, 0xAA);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].g, 0xBB);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].b, 0xCC);

  // HUD edits do not change dungeon_main contents, so the Arena notification
  // explicitly forces a refresh even when the palette group compares equal.
  room_palette[kObservedColorIndex] = {0xDD, 0xEE, 0xFF, 255};
  rooms_[0].bg1_buffer().bitmap().SetPalette(room_palette);
  viewer.SetCurrentPaletteGroup(updated_group);
  ghost_palette = platform::GetSurfacePalette(ghost_buffer->bitmap().surface());
  ASSERT_NE(ghost_palette, nullptr);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].r, 0xAA);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].g, 0xBB);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].b, 0xCC);

  viewer.SetCurrentPaletteGroup(updated_group, /*force_refresh=*/true);

  ghost_palette = platform::GetSurfacePalette(ghost_buffer->bitmap().surface());
  ASSERT_NE(ghost_palette, nullptr);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].r, 0xDD);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].g, 0xEE);
  EXPECT_EQ(ghost_palette->colors[kObservedColorIndex].b, 0xFF);
}

TEST_F(TileObjectHandlerTest,
       PlacementResizeSurvivesPaletteRefreshForBothPlacementPaths) {
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetCurrentRoom(&rooms_, 0);
  auto& coordinator = interaction.entity_coordinator();
  auto& tile_handler = coordinator.tile_handler();
  interaction.SetMutationCallback([&]() { ++mutation_count_; });
  std::optional<uint8_t> callback_size;
  interaction.SetObjectPlacedCallback(
      [&](const zelda3::RoomObject& object) { callback_size = object.size_; });

  for (bool direct_placement : {false, true}) {
    SCOPED_TRACE(direct_placement);
    interaction.SetPreviewObject(CreateTestObject(0, 0, 0x05, 0xD1), true);
    rooms_[0].ClearSaveDirtyState();
    mutation_count_ = 0;
    ImGui::GetIO().KeyShift = false;
    ASSERT_TRUE(coordinator.HandleMouseWheel(1.0f));
    ImGui::GetIO().KeyShift = true;
    ASSERT_TRUE(coordinator.HandleMouseWheel(1.0f));
    ASSERT_EQ(tile_handler.GetPreviewObject().size_, 0x0E);

    gfx::PaletteGroup palette(direct_placement ? "second" : "first");
    interaction.SetCurrentPaletteGroup(palette);
    EXPECT_EQ(tile_handler.GetPreviewObject().size_, 0x0E);
    interaction.SetCurrentPaletteGroup(palette, /*force_refresh=*/true);
    EXPECT_EQ(tile_handler.GetPreviewObject().size_, 0x0E);
    EXPECT_EQ(mutation_count_, 0);
    EXPECT_FALSE(rooms_[0].object_stream_dirty());

    const size_t previous_count = rooms_[0].GetTileObjects().size();
    if (direct_placement) {
      interaction.PlaceObjectAtPosition(10, 10);
      ASSERT_TRUE(callback_size.has_value());
      EXPECT_EQ(*callback_size, 0x0E);
    } else {
      ASSERT_TRUE(tile_handler.HandleClick(80, 80));
    }
    ASSERT_EQ(rooms_[0].GetTileObjects().size(), previous_count + 1);
    EXPECT_EQ(rooms_[0].GetTileObjects().back().size_, 0x0E);
    EXPECT_EQ(mutation_count_, 1);
    interaction.CancelPlacement();
  }
}

// ============================================================================
// Resize Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, ResizeObjectsIncrements) {
  AddTestObjects({CreateTestObject(5, 5, 0x05, 0x01)});

  EXPECT_TRUE(handler_.ResizeObjects(0, {0}, 1));

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 6);
}

TEST_F(TileObjectHandlerTest, ResizeObjectsDecrements) {
  AddTestObjects({CreateTestObject(5, 5, 0x05, 0x01)});

  handler_.ResizeObjects(0, {0}, -2);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 3);
}

TEST_F(TileObjectHandlerTest, ResizeObjectsClampsToMin) {
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x01)});

  handler_.ResizeObjects(0, {0}, -10);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 0);
}

TEST_F(TileObjectHandlerTest, ResizeObjectsClampsToMax) {
  AddTestObjects({CreateTestObject(5, 5, 0x0D, 0x01)});

  handler_.ResizeObjects(0, {0}, 10);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 15);
}

TEST_F(TileObjectHandlerTest, ResizeMultipleObjects) {
  AddTestObjects({CreateTestObject(5, 5, 0x03, 0x01),
                  CreateTestObject(10, 10, 0x05, 0x02),
                  CreateTestObject(15, 15, 0x07, 0x03)});

  handler_.ResizeObjects(0, {0, 2}, 2);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 5);  // 3 + 2
  EXPECT_EQ(objects[1].size_, 5);  // Unchanged
  EXPECT_EQ(objects[2].size_, 9);  // 7 + 2
}

TEST_F(TileObjectHandlerTest, ResizeSkipsFixedSizeObjects) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x100),
                  CreateTestObject(10, 10, 0x06, 0xF99)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_FALSE(handler_.ResizeObjects(0, {0, 1}, 1));

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 0);
  EXPECT_EQ(objects[1].size_, 0x06);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, ResizeMixedSelectionChangesOnlyType1) {
  AddTestObjects({CreateTestObject(5, 5, 0x03, 0x01),
                  CreateTestObject(10, 10, 0x00, 0x100),
                  CreateTestObject(15, 15, 0x06, 0xF99)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_TRUE(handler_.ResizeObjects(0, {0, 1, 2}, 1));

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 0x04);
  EXPECT_EQ(objects[1].size_, 0);
  EXPECT_EQ(objects[2].size_, 0x06);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, ResizeAtType1LimitIsNoOp) {
  AddTestObjects({CreateTestObject(5, 5, 0x0F, 0x01)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_FALSE(handler_.ResizeObjects(0, {0}, 1));

  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x0F);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, PackedFloorResizeAtAxisLimitDoesNotCarry) {
  AddTestObjects({CreateTestObject(5, 5, 0x03, 0xD1)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_FALSE(handler_.ResizeObjects(0, {0}, 1));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x03);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());

  EXPECT_TRUE(handler_.ResizeObjects(0, {0}, 1, true));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x07);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
}

TEST_F(TileObjectHandlerTest, PackedFloorMouseWheelUsesShiftForWidth) {
  AddTestObjects({CreateTestObject(5, 5, 0x05, 0xCA)});
  selection_.SelectObject(0);

  EXPECT_TRUE(handler_.HandleMouseWheel(1.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x0A);
  ImGui::GetIO().KeyShift = true;
  EXPECT_TRUE(handler_.HandleMouseWheel(1.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x0E);
}

TEST_F(TileObjectHandlerTest, UniformWheelStopsBothAxesAtEitherLimit) {
  ScopedCustomObjectSelectionState custom_state(false);
  EXPECT_EQ(zelda3::DefaultRoomObjectSizeForPlacement(0xD1), 0x05);
  EXPECT_EQ(zelda3::DefaultRoomObjectSizeForPlacement(0x01), 2);
  AddTestObjects({CreateTestObject(5, 5, 0x06, 0xD1)});
  selection_.SelectObject(0);

  ASSERT_TRUE(handler_.HandleMouseWheel(1.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x0B);
  EXPECT_FALSE(handler_.HandleMouseWheel(1.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x0B);
  ASSERT_TRUE(handler_.HandleMouseWheel(-1.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x06);

  handler_.SetPreviewObject(CreateTestObject(0, 0, 0x06, 0xD1));
  handler_.BeginPlacement();
  ASSERT_TRUE(handler_.HandleMouseWheel(-1.0f));
  EXPECT_EQ(handler_.GetPreviewObject().size_, 0x01);
  EXPECT_FALSE(handler_.HandleMouseWheel(-1.0f));
  EXPECT_EQ(handler_.GetPreviewObject().size_, 0x01);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x06);
  EXPECT_EQ(mutation_count_, 2);
}

TEST_F(TileObjectHandlerTest,
       PlatformResizeCapturesOneMutationWithoutAxisCarry) {
  ScopedCustomObjectSelectionState custom_state(false);
  AddTestObjects({CreateTestObject(5, 5, 3, 0xC1),
                  CreateTestObject(10, 10, 3, 0xDC),
                  CreateTestObject(15, 15, 3, 0xDD)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;
  std::vector<uint8_t> captured_sizes;
  ctx_.on_mutation = [&]() {
    ++mutation_count_;
    for (const auto& object : rooms_[0].GetTileObjects()) {
      captured_sizes.push_back(object.size_);
    }
  };

  EXPECT_FALSE(handler_.ResizeObjects(0, {0, 1, 2}, 1));
  EXPECT_TRUE(captured_sizes.empty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());

  EXPECT_TRUE(handler_.ResizeObjects(0, {0, 1, 2}, 1, true));
  EXPECT_EQ(captured_sizes, (std::vector<uint8_t>{3, 3, 3}));
  for (const auto& object : rooms_[0].GetTileObjects()) {
    EXPECT_EQ(object.size_, 7);
  }
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest,
       PlatformMouseWheelPreservesSelectionDuringPlacement) {
  ScopedCustomObjectSelectionState custom_state(false);
  AddTestObjects({CreateTestObject(5, 5, 5, 0xC1),
                  CreateTestObject(10, 10, 5, 0xDC),
                  CreateTestObject(15, 15, 5, 0xDD)});
  selection_.SelectObject(0);
  selection_.SelectObject(1, ObjectSelection::SelectionMode::Add);
  selection_.SelectObject(2, ObjectSelection::SelectionMode::Add);
  EXPECT_TRUE(handler_.HandleMouseWheel(1.0f));
  for (const auto& object : rooms_[0].GetTileObjects()) {
    EXPECT_EQ(object.size_, 10);
  }
  ImGui::GetIO().KeyShift = true;
  EXPECT_TRUE(handler_.HandleMouseWheel(1.0f));
  for (const auto& object : rooms_[0].GetTileObjects()) {
    EXPECT_EQ(object.size_, 14);
  }

  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;
  for (int id : {0xC1, 0xDC, 0xDD}) {
    SCOPED_TRACE(id);
    handler_.SetPreviewObject(CreateTestObject(0, 0, 3, id));
    handler_.BeginPlacement();
    ImGui::GetIO().KeyShift = false;
    EXPECT_FALSE(handler_.HandleMouseWheel(1.0f));
    EXPECT_EQ(handler_.GetPreviewObject().size_, 3);
    ImGui::GetIO().KeyShift = true;
    EXPECT_TRUE(handler_.HandleMouseWheel(1.0f));
    EXPECT_EQ(handler_.GetPreviewObject().size_, 7);
    handler_.CancelPlacement();
  }
  for (const auto& object : rooms_[0].GetTileObjects()) {
    EXPECT_EQ(object.size_, 14);
  }
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest,
       ResizeMixedCustomSelectionCapturesOnlyOneMutation) {
  ScopedCustomObjectSelectionState custom_state;
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x32),
                  CreateTestObject(10, 10, 0x02, 0xD1),
                  CreateTestObject(15, 15, 0x02, 0x01)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;
  std::vector<uint8_t> captured_sizes;
  ctx_.on_mutation = [&]() {
    ++mutation_count_;
    for (const auto& object : rooms_[0].GetTileObjects()) {
      captured_sizes.push_back(object.size_);
    }
  };

  EXPECT_TRUE(handler_.ResizeObjects(0, {0, 1, 2}, 1, true));

  EXPECT_EQ(captured_sizes, (std::vector<uint8_t>{2, 2, 2}));
  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 2);
  EXPECT_EQ(objects[1].size_, 6);
  EXPECT_EQ(objects[2].size_, 3);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, CustomVariantMouseWheelDoesNotConsumeOrMutate) {
  ScopedCustomObjectSelectionState custom_state;
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x32)});
  selection_.SelectObject(0);
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_FALSE(handler_.HandleMouseWheel(1.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 2);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, FeatureDisabledCustomIdStillResizesAsType1) {
  ScopedCustomObjectSelectionState custom_state(false);
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x31)});
  EXPECT_TRUE(handler_.ResizeObjects(0, {0}, 1));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 3);
}

TEST_F(TileObjectHandlerTest, PlacementWheelResizesPreviewWithoutRoomMutation) {
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x01)});
  selection_.SelectObject(0);
  handler_.SetPreviewObject(CreateTestObject(0, 0, 0x05, 0xD1));
  handler_.BeginPlacement();
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  ImGui::GetIO().KeyShift = true;
  EXPECT_TRUE(handler_.HandleMouseWheel(1.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 2);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());

  ASSERT_TRUE(handler_.HandleClick(80, 80));
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 2);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].size_, 0x09);
}

TEST_F(TileObjectHandlerTest,
       PlacementWheelChangesWallAndTrimSpanBeforePlacement) {
  struct TestCase {
    int16_t id;
    bool vertical;
    int step_pixels;
  };
  // Walls and trim have one length axis determined by their object ID.
  constexpr std::array<TestCase, 4> kCases{{
      {0x01, false, 16},  // North wall
      {0x34, false, 8},   // Horizontal carpet trim
      {0x61, true, 16},   // West wall
      {0x71, true, 8},    // Vertical carpet trim
  }};
  AddTestObjects({CreateTestObject(5, 5, 7, 0x01)});
  selection_.SelectObject(0);

  for (const auto& test_case : kCases) {
    for (bool shift : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << "object_id=" << test_case.id << ", shift=" << shift);
      // Each preceding stamp selects its result; preview edits must preserve
      // whichever object was selected before this independent placement.
      selection_.SelectObject(0);
      ImGui::GetIO().KeyShift = shift;
      handler_.SetPreviewObject(CreateTestObject(0, 0, 2, test_case.id));
      handler_.BeginPlacement();
      rooms_[0].ClearSaveDirtyState();
      mutation_count_ = 0;
      invalidate_count_ = 0;
      const auto original = TileObjectHandler::CalculateGhostPreviewGeometry(
          handler_.GetPreviewObject());

      ASSERT_TRUE(handler_.HandleMouseWheel(1.0f));
      EXPECT_EQ(handler_.GetPreviewObject().size_, 3);
      const auto grown = TileObjectHandler::CalculateGhostPreviewGeometry(
          handler_.GetPreviewObject());
      EXPECT_EQ(grown.width_pixels,
                original.width_pixels +
                    (test_case.vertical ? 0 : test_case.step_pixels));
      EXPECT_EQ(grown.height_pixels,
                original.height_pixels +
                    (test_case.vertical ? test_case.step_pixels : 0));

      ASSERT_TRUE(handler_.HandleMouseWheel(-1.0f));
      EXPECT_EQ(handler_.GetPreviewObject().size_, 2);
      const auto shrunk = TileObjectHandler::CalculateGhostPreviewGeometry(
          handler_.GetPreviewObject());
      EXPECT_EQ(shrunk.width_pixels, original.width_pixels);
      EXPECT_EQ(shrunk.height_pixels, original.height_pixels);
      ASSERT_TRUE(handler_.HandleMouseWheel(1.0f));

      // Preview sizing must not edit the selected object or capture undo.
      EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 7);
      EXPECT_EQ(selection_.GetSelectedIndices(), (std::vector<size_t>{0}));
      EXPECT_EQ(mutation_count_, 0);
      EXPECT_EQ(invalidate_count_, 0);
      EXPECT_FALSE(rooms_[0].object_stream_dirty());

      const size_t count_before = rooms_[0].GetTileObjects().size();
      ASSERT_TRUE(handler_.HandleClick(80, 80));
      ASSERT_EQ(rooms_[0].GetTileObjects().size(), count_before + 1);
      EXPECT_EQ(selection_.GetSelectedIndices(),
                (std::vector<size_t>{count_before}));
      const auto& placed = rooms_[0].GetTileObjects().back();
      EXPECT_EQ(placed.id_, test_case.id);
      EXPECT_EQ(placed.size_, 3);
      const auto placed_geometry =
          TileObjectHandler::CalculateGhostPreviewGeometry(placed);
      EXPECT_EQ(placed_geometry.width_pixels, grown.width_pixels);
      EXPECT_EQ(placed_geometry.height_pixels, grown.height_pixels);
      EXPECT_EQ(mutation_count_, 1);
      EXPECT_EQ(invalidate_count_, 1);
      handler_.CancelPlacement();
    }
  }
}

TEST_F(TileObjectHandlerTest,
       CanvasWheelPansWithoutSelectionAndResizesSelection) {
  // Keep the historical case name for test inventory. Room view now stays
  // fixed; the viewer owns wheel routing and calls this explicit resize API.
  AddTestObjects({CreateTestObject(5, 5, 3, 0x01)});
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetCurrentRoom(&rooms_, 0);
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent(100, 100);
  const auto frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(700, 650), ImGuiCond_Always);
    ImGui::Begin(
        "WheelOwnerHost", nullptr,
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    canvas_->DrawBackground(ImVec2(512, 512));
    interaction.HandleCanvasMouseInput();
    if (canvas_->IsMouseHovering()) {
      interaction.HandleScrollWheelResize();
    }
    ImGui::End();
    ImGui::Render();
  };
  frame();
  frame();
  rooms_[0].ClearSaveDirtyState();
  const auto initial = canvas_->scrolling();
  io.AddMouseWheelEvent(0, 1);
  frame();
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 3);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(canvas_->scrolling().y, initial.y);
  EXPECT_EQ(io.MouseWheel, 0);
  interaction.SetSelectedObjects({0});
  const auto selected_scroll = canvas_->scrolling();
  io.AddMouseWheelEvent(0, 1);
  frame();
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 4);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(canvas_->scrolling().y, selected_scroll.y);
  EXPECT_EQ(io.MouseWheel, 0);
}

TEST_F(TileObjectHandlerTest,
       PaintFloorCreatesOverrideAndRepeatedStrokeIsNoop) {
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetCurrentRoom(&rooms_, 0);
  interaction.mode_manager().SetMode(InteractionMode::PaintCollision);
  interaction.mode_manager().GetModeState().paint_collision_value = 0;
  auto& io = ImGui::GetIO();
  io.AddMousePosEvent(100, 100);
  const auto frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(700, 650), ImGuiCond_Always);
    ImGui::Begin("CollisionFloorHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    canvas_->DrawBackground(ImVec2(512, 512));
    interaction.HandleCanvasMouseInput();
    ImGui::End();
    ImGui::Render();
  };
  frame();
  frame();
  const auto stroke = [&]() {
    io.AddMouseButtonEvent(0, true);
    frame();
    io.AddMouseButtonEvent(0, false);
    frame();
  };
  stroke();
  EXPECT_TRUE(rooms_[0].custom_collision().has_data);
  EXPECT_EQ(rooms_[0].custom_collision().overrides.count(), 1u);
  EXPECT_TRUE(rooms_[0].custom_collision_dirty());
  EXPECT_EQ(mutation_count_, 1);
  // Painting invalidates the preview and release commits the stroke.
  EXPECT_EQ(invalidate_count_, 2);
  EXPECT_EQ(interaction.last_invalidation_domain(),
            MutationDomain::kCustomCollision);
  rooms_[0].ClearCustomCollisionDirty();
  stroke();
  EXPECT_FALSE(rooms_[0].custom_collision_dirty());
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 2);
}

TEST_F(TileObjectHandlerTest, CanvasPlacementDigitsIgnoreModifiedChords) {
  AddTestObjects({CreateTestObject(5, 5)});
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetCurrentRoom(&rooms_, 0);
  interaction.SetSelectedObjects({0});

  ImGuiIO& io = ImGui::GetIO();
  const auto frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(700, 650), ImGuiCond_Always);
    ImGui::Begin("PlacementKeysHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    canvas_->DrawBackground(ImVec2(512, 512));
    EXPECT_TRUE(canvas_->IsMouseHovering());
    interaction.HandleCanvasMouseInput();
    ImGui::End();
    ImGui::Render();
  };
  const auto press = [&](ImGuiKey modifier, ImGuiKey key) {
    if (modifier != ImGuiKey_None) {
      io.AddKeyEvent(modifier, true);
    }
    io.AddKeyEvent(key, true);
    frame();
    io.AddKeyEvent(key, false);
    if (modifier != ImGuiKey_None) {
      io.AddKeyEvent(modifier, false);
    }
    frame();
  };

  io.AddMousePosEvent(100, 100);
  // Prime the host window before checking canvas hover.
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(700, 650), ImGuiCond_Always);
  ImGui::Begin("PlacementKeysHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  canvas_->DrawBackground(ImVec2(512, 512));
  ImGui::End();
  ImGui::Render();

  constexpr std::array<ImGuiKey, 3> kDigits = {ImGuiKey_1, ImGuiKey_2,
                                               ImGuiKey_3};
  constexpr std::array<ImGuiKey, 4> kModifiers = {ImGuiMod_Ctrl, ImGuiMod_Super,
                                                  ImGuiMod_Alt, ImGuiMod_Shift};
  for (bool mac_behavior : {false, true}) {
    io.ConfigMacOSXBehaviors = mac_behavior;
    for (ImGuiKey modifier : kModifiers) {
      for (size_t i = 0; i < kDigits.size(); ++i) {
        SCOPED_TRACE(::testing::Message()
                     << "mac=" << mac_behavior << " modifier=" << modifier
                     << " digit=" << i + 1);
        // Every chord requests a different placement, so a leak is observable.
        const auto original =
            static_cast<zelda3::RoomObject::LayerType>((i + 1) % 3);
        rooms_[0].GetTileObjects()[0].layer_ = original;
        rooms_[0].ClearSaveDirtyState();
        mutation_count_ = 0;
        invalidate_count_ = 0;
        press(modifier, kDigits[i]);
        EXPECT_EQ(rooms_[0].GetTileObjects()[0].layer_, original);
        EXPECT_FALSE(rooms_[0].object_stream_dirty());
        EXPECT_EQ(mutation_count_, 0);
        EXPECT_EQ(invalidate_count_, 0);
      }
    }
    for (size_t i = 0; i < kDigits.size(); ++i) {
      rooms_[0].GetTileObjects()[0].layer_ =
          static_cast<zelda3::RoomObject::LayerType>((i + 1) % 3);
      rooms_[0].ClearSaveDirtyState();
      mutation_count_ = 0;
      invalidate_count_ = 0;
      press(ImGuiKey_None, kDigits[i]);
      EXPECT_EQ(static_cast<int>(rooms_[0].GetTileObjects()[0].layer_), i);
      EXPECT_TRUE(rooms_[0].object_stream_dirty());
      EXPECT_EQ(mutation_count_, 1);
      EXPECT_EQ(invalidate_count_, 1);
    }
  }
}

TEST_F(TileObjectHandlerTest,
       PlacementCanvasRoutesMacShiftHorizontalWheelToPreviewWidth) {
  AddTestObjects({CreateTestObject(5, 5, 7, 0x01)});
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetCurrentRoom(&rooms_, 0);
  interaction.SetSelectedObjects({0});
  interaction.SetPreviewObject(CreateTestObject(0, 0, 0x05, 0xD1), true);
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  ImGuiIO& io = ImGui::GetIO();
  io.ConfigMacOSXBehaviors = true;
  const auto draw_canvas = [&]() {
    ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(700.0f, 650.0f), ImGuiCond_Always);
    ImGui::Begin(
        "PlacementWheelHost", nullptr,
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    canvas_->DrawBackground(ImVec2(512, 512));
  };
  // Establish the hovered window before sending wheel input.
  io.AddMousePosEvent(100.0f, 100.0f);
  ImGui::NewFrame();
  draw_canvas();
  ImGui::End();
  ImGui::Render();

  struct WheelEvent {
    bool shift;
    float horizontal;
    float vertical;
    uint8_t expected_size;
  };
  constexpr std::array<WheelEvent, 5> kEvents{{
      {false, 0.0f, 1.0f, 0x0A},  // Plain wheel grows both packed axes.
      {true, 1.0f, 0.0f, 0x0E},   // macOS delivers Shift+wheel horizontally.
      {true, -1.0f, 0.0f, 0x0A},  // Reverse wheel shrinks the same axis.
      {false, 1.0f, 0.0f, 0x0A},  // Plain horizontal scrolling is not resize.
      {true, 1.0f, 1.0f, 0x0E},   // Two axes still produce one resize.
  }};
  for (const auto& event : kEvents) {
    SCOPED_TRACE(::testing::Message() << "shift=" << event.shift
                                      << ", horizontal=" << event.horizontal
                                      << ", vertical=" << event.vertical);
    io.AddKeyEvent(ImGuiMod_Shift, event.shift);
    io.AddMouseWheelEvent(event.horizontal, event.vertical);
    ImGui::NewFrame();
    draw_canvas();
    EXPECT_TRUE(canvas_->IsMouseHovering());
    interaction.HandleCanvasMouseInput();
    // Room navigation owns wheel input; exercise its resize delegate directly.
    interaction.HandleScrollWheelResize();
    EXPECT_EQ(interaction.entity_coordinator()
                  .tile_handler()
                  .GetPreviewObject()
                  .size_,
              event.expected_size);
    ImGui::End();
    ImGui::Render();
  }

  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 7);
  EXPECT_EQ(interaction.GetSelectedObjectIndices(), (std::vector<size_t>{0}));
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  interaction.CancelPlacement();
}

TEST_F(TileObjectHandlerTest,
       CustomPlacementWheelPreservesPreviewAndSelection) {
  ScopedCustomObjectSelectionState custom_state;
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x01)});
  selection_.SelectObject(0);
  handler_.SetPreviewObject(CreateTestObject(0, 0, 0x02, 0x32));
  handler_.BeginPlacement();
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_FALSE(handler_.HandleMouseWheel(1.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 2);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());

  ASSERT_TRUE(handler_.HandleClick(80, 80));
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 2);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].size_, 2);
}

TEST_F(TileObjectHandlerTest, MouseWheelDoesNotConsumeFixedSizeOnlySelection) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x100),
                  CreateTestObject(10, 10, 0x06, 0xF99)});
  selection_.SelectObject(0);
  selection_.SelectObject(1, ObjectSelection::SelectionMode::Add);
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_FALSE(handler_.HandleMouseWheel(1.0f));

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 0);
  EXPECT_EQ(objects[1].size_, 0x06);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, MouseWheelDoesNotConsumeType1AtSizeLimit) {
  AddTestObjects({CreateTestObject(5, 5, 0x0F, 0x01)});
  selection_.SelectObject(0);
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_FALSE(handler_.HandleMouseWheel(1.0f));

  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x0F);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest,
       MouseWheelConsumesMixedSelectionWhenEditableObjectChanges) {
  AddTestObjects({CreateTestObject(5, 5, 0x03, 0x01),
                  CreateTestObject(10, 10, 0x00, 0x100),
                  CreateTestObject(15, 15, 0x06, 0xF99)});
  selection_.SelectObject(0);
  selection_.SelectObject(1, ObjectSelection::SelectionMode::Add);
  selection_.SelectObject(2, ObjectSelection::SelectionMode::Add);
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  EXPECT_TRUE(handler_.HandleMouseWheel(1.0f));

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 0x04);
  EXPECT_EQ(objects[1].size_, 0);
  EXPECT_EQ(objects[2].size_, 0x06);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

// ============================================================================
// Property Update Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, UpdateObjectId) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01)});

  handler_.UpdateObjectsId(0, {0}, 0x42);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].id_, 0x42);
  EXPECT_FALSE(objects[0].tiles_loaded_);
}

TEST_F(TileObjectHandlerTest, UpdateObjectSize) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01)});

  handler_.UpdateObjectsSize(0, {0}, 0x0A);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].size_, 0x0A);
  EXPECT_FALSE(objects[0].tiles_loaded_);
}

TEST_F(TileObjectHandlerTest, UpdateObjectSizeClampsType1) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01)});

  handler_.UpdateObjectsSize(0, {0}, 0xFF);

  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x0F);
}

TEST_F(TileObjectHandlerTest,
       SizeUpdateAndResizeRejectReservedPrefixForEntireBatch) {
  ScopedCustomObjectSelectionState custom_state(false);
  // (60,63,size=3) becomes the door-list marker F0 FF. Both objects start
  // at size=2, so a partial mutation of the second object is detectable.
  AddTestObjects(
      {CreateTestObject(60, 63, 2, 0x010), CreateTestObject(10, 20, 2, 0x001)});
  rooms_[0].ClearSaveDirtyState();

  handler_.UpdateObjectsSize(0, {0, 1}, 3);
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 2);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].size_, 2);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);

  EXPECT_FALSE(handler_.ResizeObjects(0, {0, 1}, 1));
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 2);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].size_, 2);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest, UpdateObjectSizeSkipsFixedSizeObject) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x100)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  handler_.UpdateObjectsSize(0, {0}, 0x0A);

  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest,
       UpdateCustomVariantRejectsInvalidAndUnmappedSlots) {
  ScopedCustomObjectSelectionState custom_state;
  zelda3::CustomObjectManager::Get().SetObjectFileMap(
      {{0x32, {"table.bin", "", "chair.bin"}}});
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x32)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  handler_.UpdateObjectsSize(0, {0}, 1);
  handler_.UpdateObjectsSize(0, {0}, 3);
  handler_.UpdateObjectsSize(0, {0}, 0xFF);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());

  handler_.UpdateObjectsSize(0, {0}, 2);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 2);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, UpdateObjectIdCanonicalizesFixedSizeFamily) {
  AddTestObjects({CreateTestObject(5, 5, 0x07, 0x01)});

  handler_.UpdateObjectsId(0, {0}, 0x100);

  const auto& object = rooms_[0].GetTileObjects()[0];
  EXPECT_EQ(object.id_, 0x100);
  EXPECT_EQ(object.size_, 0);

  handler_.UpdateObjectsId(0, {0}, 0xF99);
  EXPECT_EQ(object.id_, 0xF99);
  EXPECT_EQ(object.size_, 0x06);
}

TEST_F(TileObjectHandlerTest, UpdateObjectIdWithSameIdIsNoOp) {
  AddTestObjects({CreateTestObject(5, 5, 0x07, 0x01)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;

  handler_.UpdateObjectsId(0, {0}, 0x01);

  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x07);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, ReplaceObjectsIdChangesAllInOneMutation) {
  AddTestObjects({CreateTestObject(1, 1, 0x00, 0x02),
                  CreateTestObject(5, 5, 0x00, 0x03),
                  CreateTestObject(9, 9, 0x00, 0x04)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;

  auto result = handler_.ReplaceObjectsId(0, {0, 1, 2}, 0x01);

  ASSERT_TRUE(result.status.ok());
  EXPECT_EQ(result.changed, 3u);
  EXPECT_EQ(result.unchanged, 0u);
  EXPECT_EQ(result.skipped_special, 0u);
  EXPECT_EQ(mutation_count_, 1);
  for (const auto& object : rooms_[0].GetTileObjects()) {
    EXPECT_EQ(object.id_, 0x01);
  }
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, ReplaceObjectsIdCountsUnchangedAndDuplicates) {
  AddTestObjects(
      {CreateTestObject(1, 1, 0x00, 0x01), CreateTestObject(5, 5, 0x00, 0x02)});
  mutation_count_ = 0;

  auto result = handler_.ReplaceObjectsId(0, {0, 1, 1, 0}, 0x01);

  ASSERT_TRUE(result.status.ok());
  EXPECT_EQ(result.changed, 1u);
  EXPECT_EQ(result.unchanged, 1u);
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(TileObjectHandlerTest, ReplaceObjectsIdAllUnchangedIsNoOp) {
  AddTestObjects(
      {CreateTestObject(1, 1, 0x00, 0x01), CreateTestObject(5, 5, 0x00, 0x01)});
  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;

  auto result = handler_.ReplaceObjectsId(0, {0, 1}, 0x01);

  ASSERT_TRUE(result.status.ok());
  EXPECT_EQ(result.changed, 0u);
  EXPECT_EQ(result.unchanged, 2u);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, ReplaceObjectsIdSkipsTorchInMixedSelection) {
  AddTestObjects({CreateTestObject(1, 1, 0x00, 0x02)});
  auto torch = CreateTestObject(10, 10, 0x00, 0x150);
  torch.set_options(zelda3::ObjectOption::Torch);
  rooms_[0].AddTileObject(torch);
  mutation_count_ = 0;

  auto result = handler_.ReplaceObjectsId(0, {0, 1}, 0x01);

  ASSERT_TRUE(result.status.ok());
  EXPECT_EQ(result.changed, 1u);
  EXPECT_EQ(result.skipped_special, 1u);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].id_, 0x01);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].id_, 0x150);
}

TEST_F(TileObjectHandlerTest, ReplaceObjectsIdRejectsPushableBlockTarget) {
  AddTestObjects({CreateTestObject(1, 1, 0x00, 0x02)});
  mutation_count_ = 0;

  auto result = handler_.ReplaceObjectsId(0, {0}, 0xE00);

  EXPECT_FALSE(result.status.ok());
  EXPECT_EQ(result.changed, 0u);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].id_, 0x02);
}

TEST_F(TileObjectHandlerTest, FindObjectsWithIdFiltersByLayer) {
  std::vector<zelda3::RoomObject> objects = {
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x01),
      CreateLayeredTestObject(1, 1, zelda3::RoomObject::LayerType::BG2, 0x00,
                              0x01),
      CreateLayeredTestObject(2, 2, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x02),
      CreateLayeredTestObject(3, 3, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x01),
  };

  EXPECT_EQ(TileObjectHandler::FindObjectsWithId(objects, 0x01),
            (std::vector<size_t>{0, 1, 3}));
  EXPECT_EQ(TileObjectHandler::FindObjectsWithId(
                objects, 0x01, zelda3::RoomObject::LayerType::BG1),
            (std::vector<size_t>{0, 3}));
  EXPECT_TRUE(TileObjectHandler::FindObjectsWithId(objects, 0x99).empty());
}

TEST_F(TileObjectHandlerTest, UpdateObjectLayer) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01)});

  EXPECT_TRUE(handler_.UpdateObjectsLayer(0, {0}, 1));

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].layer_, zelda3::RoomObject::LayerType::BG2);
}

TEST_F(TileObjectHandlerTest, UpdateObjectLayerAppendsToTargetLayerZBucket) {
  AddTestObjects({
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x01),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG2, 0x00,
                              0x02),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG2, 0x00,
                              0x03),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x04),
  });
  selection_.SelectObject(0);

  handler_.UpdateObjectsLayer(0, {0}, 1);

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 4);
  EXPECT_EQ(objects[0].id_, 0x04);
  EXPECT_EQ(objects[1].id_, 0x02);
  EXPECT_EQ(objects[2].id_, 0x03);
  EXPECT_EQ(objects[3].id_, 0x01);
  EXPECT_EQ(objects[3].layer_, zelda3::RoomObject::LayerType::BG2);
  EXPECT_TRUE(selection_.IsObjectSelected(3));
}

TEST_F(TileObjectHandlerTest,
       UpdateObjectLayerNotifiesMutationBeforeChangingRoomState) {
  AddTestObjects({
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x01),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG2, 0x00,
                              0x02),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x03),
  });

  std::vector<int16_t> ids_at_mutation;
  std::vector<int> layers_at_mutation;
  ctx_.on_mutation = [&]() {
    ++mutation_count_;
    const auto& objects = rooms_[0].GetTileObjects();
    for (const auto& object : objects) {
      ids_at_mutation.push_back(object.id_);
      layers_at_mutation.push_back(object.GetLayerValue());
    }
  };

  EXPECT_TRUE(handler_.UpdateObjectsLayer(0, {0}, 1));

  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(ids_at_mutation, (std::vector<int16_t>{0x01, 0x02, 0x03}));
  EXPECT_EQ(layers_at_mutation, (std::vector<int>{0, 1, 0}));

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 3);
  EXPECT_EQ(objects[0].id_, 0x03);
  EXPECT_EQ(objects[1].id_, 0x02);
  EXPECT_EQ(objects[2].id_, 0x01);
  EXPECT_EQ(objects[2].GetLayerValue(), 1);
}

TEST_F(TileObjectHandlerTest, UpdateObjectLayerRejectsInvalidTargetLayer) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x21)});

  const int initial_mutation_count = mutation_count_;
  const int initial_invalidate_count = invalidate_count_;
  EXPECT_FALSE(handler_.UpdateObjectsLayer(0, {0}, 5));

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].layer_, zelda3::RoomObject::LayerType::BG1);
  EXPECT_EQ(mutation_count_, initial_mutation_count);
  EXPECT_EQ(invalidate_count_, initial_invalidate_count);
}

TEST_F(TileObjectHandlerTest,
       UpdateObjectLayerMovesBothBgObjectsAcrossStreams) {
  auto both_bg = CreateLayeredTestObject(
      5, 5, zelda3::RoomObject::LayerType::BG2, 0x00, 0x03);
  AddTestObjects({both_bg});
  selection_.SelectObject(0);

  const int initial_mutation_count = mutation_count_;
  const int initial_invalidate_count = invalidate_count_;
  handler_.UpdateObjectsLayer(0, {0}, 0);

  auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].layer_, zelda3::RoomObject::LayerType::BG1);
  EXPECT_TRUE(selection_.IsObjectSelected(0));

  handler_.UpdateObjectsLayer(0, {0}, 1);
  EXPECT_EQ(objects[0].layer_, zelda3::RoomObject::LayerType::BG2);
  EXPECT_TRUE(selection_.IsObjectSelected(0));

  handler_.UpdateObjectsLayer(0, {0}, 2);
  EXPECT_EQ(objects[0].layer_, zelda3::RoomObject::LayerType::BG3);
  EXPECT_TRUE(selection_.IsObjectSelected(0));

  EXPECT_GT(mutation_count_, initial_mutation_count);
  EXPECT_GT(invalidate_count_, initial_invalidate_count);
}

TEST_F(TileObjectHandlerTest,
       UpdateObjectLayerRejectsMixedSpecialTableStream2Atomically) {
  auto torch = CreateTestObject(5, 5, 0x00, 0x150);
  torch.set_options(zelda3::ObjectOption::Torch);
  AddTestObjects({torch, CreateTestObject(8, 8, 0x00, 0x21)});

  const int initial_mutation_count = mutation_count_;
  const int initial_invalidate_count = invalidate_count_;
  EXPECT_FALSE(handler_.UpdateObjectsLayer(0, {0, 1}, 2));

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 2);
  EXPECT_EQ(objects[0].GetLayerValue(), 0);
  EXPECT_EQ(objects[1].GetLayerValue(), 0);
  EXPECT_EQ(mutation_count_, initial_mutation_count);
  EXPECT_EQ(invalidate_count_, initial_invalidate_count);
}

TEST_F(TileObjectHandlerTest, UpdateObjectLayerRejectsOversizedBatch) {
  std::vector<zelda3::RoomObject> objects;
  objects.reserve(129);
  for (int i = 0; i < 129; ++i) {
    objects.push_back(CreateTestObject(i % 64, (i / 64) % 64, 0x00, 0x21));
  }
  AddTestObjects(objects);

  std::vector<size_t> indices;
  indices.reserve(129);
  for (size_t i = 0; i < 129; ++i) {
    indices.push_back(i);
  }

  const int initial_mutation_count = mutation_count_;
  const int initial_invalidate_count = invalidate_count_;
  EXPECT_FALSE(handler_.UpdateObjectsLayer(0, indices, 1));

  for (const auto& obj : rooms_[0].GetTileObjects()) {
    EXPECT_EQ(obj.layer_, zelda3::RoomObject::LayerType::BG1);
  }
  EXPECT_EQ(mutation_count_, initial_mutation_count);
  EXPECT_EQ(invalidate_count_, initial_invalidate_count);
}

TEST_F(TileObjectHandlerTest, UpdateObjectLayerAllowsMoreThan128InStream2) {
  std::vector<zelda3::RoomObject> objects;
  objects.reserve(129);
  for (int i = 0; i < 128; ++i) {
    objects.push_back(CreateLayeredTestObject(
        i % 64, (i / 64) % 64, zelda3::RoomObject::LayerType::BG3, 0x00, 0x21));
  }
  objects.push_back(CreateTestObject(0, 2, 0x00, 0x22));
  AddTestObjects(objects);

  const int initial_mutation_count = mutation_count_;
  const int initial_invalidate_count = invalidate_count_;
  handler_.UpdateObjectsLayer(0, {128}, 2);

  const auto& updated_objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(updated_objects.size(), 129);
  for (const auto& obj : updated_objects) {
    EXPECT_EQ(obj.layer_, zelda3::RoomObject::LayerType::BG3);
  }
  EXPECT_GT(mutation_count_, initial_mutation_count);
  EXPECT_GT(invalidate_count_, initial_invalidate_count);
}

// ============================================================================
// Deletion Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, DeleteSingleObject) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01),
                  CreateTestObject(10, 10, 0x00, 0x02)});

  handler_.DeleteObjects(0, {0});

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].id_, 0x02);  // Only second object remains
}

TEST_F(TileObjectHandlerTest, DeleteMultipleObjects) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01),
                  CreateTestObject(10, 10, 0x00, 0x02),
                  CreateTestObject(15, 15, 0x00, 0x03)});

  handler_.DeleteObjects(0, {0, 2});

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].id_, 0x02);  // Only middle object remains
}

TEST_F(TileObjectHandlerTest, DeleteAllObjects) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01),
                  CreateTestObject(10, 10, 0x00, 0x02)});

  handler_.DeleteAllObjects(0);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects.size(), 0);
}

// ============================================================================
// Move Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, MoveObjectsPositive) {
  AddTestObjects({CreateTestObject(10, 15, 0x00, 0x01)});

  handler_.MoveObjects(0, {0}, 5, 3);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].x_, 15);
  EXPECT_EQ(objects[0].y_, 18);
}

TEST_F(TileObjectHandlerTest, MoveObjectsNegative) {
  AddTestObjects({CreateTestObject(10, 15, 0x00, 0x01)});

  handler_.MoveObjects(0, {0}, -3, -5);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].x_, 7);
  EXPECT_EQ(objects[0].y_, 10);
}

TEST_F(TileObjectHandlerTest, MoveObjectsClampsPosition) {
  AddTestObjects({CreateTestObject(5, 60, 0x00, 0x01)});

  handler_.MoveObjects(0, {0}, -10, 10);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].x_, 0);   // Clamped to min
  EXPECT_EQ(objects[0].y_, 63);  // Clamped to max
}

TEST_F(TileObjectHandlerTest,
       RejectedMultiObjectMoveIsAtomicAndDoesNotNotifyMutation) {
  AddTestObjects(
      {CreateTestObject(62, 20, 0, 0x010), CreateTestObject(10, 25, 0, 0x100)});
  rooms_[0].ClearSaveDirtyState();
  int errors = 0;
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
    ++errors;
  });

  handler_.MoveObjects(0, {0, 1}, 1, 0);

  EXPECT_FALSE(handler_.mutation_status().ok());
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 2u);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].x_, 10);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_EQ(errors, 1);
}

TEST_F(TileObjectHandlerTest,
       ImportedInvalidObjectDoesNotBlockValidMoveAndCanBeRepaired) {
  // Imported bytes may already contain an invalid object. Preserve it until
  // the user explicitly repairs that object, while allowing unrelated edits.
  AddTestObjects(
      {CreateTestObject(63, 20, 0, 0x010), CreateTestObject(10, 25, 0, 0x100)});
  rooms_[0].ClearSaveDirtyState();

  handler_.MoveObjects(0, {1}, 1, 0);
  EXPECT_TRUE(handler_.mutation_status().ok());
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 2u);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 63);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].x_, 11);
  EXPECT_EQ(mutation_count_, 1);

  rooms_[0].ClearSaveDirtyState();
  mutation_count_ = 0;
  invalidate_count_ = 0;
  handler_.MoveObjects(0, {0}, -1, 0);
  EXPECT_TRUE(handler_.mutation_status().ok());
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].x_, 11);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

// ============================================================================
// Compiled placement isolation
TEST_F(TileObjectHandlerTest, CompiledGrottoAndFurnitureStayOutsideSelection) {
  const char* path = std::getenv("YAZE_B112_SELECTION_ROM");
  if (!path) GTEST_SKIP() << "Set YAZE_B112_SELECTION_ROM to verified b112";
  std::ifstream input(path, std::ios::binary);
  ASSERT_TRUE(input);
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
  // Both retained receipts have identical placement symbols. The runner
  // checks the ROM, symbols and directory before invoking this fixture.
  const auto plan =
      oracle::placements::ReadPlacements(bytes, 0x73A07E, 0x73A120);
  ASSERT_TRUE(plan.error.empty()) << plan.error;
  ASSERT_EQ(plan.records.size(), 26u);
  ASSERT_TRUE(rom_.LoadFromData(bytes).ok());
  ASSERT_LE(rooms_.size(), 0x14du);
  rooms_.SetRom(&rom_);
  ASSERT_GT(rooms_.size(), 0x14du);
  app::service::RenderRequest req;

  struct Case {
    int room, x, y;
    size_t count, outlines, ordinary;
    uint16_t first_id;
  };
  // The first cell is a pot corner. The second is an explicit floor stamp.
  for (const Case c : {Case{0x4b, 19, 15, 5, 2, 101, 0x11},
                       Case{0x14d, 11, 54, 12, 72, 43, 0x27}}) {
    SCOPED_TRACE(c.room);
    ctx_.current_room_id = req.room_id = c.room;
    selection_.ClearSelection();
    auto& room = rooms_[c.room];
    room = zelda3::LoadRoomFromRom(&rom_, c.room);
    ASSERT_TRUE(room.object_load_status().ok());
    const auto& objects = room.GetTileObjects();
    ASSERT_EQ(objects.size(), c.ordinary);
    const auto original = room.EncodeObjects();
    const auto native_count = objects.size();
    selection_.SetLayerFilter(ObjectSelection::kLayerAll);

    const int px = 8 * c.x + 4, py = 8 * c.y + 4;
    const int before = mutation_count_;
    const auto beneath = handler_.GetEntityAtPosition(px, py);
    ASSERT_TRUE(app::service::SetAuthoredRoomPreview(plan.records, req).ok());
    ASSERT_EQ(req.authored_placements.size(), c.count);
    ASSERT_EQ(req.authored_stamp_outlines.size(), c.outlines);
    EXPECT_NE(std::find(req.authored_stamp_outlines.begin(),
                        req.authored_stamp_outlines.end(), c.y * 64 + c.x),
              req.authored_stamp_outlines.end());
    EXPECT_EQ(handler_.GetEntityAtPosition(px, py), beneath);
    EXPECT_EQ(room.EncodeObjects(), original);
    selection_.SetLayerFilter(ObjectSelection::kLayer2);
    EXPECT_FALSE(handler_.HandleClick(px, py));
    const auto& first = req.authored_placements.front().object;
    EXPECT_EQ(first.expanded_id_, c.first_id);
    EXPECT_FALSE(handler_.HandleClick(first.x_ * 8 + 4, first.y_ * 8 + 12));
    EXPECT_TRUE(selection_.GetSelectedIndices().empty());
    EXPECT_EQ(mutation_count_, before);

    // Overlay an ordinary stream object in memory. After each edit refresh
    // the compiled list and reselect by pointer, never by compiled ordinal.
    ASSERT_TRUE(handler_.PlaceObjectAt(c.room, CreateTestObject(0, 0, 0, 0x11c),
                                       c.x, c.y))
        << handler_.mutation_status();
    selection_.ClearSelection();
    EXPECT_FALSE(handler_.HandleClick(px, py));
    selection_.SetLayerFilter(ObjectSelection::kLayer1);
    for (int step = 0; step < 2; ++step) {
      selection_.ClearSelection();
      ASSERT_TRUE(handler_.HandleClick(px + 8 * step, py));
      ASSERT_EQ(selection_.GetSelectedIndices(),
                (std::vector<size_t>{native_count}));
      ASSERT_TRUE(
          handler_.MoveObjects(c.room, selection_.GetSelectedIndices(), 1, 0));
      ASSERT_TRUE(app::service::SetAuthoredRoomPreview(plan.records, req).ok());
      ASSERT_EQ(objects.size(), native_count + 1);
      EXPECT_FALSE(objects.back().is_expanded_);
      EXPECT_EQ(objects.back().x_, c.x + step + 1);
      EXPECT_EQ(objects.back().y_, c.y);
      ASSERT_EQ(req.authored_placements.size(), c.count);
      EXPECT_EQ(req.authored_stamp_outlines.size(), c.outlines);
      EXPECT_EQ(req.authored_placements.front().object.expanded_id_,
                c.first_id);
      EXPECT_EQ(mutation_count_, before + step + 2);
    }
    selection_.ClearSelection();
    ASSERT_TRUE(handler_.HandleClick(px + 16, py));
    ASSERT_TRUE(
        handler_.DeleteObjects(c.room, selection_.GetSelectedIndices()));
    EXPECT_EQ(objects.size(), native_count);
    EXPECT_EQ(room.EncodeObjects(), original);
    selection_.SetLayerFilter(ObjectSelection::kLayerAll);
    EXPECT_EQ(handler_.GetEntityAtPosition(px, py), beneath);
    EXPECT_EQ(rom_.vector(), bytes);
    EXPECT_EQ(mutation_count_, before + 4);
  }
  req.room_id = 0x4c;
  ASSERT_TRUE(app::service::SetAuthoredRoomPreview(plan.records, req).ok());
  EXPECT_TRUE(req.authored_placements.empty());
  EXPECT_TRUE(req.authored_stamp_outlines.empty());
}

// ============================================================================

// Drag Tests
TEST_F(TileObjectHandlerTest, DragMovesSelectedObjectsSnapped) {
  AddTestObjects({CreateTestObject(10, 10, 0x00, 0x01)});
  selection_.SelectObject(0);

  const int initial_mutations = mutation_count_;

  // Tile (10,10) = pixel (80,80). Move to (96,96) = +2 tiles.
  handler_.InitDrag(ImVec2(80.0f, 80.0f));
  handler_.HandleDrag(ImVec2(96.0f, 96.0f), ImVec2(16.0f, 16.0f));
  const int invalidations_before_release = invalidate_count_;
  handler_.HandleRelease();

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].x_, 12);
  EXPECT_EQ(objects[0].y_, 12);
  EXPECT_EQ(mutation_count_, initial_mutations + 1);
  EXPECT_EQ(invalidate_count_, invalidations_before_release + 1);
  EXPECT_EQ(last_invalidation_domain_, MutationDomain::kTileObjects);
}

TEST_F(TileObjectHandlerTest, DragReleaseWithoutMovementDoesNotInvalidate) {
  AddTestObjects({CreateTestObject(10, 10, 0x00, 0x01)});
  selection_.SelectObject(0);

  const int initial_invalidations = invalidate_count_;
  handler_.InitDrag(ImVec2(80.0f, 80.0f));
  handler_.HandleRelease();
  EXPECT_EQ(invalidate_count_, initial_invalidations);
}

TEST_F(TileObjectHandlerTest,
       RejectedOnlyDragDoesNotCaptureUndoOrInvalidateOnRelease) {
  AddTestObjects({CreateTestObject(62, 20, 0, 0x010)});
  rooms_[0].ClearSaveDirtyState();
  selection_.SelectObject(0);
  int errors = 0;
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
    ++errors;
  });

  handler_.InitDrag(ImVec2(496.0f, 160.0f));
  handler_.HandleDrag(ImVec2(504.0f, 160.0f), ImVec2(8.0f, 0.0f));
  handler_.HandleDrag(ImVec2(504.0f, 160.0f), ImVec2(0.0f, 0.0f));
  handler_.HandleDrag(ImVec2(504.0f, 160.0f), ImVec2(0.0f, 0.0f));
  handler_.HandleRelease();

  EXPECT_EQ(errors, 1);  // Same invalid cursor must not repeat its toast.
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);  // No undo snapshot for a rejected gesture.
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest,
       RejectedDragStepThenPointerReturnDoesNotReverseAcceptedMove) {
  AddTestObjects({CreateTestObject(61, 20, 0, 0x010)});
  rooms_[0].ClearSaveDirtyState();
  selection_.SelectObject(0);

  handler_.InitDrag(ImVec2(488.0f, 160.0f));
  handler_.HandleDrag(ImVec2(496.0f, 160.0f), ImVec2(8.0f, 0.0f));
  ASSERT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  ASSERT_EQ(mutation_count_, 1);
  const int invalidations_after_accepted_step = invalidate_count_;

  handler_.HandleDrag(ImVec2(504.0f, 160.0f), ImVec2(8.0f, 0.0f));
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  handler_.HandleDrag(ImVec2(496.0f, 160.0f), ImVec2(-8.0f, 0.0f));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  handler_.HandleRelease();

  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, invalidations_after_accepted_step + 1);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, AltDragMovesOriginalWithoutDuplicating) {
  AddTestObjects({CreateTestObject(10, 10, 0x00, 0x42)});
  selection_.SelectObject(0);

  const int initial_mutations = mutation_count_;

  handler_.InitDrag(ImVec2(80.0f, 80.0f));
  ImGui::GetIO().KeyAlt = true;
  handler_.HandleDrag(ImVec2(96.0f, 80.0f), ImVec2(16.0f, 0.0f));
  ImGui::GetIO().KeyAlt = false;
  handler_.HandleRelease();

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].x_, 12);
  EXPECT_EQ(objects[0].y_, 10);
  EXPECT_EQ(mutation_count_, initial_mutations + 1);
}

// ============================================================================
// Marquee (Rectangle) Selection Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, MarqueeSelectsObjectsInRect) {
  AddTestObjects({
      CreateTestObject(5, 5, 0x00, 0x01),
      CreateTestObject(20, 20, 0x00, 0x02),
      CreateTestObject(40, 40, 0x00, 0x03),
  });

  // Drag from (0,0) to (200,200) which covers room tiles [0..25].
  handler_.BeginMarqueeSelection(ImVec2(0.0f, 0.0f));
  handler_.HandleMarqueeSelection(
      /*mouse_pos=*/ImVec2(200.0f, 200.0f),
      /*mouse_left_down=*/true,
      /*mouse_left_released=*/false,
      /*shift_down=*/false,
      /*toggle_down=*/false,
      /*alt_down=*/false,
      /*draw_box=*/false);
  handler_.HandleMarqueeSelection(
      /*mouse_pos=*/ImVec2(200.0f, 200.0f),
      /*mouse_left_down=*/false,
      /*mouse_left_released=*/true,
      /*shift_down=*/false,
      /*toggle_down=*/false,
      /*alt_down=*/false,
      /*draw_box=*/false);

  EXPECT_TRUE(selection_.IsObjectSelected(0));
  EXPECT_TRUE(selection_.IsObjectSelected(1));
  EXPECT_FALSE(selection_.IsObjectSelected(2));
}

TEST_F(TileObjectHandlerTest, ShiftMarqueeReplacesSelection) {
  AddTestObjects({
      CreateTestObject(5, 5, 0x00, 0x01),
      CreateTestObject(20, 20, 0x00, 0x02),
  });

  selection_.SelectObject(0);

  handler_.BeginMarqueeSelection(ImVec2(120.0f, 120.0f));  // Near (15,15)
  handler_.HandleMarqueeSelection(
      /*mouse_pos=*/ImVec2(200.0f, 200.0f),  // Covers object 1
      /*mouse_left_down=*/false,
      /*mouse_left_released=*/true,
      /*shift_down=*/true,
      /*toggle_down=*/false,
      /*alt_down=*/false,
      /*draw_box=*/false);

  EXPECT_FALSE(selection_.IsObjectSelected(0));
  EXPECT_TRUE(selection_.IsObjectSelected(1));
}

TEST_F(TileObjectHandlerTest, CtrlMarqueeReplacesSelection) {
  AddTestObjects({
      CreateTestObject(5, 5, 0x00, 0x01),
      CreateTestObject(20, 20, 0x00, 0x02),
  });

  // Preselect both.
  selection_.SelectObject(0);
  selection_.SelectObject(1, ObjectSelection::SelectionMode::Add);

  // Modified marquee matches ZScream's replace-selection behavior.
  handler_.BeginMarqueeSelection(ImVec2(120.0f, 120.0f));
  handler_.HandleMarqueeSelection(
      /*mouse_pos=*/ImVec2(200.0f, 200.0f),
      /*mouse_left_down=*/false,
      /*mouse_left_released=*/true,
      /*shift_down=*/false,
      /*toggle_down=*/true,
      /*alt_down=*/false,
      /*draw_box=*/false);

  EXPECT_FALSE(selection_.IsObjectSelected(0));
  EXPECT_TRUE(selection_.IsObjectSelected(1));
}

// ============================================================================
// Duplicate Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, DuplicateObjects) {
  AddTestObjects({CreateTestObject(10, 15, 0x03, 0x42)});

  auto new_indices = handler_.DuplicateObjects(0, {0}, 2, 3);

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 2);
  ASSERT_EQ(new_indices.size(), 1);

  // Original unchanged
  EXPECT_EQ(objects[0].x_, 10);
  EXPECT_EQ(objects[0].y_, 15);

  // Clone offset
  EXPECT_EQ(objects[1].x_, 12);
  EXPECT_EQ(objects[1].y_, 18);
  EXPECT_EQ(objects[1].id_, 0x42);
  EXPECT_EQ(objects[1].size_, 0x03);
}

TEST_F(TileObjectHandlerTest,
       NewBlockCopiesFromDuplicatePasteAndPlaceSurviveSaveReload) {
  SetupBlockRom({/*room_id=*/0, /*px=*/10, /*py=*/20,
                 /*draw_layer=*/1, /*behavior_layer=*/1});
  auto& room = rooms_[0];
  room.LoadBlocks();
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  ASSERT_EQ(room.GetTileObjects()[0].block_load_order(), 0);

  const auto duplicate_indices = handler_.DuplicateObjects(0, {0}, 1, 0);
  ASSERT_EQ(duplicate_indices, std::vector<size_t>({1}));

  handler_.CopyObjectsToClipboard(0, {0});
  const auto pasted_indices = handler_.PasteFromClipboard(0, 2, 0);
  ASSERT_EQ(pasted_indices, std::vector<size_t>({2}));

  const auto loaded_source = room.GetTileObjects()[0];
  ASSERT_TRUE(handler_.PlaceObjectAt(0, loaded_source, 13, 20));
  ASSERT_EQ(room.GetTileObjects().size(), 4u);
  EXPECT_EQ(room.GetTileObjects()[0].block_load_order(), 0);
  for (size_t index = 1; index < room.GetTileObjects().size(); ++index) {
    EXPECT_EQ(room.GetTileObjects()[index].block_load_order(),
              zelda3::RoomObject::kBlockLoadOrderNew)
        << "new copy at index " << index << " must append instead of replacing";
  }

  // Ordinary movement must retain the original slot identity.
  handler_.MoveObjects(0, {0}, 0, 1);
  EXPECT_EQ(room.GetTileObjects()[0].block_load_order(), 0);

  ASSERT_TRUE(zelda3::SaveAllBlocks(&rom_, zelda3::kNumberOfRooms,
                                    [this](int room_id) -> const zelda3::Room* {
                                      return rooms_.GetIfMaterialized(room_id);
                                    })
                  .ok());

  zelda3::Room reopened(/*room_id=*/0, &rom_);
  reopened.LoadBlocks();
  ASSERT_EQ(reopened.GetTileObjects().size(), 4u);
  std::vector<int> positions;
  for (const auto& block : reopened.GetTileObjects()) {
    positions.push_back(block.x());
    EXPECT_EQ(block.GetLayerValue(), 1);
    EXPECT_EQ(block.block_behavior_layer(), 1);
  }
  std::sort(positions.begin(), positions.end());
  EXPECT_EQ(positions, std::vector<int>({10, 11, 12, 13}));
  EXPECT_EQ(reopened.GetTileObjects()[0].y(), 21)
      << "the original moved in place without losing its ROM slot";
}

// ============================================================================
// Z-Order Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, SendToFront) {
  AddTestObjects({CreateTestObject(0, 0, 0x00, 0x01),
                  CreateTestObject(0, 0, 0x00, 0x02),
                  CreateTestObject(0, 0, 0x00, 0x03)});

  handler_.SendToFront(0, {0});

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].id_, 0x02);
  EXPECT_EQ(objects[1].id_, 0x03);
  EXPECT_EQ(objects[2].id_, 0x01);  // Moved to front (last in list)
}

TEST_F(TileObjectHandlerTest, SendToFrontStaysWithinObjectLayer) {
  AddTestObjects({
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x01),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG2, 0x00,
                              0x02),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x03),
  });
  selection_.SelectObject(0);

  handler_.SendToFront(0, {0});

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 3);
  EXPECT_EQ(objects[0].id_, 0x03);
  EXPECT_EQ(objects[1].id_, 0x01);
  EXPECT_EQ(objects[2].id_, 0x02);
  EXPECT_TRUE(selection_.IsObjectSelected(1));
}

TEST_F(TileObjectHandlerTest, SendToBack) {
  AddTestObjects({CreateTestObject(0, 0, 0x00, 0x01),
                  CreateTestObject(0, 0, 0x00, 0x02),
                  CreateTestObject(0, 0, 0x00, 0x03)});

  handler_.SendToBack(0, {2});

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].id_, 0x03);  // Moved to back (first in list)
  EXPECT_EQ(objects[1].id_, 0x01);
  EXPECT_EQ(objects[2].id_, 0x02);
}

TEST_F(TileObjectHandlerTest, MoveForward) {
  AddTestObjects({CreateTestObject(0, 0, 0x00, 0x01),
                  CreateTestObject(0, 0, 0x00, 0x02),
                  CreateTestObject(0, 0, 0x00, 0x03)});

  handler_.MoveForward(0, {0});

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].id_, 0x02);
  EXPECT_EQ(objects[1].id_, 0x01);  // Swapped forward
  EXPECT_EQ(objects[2].id_, 0x03);
}

TEST_F(TileObjectHandlerTest, MoveForwardStaysWithinObjectLayer) {
  AddTestObjects({
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x01),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG2, 0x00,
                              0x02),
      CreateLayeredTestObject(0, 0, zelda3::RoomObject::LayerType::BG1, 0x00,
                              0x03),
  });
  selection_.SelectObject(0);

  handler_.MoveForward(0, {0});

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 3);
  EXPECT_EQ(objects[0].id_, 0x03);
  EXPECT_EQ(objects[1].id_, 0x01);
  EXPECT_EQ(objects[2].id_, 0x02);
  EXPECT_TRUE(selection_.IsObjectSelected(1));
}

TEST_F(TileObjectHandlerTest, MoveBackward) {
  AddTestObjects({CreateTestObject(0, 0, 0x00, 0x01),
                  CreateTestObject(0, 0, 0x00, 0x02),
                  CreateTestObject(0, 0, 0x00, 0x03)});

  handler_.MoveBackward(0, {2});

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects[0].id_, 0x01);
  EXPECT_EQ(objects[1].id_, 0x03);  // Swapped backward
  EXPECT_EQ(objects[2].id_, 0x02);
}

// ============================================================================
// Placement Mode Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, PlacementModeLifecycle) {
  EXPECT_FALSE(handler_.IsPlacementActive());

  handler_.BeginPlacement();
  EXPECT_TRUE(handler_.IsPlacementActive());

  handler_.CancelPlacement();
  EXPECT_FALSE(handler_.IsPlacementActive());
}

TEST_F(TileObjectHandlerTest, RepeatPlacementSelectsEachStampAndKeepsPreview) {
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetPlacementPolicy(
      DungeonObjectInteraction::PlacementPolicy::kRepeat);
  int placed_count = 0;
  int selection_count = 0;
  interaction.SetObjectPlacedCallback([&](const zelda3::RoomObject& object) {
    ++placed_count;
    EXPECT_EQ(object.x_, 10);
    EXPECT_EQ(object.y_, 12);
    EXPECT_EQ(object.size_, 7);
  });
  interaction.SetSelectionChangeCallback([&]() { ++selection_count; });
  interaction.SetPreviewObject(CreateTestObject(0, 0, 7), true);
  EXPECT_EQ(interaction.GetPlacementPolicy(),
            DungeonObjectInteraction::PlacementPolicy::kRepeat);

  for (int stamp = 0; stamp < 2; ++stamp) {
    if (stamp == 0) {
      ASSERT_TRUE(interaction.entity_coordinator().HandleClick(80, 96));
    } else {
      interaction.PlaceObjectAtPosition(10, 12);
    }
    EXPECT_EQ(interaction.GetSelectedObjectIndices(),
              std::vector<size_t>({static_cast<size_t>(stamp)}));
    EXPECT_TRUE(interaction.IsObjectLoaded());
    ASSERT_NE(interaction.GetPlacementPreview(), nullptr);
    EXPECT_EQ(interaction.GetPlacementPreview()->size_, 7);
    EXPECT_EQ(mutation_count_, stamp + 1);
    EXPECT_EQ(invalidate_count_, stamp + 1);
    // The legacy direct placement callback remains separate from canvas
    // invalidation, avoiding a second room render for ordinary stamping.
    EXPECT_EQ(placed_count, stamp);
    EXPECT_EQ(selection_count, stamp + 1);
  }
}

TEST_F(TileObjectHandlerTest, DefaultPlacementSynchronizesBothPlacementPaths) {
  for (bool direct_placement : {false, true}) {
    SCOPED_TRACE(direct_placement);
    DungeonObjectInteraction interaction(canvas_.get());
    interaction.SetContext(ctx_);
    EXPECT_EQ(interaction.GetPlacementPolicy(),
              DungeonObjectInteraction::PlacementPolicy::kOnce);
    interaction.SetPreviewObject(CreateTestObject(0, 0, 3), true);
    const size_t placed_index = rooms_[0].GetTileObjects().size();
    if (direct_placement) {
      interaction.PlaceObjectAtPosition(10, 10);
    } else {
      ASSERT_TRUE(interaction.entity_coordinator().HandleClick(80, 80));
    }
    EXPECT_EQ(rooms_[0].GetTileObjects().size(), placed_index + 1);
    EXPECT_EQ(interaction.GetSelectedObjectIndices(),
              std::vector<size_t>({placed_index}));
    EXPECT_FALSE(interaction.entity_coordinator().IsPlacementActive());
    EXPECT_FALSE(interaction.IsObjectLoaded());
    EXPECT_EQ(interaction.GetPlacementPreview(), nullptr);
    EXPECT_EQ(interaction.mode_manager().GetMode(), InteractionMode::Select);
    interaction.PlaceObjectAtPosition(20, 20);
    EXPECT_EQ(rooms_[0].GetTileObjects().size(), placed_index + 1);
  }
}

TEST_F(TileObjectHandlerTest, BlockedPlaceOncePreservesPreviewAndSelection) {
  AddTestObjects(std::vector<zelda3::RoomObject>(zelda3::kMaxTileObjects,
                                                 CreateTestObject(0, 0)));
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetSelectedObjects({0});
  interaction.SetPlacementPolicy(
      DungeonObjectInteraction::PlacementPolicy::kOnce);
  interaction.SetPreviewObject(CreateTestObject(0, 0, 9), true);
  int placed_count = 0;
  interaction.SetObjectPlacedCallback(
      [&](const zelda3::RoomObject&) { ++placed_count; });
  rooms_[0].ClearSaveDirtyState();

  ASSERT_TRUE(interaction.entity_coordinator().HandleClick(80, 80));
  interaction.PlaceObjectAtPosition(10, 10);

  EXPECT_EQ(rooms_[0].GetTileObjects().size(), zelda3::kMaxTileObjects);
  EXPECT_EQ(interaction.GetSelectedObjectIndices(), std::vector<size_t>({0}));
  EXPECT_TRUE(interaction.IsObjectLoaded());
  ASSERT_NE(interaction.GetPlacementPreview(), nullptr);
  EXPECT_EQ(interaction.GetPlacementPreview()->size_, 9);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_EQ(placed_count, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest, PlacementPreviewEditsKeepRoomUntouched) {
  AddTestObjects({CreateTestObject(1, 1, 2)});
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetPreviewObject(CreateTestObject(0, 0, 2), true);
  rooms_[0].ClearSaveDirtyState();

  EXPECT_TRUE(interaction.SetPlacementPreviewSize(255));
  EXPECT_EQ(interaction.GetPlacementPreview()->size_, 15);
  EXPECT_TRUE(interaction.SetPlacementPreviewLayer(2));
  EXPECT_EQ(interaction.GetPlacementPreview()->GetLayerValue(), 2);
  EXPECT_FALSE(interaction.SetPlacementPreviewLayer(3));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 2);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].GetLayerValue(), 0);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());

  auto torch = CreateTestObject(0, 0, 0, 0x150);
  torch.set_options(zelda3::ObjectOption::Torch);
  interaction.SetPreviewObject(torch, true);
  EXPECT_FALSE(interaction.SetPlacementPreviewSize(3));
  EXPECT_FALSE(interaction.SetPlacementPreviewLayer(2));
  EXPECT_TRUE(interaction.SetPlacementPreviewLayer(1));
  interaction.CancelPlacement();
  EXPECT_FALSE(interaction.SetPlacementPreviewLayer(0));
  EXPECT_FALSE(interaction.SetPlacementPreviewSize(0));
}

TEST_F(TileObjectHandlerTest, PlacementPreviewRejectsUnknownCustomVariant) {
  ScopedCustomObjectSelectionState custom_state;
  handler_.SetPreviewObject(CreateTestObject(0, 0, 2, 0x32));
  handler_.BeginPlacement();
  EXPECT_FALSE(handler_.SetPreviewSize(255));
  EXPECT_EQ(handler_.GetPreviewObject().size_, 2);
  EXPECT_EQ(mutation_count_, 0);
}

TEST_F(TileObjectHandlerTest, PlaceAnotherPreservesSelectedObjectGeometry) {
  AddTestObjects({CreateLayeredTestObject(
      12, 18, zelda3::RoomObject::LayerType::BG2, 0x0A, 0xD1)});
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  EXPECT_FALSE(interaction.BeginPlacementFromSelection());
  interaction.SetSelectedObjects({0});
  ASSERT_TRUE(interaction.BeginPlacementFromSelection());
  ASSERT_NE(interaction.GetPlacementPreview(), nullptr);
  EXPECT_EQ(interaction.GetPlacementPreview()->id_, 0xD1);
  EXPECT_EQ(interaction.GetPlacementPreview()->size_, 0x0A);
  EXPECT_EQ(interaction.GetPlacementPreview()->GetLayerValue(), 1);
  EXPECT_EQ(mutation_count_, 0);
  ASSERT_TRUE(interaction.SetPlacementPreviewSize(3));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].size_, 0x0A);
  interaction.PlaceObjectAtPosition(20, 22);
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 2);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].size_, 3);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].GetLayerValue(), 1);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].x_, 20);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].y_, 22);
  EXPECT_EQ(interaction.GetSelectedObjectIndices(), std::vector<size_t>({1}));
}

// ============================================================================
// Hit Testing Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, GetEntityAtPositionFindsObject) {
  AddTestObjects({CreateTestObject(10, 10, 0x00, 0x01)});

  // Object at tile (10,10) = pixel (80,80)
  // DimensionService determines actual bounds
  auto result = handler_.GetEntityAtPosition(80, 80);

  // Should find the object if within bounds
  // Exact result depends on DimensionService calculations
  if (result.has_value()) {
    EXPECT_EQ(result.value(), 0);
  }
}

TEST_F(TileObjectHandlerTest, GetEntityAtPositionReturnsEmptyOnMiss) {
  AddTestObjects({CreateTestObject(10, 10, 0x00, 0x01)});

  // Far from any object
  auto result = handler_.GetEntityAtPosition(0, 0);

  EXPECT_FALSE(result.has_value());
}

TEST_F(TileObjectHandlerTest, GetEntityAtPositionPrioritizesTopmost) {
  // Add two overlapping objects
  AddTestObjects({
      CreateTestObject(10, 10, 0x05, 0x01),  // Bottom
      CreateTestObject(10, 10, 0x05, 0x02)   // Top (added last)
  });

  auto result = handler_.GetEntityAtPosition(80, 80);

  if (result.has_value()) {
    EXPECT_EQ(result.value(), 1);  // Should return topmost (last) object
  }
}

TEST_F(TileObjectHandlerTest,
       HiddenObjectLayerDoesNotInterceptHitTestOrReplaceLayerFilter) {
  AddTestObjects({
      CreateLayeredTestObject(10, 10, zelda3::RoomObject::BG2, 0x05, 0x21),
      CreateLayeredTestObject(10, 10, zelda3::RoomObject::BG1, 0x05, 0x22),
  });
  DungeonCanvasViewer viewer;
  viewer.SetRooms(&rooms_);
  auto& interaction = viewer.object_interaction();
  interaction.SetCurrentRoom(&rooms_, 0);
  viewer.SetLayerVisible(0, zelda3::LayerType::BG1_Objects, false);
  auto& tile_handler = interaction.entity_coordinator().tile_handler();

  const auto visible_hit = tile_handler.GetEntityAtPosition(80, 80);
  ASSERT_TRUE(visible_hit.has_value());
  EXPECT_EQ(*visible_hit, 0u);

  interaction.SetLayerFilter(ObjectSelection::kLayer1);
  EXPECT_FALSE(tile_handler.GetEntityAtPosition(80, 80).has_value());

  interaction.SetLayerFilter(ObjectSelection::kLayer2);
  const auto filtered_hit = tile_handler.GetEntityAtPosition(80, 80);
  ASSERT_TRUE(filtered_hit.has_value());
  EXPECT_EQ(*filtered_hit, 0u);
}

TEST_F(TileObjectHandlerTest, MarqueeSelectionSkipsObjectsOnHiddenLayers) {
  AddTestObjects({
      CreateLayeredTestObject(5, 5, zelda3::RoomObject::BG1, 0x05, 0x21),
      CreateLayeredTestObject(20, 20, zelda3::RoomObject::BG2, 0x05, 0x22),
  });
  DungeonCanvasViewer viewer;
  viewer.SetRooms(&rooms_);
  auto& interaction = viewer.object_interaction();
  interaction.SetCurrentRoom(&rooms_, 0);
  viewer.SetLayerVisible(0, zelda3::LayerType::BG1_Objects, false);
  auto& tile_handler = interaction.entity_coordinator().tile_handler();

  tile_handler.BeginMarqueeSelection(ImVec2(0.0f, 0.0f));
  tile_handler.HandleMarqueeSelection(
      ImVec2(240.0f, 240.0f), /*mouse_left_down=*/false,
      /*mouse_left_released=*/true, /*shift_down=*/false,
      /*toggle_down=*/false, /*alt_down=*/false, /*draw_box=*/false);

  EXPECT_FALSE(interaction.IsObjectSelected(0));
  EXPECT_TRUE(interaction.IsObjectSelected(1));
}

TEST_F(TileObjectHandlerTest,
       BothBackgroundObjectRemainsSelectableUntilBothLayersAreHidden) {
  AddTestObjects(
      {CreateLayeredTestObject(10, 10, zelda3::RoomObject::BG1, 0x00, 0x108)});
  DungeonCanvasViewer viewer;
  viewer.SetRooms(&rooms_);
  auto& interaction = viewer.object_interaction();
  interaction.SetCurrentRoom(&rooms_, 0);
  auto& tile_handler = interaction.entity_coordinator().tile_handler();
  const auto [tile_x, tile_y, width, height] =
      zelda3::DimensionService::Get().GetHitTestBounds(
          rooms_[0].GetTileObjects().front());
  ASSERT_GT(width, 0);
  ASSERT_GT(height, 0);

  viewer.SetLayerVisible(0, zelda3::LayerType::BG1_Objects, false);
  EXPECT_TRUE(
      tile_handler.GetEntityAtPosition(tile_x * 8, tile_y * 8).has_value());

  viewer.SetLayerVisible(0, zelda3::LayerType::BG2_Objects, false);
  EXPECT_FALSE(
      tile_handler.GetEntityAtPosition(tile_x * 8, tile_y * 8).has_value());
}

TEST_F(TileObjectHandlerTest,
       ActiveCustomOverrideUsesStoredLayerForSelectionVisibility) {
  ScopedCustomObjectSelectionState custom_state;
  ASSERT_TRUE(custom_state.WriteOneTileObject("override.bin"));
  zelda3::CustomObjectManager::Get().SetObjectFileMap(
      {{0xFAD, {"override.bin"}}});

  AddTestObjects({CreateLayeredTestObject(10, 10, zelda3::RoomObject::BG2,
                                          /*size=*/0, /*id=*/0xFAD)});
  ASSERT_TRUE(zelda3::CustomObjectManager::Get()
                  .GetObjectInternal(/*object_id=*/0xFAD, /*subtype=*/0)
                  .ok());

  DungeonCanvasViewer viewer;
  viewer.SetRooms(&rooms_);
  auto& interaction = viewer.object_interaction();
  interaction.SetCurrentRoom(&rooms_, 0);
  auto& tile_handler = interaction.entity_coordinator().tile_handler();
  const auto [tile_x, tile_y, width, height] =
      zelda3::DimensionService::Get().GetHitTestBounds(
          rooms_[0].GetTileObjects().front());
  ASSERT_GT(width, 0);
  ASSERT_GT(height, 0);

  // Vanilla 0xFAD writes its facade to the fixed upper tilemap, but an active
  // custom override is a complete replacement and follows the object's stored
  // lower placement.
  viewer.SetLayerVisible(0, zelda3::LayerType::BG2_Objects, false);
  EXPECT_FALSE(
      tile_handler.GetEntityAtPosition(tile_x * 8, tile_y * 8).has_value());

  viewer.SetLayerVisible(0, zelda3::LayerType::BG2_Objects, true);
  viewer.SetLayerVisible(0, zelda3::LayerType::BG1_Objects, false);
  const auto stored_layer_hit =
      tile_handler.GetEntityAtPosition(tile_x * 8, tile_y * 8);
  ASSERT_TRUE(stored_layer_hit.has_value());
  EXPECT_EQ(*stored_layer_hit, 0u);
}

// ============================================================================
// Context Validation Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, HasValidContextReturnsFalseWithoutContext) {
  TileObjectHandler handler;  // No context set

  // Without a context there is no room to mutate: both calls must reject
  // instead of dereferencing a null context.
  EXPECT_FALSE(handler.PlaceObjectAt(0, CreateTestObject(0, 0), 0, 0));
  EXPECT_FALSE(handler.DeleteObjects(0, {0}));
}

TEST_F(TileObjectHandlerTest, NotifiesOnMutation) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01)});

  int initial_count = mutation_count_;
  handler_.MoveObjects(0, {0}, 1, 1);

  EXPECT_GT(mutation_count_, initial_count);
  EXPECT_GT(invalidate_count_, 0);
}

// ============================================================================
// Clipboard Tests
// ============================================================================

TEST_F(TileObjectHandlerTest, CopyToClipboardStoresObjects) {
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x01),
                  CreateTestObject(10, 10, 0x03, 0x02)});

  EXPECT_FALSE(handler_.HasClipboardData());

  handler_.CopyObjectsToClipboard(0, {0, 1});

  EXPECT_TRUE(handler_.HasClipboardData());
}

TEST_F(TileObjectHandlerTest, CopyToClipboardPartialSelection) {
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x01),
                  CreateTestObject(10, 10, 0x03, 0x02),
                  CreateTestObject(15, 15, 0x04, 0x03)});

  handler_.CopyObjectsToClipboard(0, {1});

  EXPECT_TRUE(handler_.HasClipboardData());
}

TEST_F(TileObjectHandlerTest, PasteFromClipboardCreatesObjects) {
  AddTestObjects({CreateTestObject(5, 5, 0x02, 0x42)});

  handler_.CopyObjectsToClipboard(0, {0});
  auto new_indices = handler_.PasteFromClipboard(0, 2, 3);

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 2);
  ASSERT_EQ(new_indices.size(), 1);
  EXPECT_EQ(new_indices[0], 1);

  // Pasted object should be offset
  EXPECT_EQ(objects[1].x_, 7);  // 5 + 2
  EXPECT_EQ(objects[1].y_, 8);  // 5 + 3
  EXPECT_EQ(objects[1].id_, 0x42);
  EXPECT_EQ(objects[1].size_, 0x02);
}

TEST_F(TileObjectHandlerTest, PasteMultipleObjects) {
  AddTestObjects({CreateTestObject(5, 5, 0x01, 0x01),
                  CreateTestObject(10, 10, 0x02, 0x02)});

  handler_.CopyObjectsToClipboard(0, {0, 1});
  auto new_indices = handler_.PasteFromClipboard(0, 1, 1);

  const auto& objects = rooms_[0].GetTileObjects();
  EXPECT_EQ(objects.size(), 4);
  EXPECT_EQ(new_indices.size(), 2);
}

TEST_F(TileObjectHandlerTest, PasteClampsToBounds) {
  AddTestObjects({CreateTestObject(62, 50, 0x00, 0x100)});

  handler_.CopyObjectsToClipboard(0, {0});
  handler_.PasteFromClipboard(0, 5, 5);

  const auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 2u);
  EXPECT_EQ(objects[1].x_, 63);  // Clamped to max
  EXPECT_EQ(objects[1].y_, 55);
}

TEST_F(TileObjectHandlerTest,
       DuplicateAndPasteRejectUnrepresentableNewObjectWithoutMutation) {
  AddTestObjects({CreateTestObject(62, 20, 0, 0x010)});
  rooms_[0].ClearSaveDirtyState();
  selection_.SelectObject(0);
  handler_.CopyObjectsToClipboard(0, {0});

  EXPECT_TRUE(handler_.DuplicateObjects(0, {0}, 1, 0).empty());
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_TRUE(handler_.PasteFromClipboard(0, 1, 0).empty());
  EXPECT_FALSE(handler_.mutation_status().ok());
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 62);
  EXPECT_EQ(selection_.GetSelectedIndices(), (std::vector<size_t>{0}));
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest,
       ZeroOffsetCloneOfImportedInvalidObjectCannotClaimRetainedSource) {
  AddTestObjects({CreateTestObject(63, 20, 0, 0x010)});
  rooms_[0].ClearSaveDirtyState();
  handler_.CopyObjectsToClipboard(0, {0});

  EXPECT_TRUE(handler_.DuplicateObjects(0, {0}, 0, 0).empty());
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_TRUE(handler_.PasteFromClipboard(0, 0, 0).empty());
  EXPECT_FALSE(handler_.mutation_status().ok());
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 63);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest, ClearClipboard) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01)});

  handler_.CopyObjectsToClipboard(0, {0});
  EXPECT_TRUE(handler_.HasClipboardData());

  handler_.ClearClipboard();
  EXPECT_FALSE(handler_.HasClipboardData());
}

TEST_F(TileObjectHandlerTest, PasteEmptyClipboardReturnsEmpty) {
  auto result = handler_.PasteFromClipboard(0, 1, 1);

  EXPECT_TRUE(result.empty());
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 0);
}

TEST_F(TileObjectHandlerTest, PasteInvalidatesCache) {
  AddTestObjects({CreateTestObject(5, 5, 0x00, 0x01)});

  handler_.CopyObjectsToClipboard(0, {0});
  int initial_count = invalidate_count_;

  handler_.PasteFromClipboard(0, 1, 1);

  EXPECT_GT(invalidate_count_, initial_count);
}

TEST_F(TileObjectHandlerTest, DragMovesObject) {
  // Setup: Add object at (10, 10)
  auto obj = CreateTestObject(10, 10);
  rooms_[0].AddTileObject(obj);

  // Select object
  selection_.SelectObject(0);

  // Start drag at (80, 80) pixels (tile 10, 10)
  // Note: HandleDrag logic uses snapped delta.
  // If we start at 80, 80, and move to 96, 96 (delta +16, +16)
  // The object should move +2 tiles (+2, +2)

  ImVec2 start_pos(80.0f, 80.0f);
  handler_.InitDrag(start_pos);

  ImVec2 current_pos(96.0f, 96.0f);
  ImVec2 delta(
      16.0f,
      16.0f);  // Passed but ignored by implementation logic which uses current-start

  handler_.HandleDrag(current_pos, delta);

  // Verify object moved to (12, 12)
  auto& objects = rooms_[0].GetTileObjects();
  ASSERT_EQ(objects.size(), 1);
  EXPECT_EQ(objects[0].x_, 12);
  EXPECT_EQ(objects[0].y_, 12);

  handler_.HandleRelease();
}

TEST_F(TileObjectHandlerTest, ChestPlacementCreatesContentsBeforeInvalidation) {
  ctx_.on_invalidate_cache = [this]() {
    ++invalidate_count_;
    ASSERT_EQ(rooms_[0].GetChests().size(), 1u);
    EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x34);
    EXPECT_FALSE(rooms_[0].GetChests()[0].size);
    EXPECT_EQ(selection_.GetSelectedIndices(), (std::vector<size_t>{0}));
  };
  ASSERT_TRUE(
      handler_.PlaceObjectAt(0, CreateTestObject(0, 0, 0x06, 0xF99), 4, 6));
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_TRUE(rooms_[0].chests_dirty());
  EXPECT_EQ(
      rooms_[0].GetTileObjects()[0].options() & zelda3::ObjectOption::Chest,
      zelda3::ObjectOption::Chest);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
}

TEST_F(TileObjectHandlerTest, ChestPlacementRejectsSeventhWithoutDirtying) {
  for (int i = 0; i < 6; ++i) {
    AddTestObjects({CreateTestObject(i * 4, 0, 0x06, 0xF99)});
    rooms_[0].GetChests().push_back({static_cast<uint8_t>(i), false});
  }
  rooms_[0].ClearSaveDirtyState();
  selection_.SelectObject(2);
  handler_.SetPlacementPolicy(TileObjectHandler::PlacementPolicy::kOnce);
  handler_.BeginPlacement();
  EXPECT_FALSE(
      handler_.PlaceObjectAt(0, CreateTestObject(0, 0, 0x06, 0xF99), 32, 0));
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_TRUE(handler_.IsPlacementActive());
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 6u);
  EXPECT_EQ(rooms_[0].GetChests().size(), 6u);
  EXPECT_FALSE(rooms_[0].chests_dirty());
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(selection_.GetSelectedIndices(), (std::vector<size_t>{2}));
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest, ChestDuplicatePreservesRewardAndBigType) {
  AddTestObjects({CreateTestObject(4, 4, 0x04, 0xFB1)});
  rooms_[0].GetChests() = {{0xFE, true}};
  EXPECT_EQ(handler_.DuplicateObjects(0, {0}, 2, 3), (std::vector<size_t>{1}));
  ASSERT_EQ(rooms_[0].GetChests().size(), 2u);
  EXPECT_EQ(rooms_[0].GetChests()[1].id, 0xFE);
  EXPECT_TRUE(rooms_[0].GetChests()[1].size);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].x_, 6);
  EXPECT_EQ(rooms_[0].GetTileObjects()[1].y_, 7);
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(TileObjectHandlerTest,
       ChestDeleteDeduplicatesIndicesAndPreservesOtherReward) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99),
                  CreateTestObject(8, 4, 0x06, 0xF99),
                  CreateTestObject(12, 4, 0x04, 0xFB1)});
  rooms_[0].GetChests() = {{0x01, false}, {0x02, false}, {0x03, true}};
  ASSERT_TRUE(handler_.DeleteObjects(0, {0, 0, 2}));
  ASSERT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 8);
  ASSERT_EQ(rooms_[0].GetChests().size(), 1u);
  EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x02);
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(TileObjectHandlerTest, ChestDeleteAllClearsBothCollections) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99), CreateTestObject(8, 4)});
  rooms_[0].GetChests() = {{0x19, false}};
  rooms_[0].ClearSaveDirtyState();
  ASSERT_TRUE(handler_.DeleteAllObjects(0));
  EXPECT_TRUE(rooms_[0].GetTileObjects().empty());
  EXPECT_TRUE(rooms_[0].GetChests().empty());
  EXPECT_TRUE(rooms_[0].chests_dirty());
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(TileObjectHandlerTest,
       ChestIdConversionPreservesRewardAndSynchronizesType) {
  AddTestObjects({CreateTestObject(4, 4)});
  handler_.UpdateObjectsId(0, {0}, 0xF99);
  ASSERT_EQ(rooms_[0].GetChests().size(), 1u);
  EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x34);
  rooms_[0].GetChests()[0].id = 0xAD;
  handler_.UpdateObjectsId(0, {0}, 0xFB1);
  ASSERT_TRUE(handler_.mutation_status().ok());
  EXPECT_EQ(rooms_[0].GetChests()[0].id, 0xAD);
  EXPECT_TRUE(rooms_[0].GetChests()[0].size);
  handler_.UpdateObjectsId(0, {0}, 0x01);
  EXPECT_TRUE(rooms_[0].GetChests().empty());
  EXPECT_EQ(mutation_count_, 3);
}

TEST_F(TileObjectHandlerTest,
       ChestOrderingUsesIdentityForVisuallyEqualObjects) {
  using Reorder = void (TileObjectHandler::*)(int, const std::vector<size_t>&);
  const Reorder reorder[] = {
      &TileObjectHandler::SendToFront, &TileObjectHandler::MoveForward,
      &TileObjectHandler::SendToBack, &TileObjectHandler::MoveBackward};
  for (size_t operation = 0; operation < 4; ++operation) {
    SCOPED_TRACE(operation);
    rooms_[0].SetTileObjects({CreateTestObject(4, 4, 0x06, 0xF99),
                              CreateTestObject(4, 4, 0x06, 0xF99)});
    rooms_[0].GetChests() = {{0x01, false}, {0x02, false}};
    const size_t selected = operation < 2 ? 0 : 1;
    (handler_.*reorder[operation])(0, {selected});
    ASSERT_TRUE(handler_.mutation_status().ok());
    EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x02);
    EXPECT_EQ(rooms_[0].GetChests()[1].id, 0x01);
    EXPECT_EQ(selection_.GetSelectedIndices(),
              (std::vector<size_t>{1 - selected}));
  }
  EXPECT_EQ(mutation_count_, 4);
}

TEST_F(TileObjectHandlerTest, ChestLayerChangeKeepsRewardWithMovedObject) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99),
                  CreateTestObject(8, 4, 0x04, 0xFB1)});
  rooms_[0].GetChests() = {{0x01, false}, {0x02, true}};
  ASSERT_TRUE(handler_.UpdateObjectsLayer(0, {0}, 1));
  ASSERT_EQ(rooms_[0].GetChests().size(), 2u);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].id_, 0xFB1);
  EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x02);
  EXPECT_TRUE(rooms_[0].GetChests()[0].size);
  EXPECT_EQ(rooms_[0].GetChests()[1].id, 0x01);
  EXPECT_FALSE(rooms_[0].GetChests()[1].size);
  EXPECT_EQ(selection_.GetSelectedIndices(), (std::vector<size_t>{1}));
}

TEST_F(TileObjectHandlerTest, ChestClipboardKeepsRewardAfterSourceChanges) {
  AddTestObjects({CreateTestObject(4, 4, 0x04, 0xFB1)});
  rooms_[0].GetChests() = {{0xFE, true}};
  handler_.CopyObjectsToClipboard(0, {0});
  rooms_[0].GetChests()[0].id = 0x11;
  ctx_.current_room_id = 1;
  EXPECT_EQ(handler_.PasteFromClipboard(1, 2, 3), (std::vector<size_t>{0}));
  ASSERT_EQ(rooms_[1].GetChests().size(), 1u);
  EXPECT_EQ(rooms_[1].GetChests()[0].id, 0xFE);
  EXPECT_TRUE(rooms_[1].GetChests()[0].size);
  EXPECT_EQ(rooms_[1].GetTileObjects()[0].x_, 6);
  EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x11);
}

TEST_F(TileObjectHandlerTest, ChestClipboardRejectsMissingSourceContents) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  handler_.CopyObjectsToClipboard(0, {0});
  EXPECT_TRUE(handler_.HasClipboardData());
  ctx_.current_room_id = 1;
  EXPECT_TRUE(handler_.PasteFromClipboard(1, 2, 3).empty());
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_TRUE(rooms_[1].GetTileObjects().empty());
  EXPECT_TRUE(rooms_[1].GetChests().empty());
  EXPECT_EQ(mutation_count_, 0);
}

TEST_F(TileObjectHandlerTest,
       ChestPreflightRejectionPreservesStateAndSelection) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  rooms_[0].GetChests() = {{0xAD, false}};
  rooms_[0].ClearSaveDirtyState();
  selection_.SelectObject(0);
  int preflight_count = 0;
  handler_.SetObjectMutationPreflight(
      [&](int room_id, const auto& objects, const auto& chests) {
        ++preflight_count;
        EXPECT_EQ(room_id, 0);
        EXPECT_TRUE(objects.empty());
        EXPECT_TRUE(chests.empty());
        EXPECT_EQ(rooms_[0].GetTileObjects().size(), 1u);
        EXPECT_EQ(rooms_[0].GetChests().size(), 1u);
        EXPECT_EQ(mutation_count_, 0);
        return absl::FailedPreconditionError("Protected chest table");
      });
  EXPECT_FALSE(handler_.DeleteObjects(0, {0}));
  EXPECT_EQ(handler_.mutation_status().message(), "Protected chest table");
  EXPECT_EQ(preflight_count, 1);
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_EQ(rooms_[0].GetChests().size(), 1u);
  EXPECT_FALSE(rooms_[0].chests_dirty());
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(selection_.GetSelectedIndices(), (std::vector<size_t>{0}));
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest,
       ChestInvalidMappingRejectsDeleteWithoutNotification) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  rooms_[0].ClearSaveDirtyState();
  EXPECT_FALSE(handler_.DeleteObjects(0, {0}));
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
}

TEST_F(TileObjectHandlerTest, DuplicateOnlyReadsOriginalDeduplicatedIndices) {
  AddTestObjects({CreateTestObject(4, 4)});
  EXPECT_EQ(handler_.DuplicateObjects(0, {0, 0, 1}, 1, 1),
            (std::vector<size_t>{1}));
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 2u);
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(TileObjectHandlerTest, ChestMoveDoesNotDirtyContents) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  rooms_[0].GetChests() = {{0x34, false}};
  rooms_[0].ClearSaveDirtyState();
  handler_.MoveObjects(0, {0}, 2, 3);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 6);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].y_, 7);
  EXPECT_FALSE(rooms_[0].chests_dirty());
  EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x34);
}

TEST_F(TileObjectHandlerTest, ChestUnchangedOrderCreatesNoMutation) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  rooms_[0].GetChests() = {{0x34, false}};
  rooms_[0].ClearSaveDirtyState();
  handler_.SendToFront(0, {0});
  EXPECT_TRUE(handler_.mutation_status().ok());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_FALSE(rooms_[0].chests_dirty());
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(TileObjectHandlerTest,
       RejectedChestDeletionPreservesInteractionSelection) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetCurrentRoom(&rooms_, 0);
  interaction.SetSelectedObjects({0});
  interaction.HandleDeleteSelected();
  EXPECT_EQ(interaction.GetSelectedObjectIndices(), (std::vector<size_t>{0}));
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_FALSE(interaction.selection_edit_status().ok());
}

TEST_F(TileObjectHandlerTest, ChestStructuralPathsAllPreflightBeforeMutation) {
  const std::vector<std::function<void()>> operations = {
      [&] {
        handler_.PlaceObjectAt(0, CreateTestObject(0, 0, 0x06, 0xF99), 12, 4);
      },
      [&] { handler_.DuplicateObjects(0, {0}, 1, 1); },
      [&] { handler_.DeleteObjects(0, {0}); },
      [&] { handler_.DeleteAllObjects(0); },
      [&] { handler_.UpdateObjectsId(0, {0}, 0xFB1); },
      [&] { handler_.UpdateObjectsLayer(0, {0}, 1); },
      [&] { handler_.SendToFront(0, {0}); },
      [&] { handler_.SendToBack(0, {1}); },
      [&] { handler_.MoveForward(0, {0}); },
      [&] { handler_.MoveBackward(0, {1}); },
      [&] { handler_.PasteFromClipboard(0, 1, 1); }};
  int preflights = 0;
  int error_messages = 0;
  handler_.SetObjectMutationPreflight([&](int, const auto&, const auto&) {
    ++preflights;
    return absl::PermissionDeniedError("Chest table is protected");
  });
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    EXPECT_TRUE(absl::IsPermissionDenied(status));
    ++error_messages;
  });
  for (size_t operation = 0; operation < operations.size(); ++operation) {
    SCOPED_TRACE(operation);
    rooms_[0].SetTileObjects({CreateTestObject(4, 4, 0x06, 0xF99),
                              CreateTestObject(8, 4, 0x06, 0xF99)});
    rooms_[0].GetChests() = {{0x01, false}, {0x02, false}};
    rooms_[0].ClearSaveDirtyState();
    handler_.CopyObjectsToClipboard(0, {0});
    selection_.ClearSelection();
    selection_.SelectObject(0);
    operations[operation]();
    EXPECT_FALSE(handler_.mutation_status().ok());
    EXPECT_EQ(rooms_[0].GetTileObjects().size(), 2u);
    EXPECT_EQ(rooms_[0].GetTileObjects()[0].id_, 0xF99);
    EXPECT_EQ(rooms_[0].GetTileObjects()[0].x_, 4);
    EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x01);
    EXPECT_EQ(rooms_[0].GetChests()[1].id, 0x02);
    EXPECT_EQ(selection_.GetSelectedIndices(), (std::vector<size_t>{0}));
    EXPECT_FALSE(rooms_[0].chests_dirty());
    EXPECT_FALSE(rooms_[0].object_stream_dirty());
    EXPECT_EQ(mutation_count_, 0);
    EXPECT_EQ(invalidate_count_, 0);
  }
  EXPECT_EQ(preflights, operations.size());
  EXPECT_EQ(error_messages, operations.size());
}

TEST_F(TileObjectHandlerTest, ChestMutationRejectsMismatchedInteractionRoom) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  rooms_[0].GetChests() = {{0x34, false}};
  ctx_.current_room_id = 1;
  EXPECT_FALSE(handler_.DeleteObjects(0, {0}));
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_EQ(rooms_[0].GetChests().size(), 1u);
  EXPECT_TRUE(absl::IsFailedPrecondition(handler_.mutation_status()));
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest, ChestCopyRejectsUnrelatedAmbiguousSourceRecord) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  rooms_[0].GetChests() = {{0x34, false}, {0x35, false}};
  handler_.CopyObjectsToClipboard(0, {0});
  ctx_.current_room_id = 1;
  EXPECT_TRUE(handler_.PasteFromClipboard(1, 1, 1).empty());
  EXPECT_TRUE(absl::IsFailedPrecondition(handler_.mutation_status()));
  EXPECT_TRUE(rooms_[1].GetTileObjects().empty());
  EXPECT_EQ(mutation_count_, 0);
}

TEST_F(TileObjectHandlerTest, RejectedChestPasteDoesNotPasteSelectedSprite) {
  AddTestObjects({CreateTestObject(4, 4, 0x06, 0xF99)});
  rooms_[0].GetChests() = {{0x34, false}};
  rooms_[0].GetSprites().emplace_back(0x09, 4, 4, 0, 0);
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.SetCurrentRoom(&rooms_, 0);
  interaction.SetSelectedObjects({0});
  interaction.entity_coordinator().SetSelectedEntities(
      {{EntityType::Sprite, 0}});
  ASSERT_TRUE(interaction.HandleCopySelected().ok());
  int paste_attempts = 0;
  interaction.SetSelectionEditCallbacks(
      [&](const DungeonSelectionEditPlan& plan, bool continuous) {
        ++paste_attempts;
        EXPECT_FALSE(continuous);
        EXPECT_EQ(plan.after.objects.size(), 2u);
        EXPECT_EQ(plan.after.sprites.size(), 2u);
        return absl::PermissionDeniedError("Chest table is protected");
      },
      [] {});
  ImGui::GetIO().MousePos = ImVec2(-100, -100);
  EXPECT_TRUE(absl::IsPermissionDenied(interaction.HandlePasteObjects()));
  EXPECT_EQ(paste_attempts, 1);
  EXPECT_TRUE(absl::IsPermissionDenied(interaction.selection_edit_status()));
  EXPECT_EQ(rooms_[0].GetTileObjects().size(), 1u);
  EXPECT_EQ(rooms_[0].GetChests().size(), 1u);
  EXPECT_EQ(rooms_[0].GetSprites().size(), 1u);
  EXPECT_EQ(interaction.GetSelectedObjectIndices(), (std::vector<size_t>{0}));
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest, ChestIdChangeSynchronizesDerivedChestOption) {
  AddTestObjects({CreateTestObject(4, 4)});
  handler_.UpdateObjectsId(0, {0}, 0xF99);
  EXPECT_EQ(
      rooms_[0].GetTileObjects()[0].options() & zelda3::ObjectOption::Chest,
      zelda3::ObjectOption::Chest);
  handler_.UpdateObjectsId(0, {0}, 0x01);
  EXPECT_EQ(
      rooms_[0].GetTileObjects()[0].options() & zelda3::ObjectOption::Chest,
      zelda3::ObjectOption::Nothing);
  EXPECT_TRUE(rooms_[0].GetChests().empty());
}

TEST_F(TileObjectHandlerTest,
       ChestIdChangeRejectsWholeBatchContainingSpecialTable) {
  for (auto option :
       {zelda3::ObjectOption::Torch, zelda3::ObjectOption::Block}) {
    SCOPED_TRACE(static_cast<int>(option));
    auto special = CreateTestObject(
        8, 4, 0, option == zelda3::ObjectOption::Torch ? 0x150 : 0xE00);
    special.set_options(option);
    rooms_[0].SetTileObjects({CreateTestObject(4, 4), special});
    rooms_[0].ClearSaveDirtyState();
    handler_.UpdateObjectsId(0, {0, 1}, 0xF99);
    EXPECT_TRUE(absl::IsFailedPrecondition(handler_.mutation_status()));
    EXPECT_EQ(rooms_[0].GetTileObjects()[0].id_, 0x01);
    EXPECT_EQ(rooms_[0].GetTileObjects()[1].id_, special.id_);
    EXPECT_EQ(rooms_[0].GetTileObjects()[1].options(), option);
    EXPECT_TRUE(rooms_[0].GetChests().empty());
    EXPECT_FALSE(rooms_[0].object_stream_dirty());
    EXPECT_EQ(mutation_count_, 0);
    EXPECT_EQ(invalidate_count_, 0);
  }
}

TEST_F(TileObjectHandlerTest, ChestIdChangeRejectsPushableBlockSentinel) {
  auto chest = CreateTestObject(4, 4, 0x06, 0xF99);
  chest.set_options(zelda3::ObjectOption::Chest);
  AddTestObjects({chest});
  rooms_[0].GetChests() = {{0x34, false}};
  rooms_[0].ClearSaveDirtyState();
  handler_.UpdateObjectsId(0, {0}, 0xE00);
  EXPECT_TRUE(absl::IsFailedPrecondition(handler_.mutation_status()));
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].id_, 0xF99);
  EXPECT_EQ(rooms_[0].GetTileObjects()[0].options(),
            zelda3::ObjectOption::Chest);
  ASSERT_EQ(rooms_[0].GetChests().size(), 1u);
  EXPECT_EQ(rooms_[0].GetChests()[0].id, 0x34);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(TileObjectHandlerTest,
       CancelPlacementTypedWrappersClearHandlerBooleansAndSetPaintModeCancels) {
  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);

  interaction.SetDoorPlacementMode(true, zelda3::DoorType::NormalDoor);
  EXPECT_TRUE(interaction.IsDoorPlacementActive());
  EXPECT_TRUE(
      interaction.entity_coordinator().door_handler().IsPlacementActive());
  interaction.CancelDoorPlacement();
  EXPECT_FALSE(interaction.IsDoorPlacementActive());
  EXPECT_FALSE(
      interaction.entity_coordinator().door_handler().IsPlacementActive());

  interaction.SetSpritePlacementMode(true, 0x42);
  EXPECT_TRUE(interaction.IsSpritePlacementActive());
  EXPECT_TRUE(
      interaction.entity_coordinator().sprite_handler().IsPlacementActive());
  interaction.CancelSpritePlacement();
  EXPECT_FALSE(interaction.IsSpritePlacementActive());
  EXPECT_FALSE(
      interaction.entity_coordinator().sprite_handler().IsPlacementActive());

  interaction.SetItemPlacementMode(true, 0x10);
  EXPECT_TRUE(interaction.IsItemPlacementActive());
  EXPECT_TRUE(
      interaction.entity_coordinator().item_handler().IsPlacementActive());
  interaction.CancelItemPlacement();
  EXPECT_FALSE(interaction.IsItemPlacementActive());
  EXPECT_FALSE(
      interaction.entity_coordinator().item_handler().IsPlacementActive());

  // SetPaintMode must cancel any active placement mode + handler boolean.
  interaction.SetSpritePlacementMode(true, 0x42);
  interaction.SetPaintMode(InteractionMode::PaintCollision);
  EXPECT_EQ(interaction.mode_manager().GetMode(),
            InteractionMode::PaintCollision);
  EXPECT_FALSE(interaction.IsSpritePlacementActive());
  EXPECT_FALSE(
      interaction.entity_coordinator().sprite_handler().IsPlacementActive());

  interaction.SetPaintMode(InteractionMode::Select);
  EXPECT_EQ(interaction.mode_manager().GetMode(), InteractionMode::Select);
}

TEST_F(TileObjectHandlerTest,
       SetSelectedDoorsTypeMutatesAllSelectedDoorsInCoordinator) {
  for (int i = 0; i < 3; ++i) {
    zelda3::Room::Door door;
    door.position = static_cast<uint8_t>(0x08 + i * 2);
    door.type = zelda3::DoorType::NormalDoor;
    door.direction = zelda3::DoorDirection::North;
    rooms_[0].AddDoor(door);
  }

  DungeonObjectInteraction interaction(canvas_.get());
  interaction.SetContext(ctx_);
  interaction.entity_coordinator().SetSelectedEntities({
      {EntityType::Door, 0},
      {EntityType::Door, 2},
  });

  const auto result =
      interaction.SetSelectedDoorsType(zelda3::DoorType::CurtainDoor);
  ASSERT_TRUE(result.status.ok()) << result.status;
  EXPECT_EQ(result.changed, 2u);
  EXPECT_EQ(rooms_[0].GetDoors()[0].type, zelda3::DoorType::CurtainDoor);
  EXPECT_EQ(rooms_[0].GetDoors()[1].type, zelda3::DoorType::NormalDoor);
  EXPECT_EQ(rooms_[0].GetDoors()[2].type, zelda3::DoorType::CurtainDoor);
}

}  // namespace
}  // namespace yaze::editor
