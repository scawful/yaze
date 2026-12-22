#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "app/editor/dungeon/inspectors/dungeon_sprite_variant_picker.h"
#include "app/editor/dungeon/interaction/door_interaction_handler.h"
#include "app/editor/dungeon/interaction/interaction_context.h"
#include "app/editor/dungeon/interaction/item_interaction_handler.h"
#include "app/editor/dungeon/interaction/sprite_interaction_handler.h"
#include "app/gui/canvas/canvas.h"
#include "expanded_guard_fixture.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/room.h"

#include <gtest/gtest.h>
#include <array>
#include <limits>
#include <optional>
#include <vector>

#include <cstdlib>
#include <filesystem>
#include "app/editor/dungeon/castle_guard_view.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "core/project.h"
#include "rom/rom.h"
#include "zelda3/sprite/sprite_requirements.h"
namespace yaze::editor {
namespace {

// ============================================================================
// Sprite Interaction Handler Tests
// ============================================================================

class TestableSpriteInteractionHandler : public SpriteInteractionHandler {
 public:
  using BaseEntityHandler::GetCanvasTransform;
};

class SpriteInteractionHandlerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::CreateContext();
    ImGui::GetIO().DisplaySize = ImVec2(1024, 768);

    canvas_ = std::make_unique<gui::Canvas>("TestCanvas", ImVec2(512, 512),
                                            gui::CanvasGridSize::k16x16);

    ctx_.rooms = &rooms_;
    ctx_.current_room_id = 0;
    ctx_.canvas = canvas_.get();
    ctx_.on_mutation = [this]() {
      mutation_count_++;
    };
    ctx_.on_invalidate_cache = [this]() {
      invalidate_count_++;
    };
    handler_.SetContext(&ctx_);
  }

  void TearDown() override {
    canvas_.reset();
    ImGui::DestroyContext();
  }

  // The default room store ends at $127. These tests need the expanded
  // room range to exercise selection and mutation in the east wing.
  void EnableEastWing() {
    std::vector<uint8_t> expanded;
    expanded.resize(0x200000, 0x00);
    ASSERT_NO_FATAL_FAILURE(test_fixture::SetExpandedGuardLayout(expanded));
    ASSERT_TRUE(expanded_rom_.LoadFromData(expanded).ok());
    rooms_.SetRom(&expanded_rom_);
    ASSERT_NE(rooms_.TryEnsureRoom(0x14A), nullptr);
  }

  void AddSprites(int count) {
    auto& sprites = rooms_[0].GetSprites();
    for (int i = 0; i < count; ++i) {
      sprites.emplace_back(static_cast<uint8_t>(i % 256),
                           static_cast<uint8_t>(i % 32),
                           static_cast<uint8_t>(i % 32), 0, 0);
    }
  }

  std::unique_ptr<gui::Canvas> canvas_;
  Rom expanded_rom_;
  DungeonRoomStore rooms_;
  InteractionContext ctx_;
  TestableSpriteInteractionHandler handler_;
  int mutation_count_ = 0;
  int invalidate_count_ = 0;
};

TEST_F(SpriteInteractionHandlerTest, LegacyGuardDragAndEndpointAreSingleEdits) {
  ctx_.current_room_id = 0x64;
  auto& sprites = rooms_[0x64].GetSprites();
  sprites.emplace_back(0x41, 15, 6, 0, 1);
  sprites.front().set_key_drop(2);
  handler_.SetGuardEditing(true);
  handler_.show_guard_sight = true;
  ASSERT_TRUE(handler_.HandleClick(248, 104));
  handler_.HandleRelease();
  EXPECT_FALSE(handler_.HandleGuardEndpoint(392, 140));
  EXPECT_FALSE(handler_.HandleClick(248, 136));
  EXPECT_EQ(mutation_count_, 0);
  ASSERT_TRUE(handler_.HandleClick(248, 104));
  handler_.HandleDrag({232, 104}, {});
  const auto preview = handler_.PreviewGuard(0x64, 0, sprites.front());
  EXPECT_EQ(preview.start, (castle_guard::Point{224, 96}));
  EXPECT_FALSE(preview.legacy);
  EXPECT_EQ(sprites.front().subtype(), 0);
  handler_.HandleRelease();
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(sprites.front().subtype(), 0x11);
  EXPECT_EQ(sprites.front().x(), 14);
  ASSERT_TRUE(handler_.HandleGuardEndpoint(392, 108));
  handler_.HandleDrag({296, 108}, {});
  EXPECT_TRUE(handler_.PreviewGuard(0x64, 0, sprites.front()).short_span);
  EXPECT_EQ(sprites.front().subtype(), 0x11);
  handler_.HandleRelease();
  EXPECT_EQ(mutation_count_, 2);
  EXPECT_EQ(sprites.front().subtype(), 0x13);
  EXPECT_EQ(sprites.front().layer(), 1);
  EXPECT_EQ(sprites.front().key_drop(), 2);
  EXPECT_EQ(sprites.front().x(), 14);
  EXPECT_EQ(sprites.front().y(), 6);
}

TEST_F(SpriteInteractionHandlerTest, UnsupportedGuardSourceDoesNotWriteJobs) {
  ctx_.current_room_id = 0x64;
  auto& sprites = rooms_[0x64].GetSprites();
  sprites.emplace_back(0x41, 8, 22, 0, 0);
  handler_.SetGuardEditing(false);
  ASSERT_TRUE(handler_.HandleClick(136, 360));
  handler_.HandleDrag({152, 376}, {});
  handler_.HandleRelease();
  EXPECT_EQ(sprites.front().subtype(), 0);
  EXPECT_EQ(sprites.front().x(), 9);
  EXPECT_EQ(sprites.front().y(), 23);
  EXPECT_EQ(mutation_count_, 1);
}

using RawResult = SpriteInteractionHandler::RawEditResult;

TEST_F(SpriteInteractionHandlerTest, NativeCastleFixtureKeepsJobs) {
  const char* root = std::getenv("YAZE_NATIVE_CASTLE_FIXTURE");
  if (!root || !*root)
    GTEST_SKIP() << "Supply a private position-bound Castle fixture";
  const std::filesystem::path path(root);
  project::YazeProject project;
  project.filepath = (path / "project.yaze").string();
  project.code_folder = (path / "compiler-source").string();
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromFile(
                      (path / "source-native/Roms/hack_manifest.json").string())
                  .ok());
  CastleGuardView view;
  view.Bind(&project);
  ASSERT_TRUE(view.native_jobs());
  ASSERT_FALSE(view.tagged());
  handler_.SetGuardEditing(view.tagged(), view.native_jobs());
  ASSERT_TRUE(expanded_rom_.LoadFromFile((path / "rom").string()).ok());
  auto source = zelda3::LoadRoomHeaderFromRom(&expanded_rom_, 0x64);
  source.LoadSprites();
  ctx_.current_room_id = 0x64;
  auto& sprites = rooms_[0x64].GetSprites();
  sprites = source.GetSprites();
  ASSERT_GE(sprites.size(), 3u);
  ASSERT_EQ(sprites[0].x(), 15);
  ASSERT_EQ(sprites[0].y(), 6);
  ASSERT_TRUE(handler_.HandleClick(248, 104));
  handler_.HandleDrag({232, 104}, {});
  EXPECT_TRUE(handler_.PreviewGuard(0x64, 0, sprites[0]).legacy);
  handler_.HandleRelease();
  EXPECT_EQ(sprites[0].x(), 15);
  EXPECT_FALSE(handler_.NudgeSelected(-1, 0));
  for (int i = 0; i < 3; ++i) {
    const auto s = source.GetSprites()[i];
    ASSERT_TRUE(
        castle_guard::Resolve(0x64, s.id(), s.subtype(), s.x(), s.y(), i)
            .legacy);
    EXPECT_EQ(handler_.EditSpriteGuarded(i, s.id(), s.x(), s.y() + 1,
                                         s.subtype(), s.layer(), s.key_drop()),
              RawResult::kRejected);
    EXPECT_EQ(sprites[i].y(), s.y());
    EXPECT_EQ(sprites[i].subtype(), 0);
  }
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(SpriteInteractionHandlerTest, NativeCastleMoveControls) {
  ctx_.current_room_id = 0x64;
  auto& sprites = rooms_[0x64].GetSprites();
  sprites.emplace_back(0x41, 15, 6, 0, 0);
  sprites.emplace_back(0x41, 13, 6, 0, 0);
  handler_.SetGuardEditing(false, true);
  EXPECT_FALSE(handler_.UpdateSprite(0, 0x41, 15, 6, 0x11, 0, 0));
  EXPECT_FALSE(handler_.UpdateSprite(1, 0x41, 15, 6, 0, 0, 0));
  EXPECT_TRUE(handler_.UpdateSprite(1, 0x41, 14, 6, 0, 0, 0));
  EXPECT_TRUE(handler_.UpdateSprite(1, 0x41, 14, 7, 0, 0, 0));
  EXPECT_EQ(sprites[1].subtype(), 0);
  handler_.SetGuardEditing(true, true);
  EXPECT_EQ(handler_.EditSpriteGuarded(0, 0x41, 14, 6, 0, 0, 0),
            RawResult::kApplied);
  EXPECT_EQ(handler_.EditSpriteGuarded(0, 0x41, 14, 8, 0x11, 0, 0),
            RawResult::kApplied);
  EXPECT_EQ(sprites[0].subtype(), 0x11);
  EnableEastWing();
  ctx_.current_room_id = 0x14a;
  handler_.SetGuardEditing(false, true);
  auto& east = rooms_[0x14a].GetSprites();
  east.emplace_back(0x41, 15, 6, 0, 0);
  ASSERT_TRUE(handler_.UpdateSprite(0, 0x41, 14, 6, 0, 0, 0));
  EXPECT_EQ(handler_.PreviewGuard(0x14a, 0, east[0]).role,
            castle_guard::Role::kHorizontal);
}

TEST_F(SpriteInteractionHandlerTest,
       InspectorGuardChangeWaitsForOneConfirmation) {
  ctx_.current_room_id = 0x64;
  auto& sprites = rooms_[0x64].GetSprites();
  sprites.emplace_back(0x41, 14, 8, 0x13, 0);
  sprites[0].set_key_drop(2);
  handler_.SetGuardEditing(true);
  handler_.SelectSprite(0);
  int checks = 0;
  handler_.SetSpriteMutationPreflight([&](int room, const auto& candidate) {
    ++checks;
    EXPECT_EQ(room, 0x64);
    EXPECT_EQ(candidate.at(0).id(), 0x43);
    EXPECT_EQ(candidate.at(0).key_drop(), 2);
    return absl::OkStatus();
  });
  auto replace = [&] {
    return handler_.EditSpriteGuarded(0, 0x43, 14, 8, 0x13, 0, 2);
  };
  ASSERT_EQ(replace(), RawResult::kHeld);
  ASSERT_TRUE(handler_.guard_edit_hold());
  ASSERT_EQ(handler_.guard_edit_hold()->lines.size(), 1u);
  EXPECT_EQ(handler_.guard_edit_hold()->lines.front(),
            "Guard at (14, 8): Upper patrol -> Warden");
  handler_.CancelGuardEdit();
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  EXPECT_EQ(sprites[0].id(), 0x41);
  EXPECT_EQ(mutation_count_, 0);
  ASSERT_EQ(replace(), RawResult::kHeld);
  EXPECT_EQ(checks, 0);
  ASSERT_TRUE(handler_.ConfirmGuardEdit());
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  EXPECT_EQ(checks, 1);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  EXPECT_EQ(sprites[0].id(), 0x43);
  EXPECT_EQ(sprites[0].subtype(), 0x13);
  EXPECT_EQ(sprites[0].key_drop(), 2);
}

TEST_F(SpriteInteractionHandlerTest, InspectorGuardStaleRosterAndSelection) {
  ASSERT_NO_FATAL_FAILURE(EnableEastWing());
  ctx_.current_room_id = 0x14A;
  auto& sprites = rooms_[0x14A].GetSprites();
  sprites.emplace_back(0x41, 16, 20, 0, 0);
  sprites.emplace_back(0x42, 23, 18, 0, 0);
  handler_.SetGuardEditing(true);
  handler_.SelectSprite(0);
  auto replace = [&] {
    return handler_.EditSpriteGuarded(0, 0x42, 16, 20, 0, 0, 0);
  };
  ASSERT_EQ(replace(), RawResult::kHeld);
  sprites[1].set_key_drop(1);
  EXPECT_FALSE(handler_.GuardEditHoldCurrent());
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  ASSERT_EQ(replace(), RawResult::kHeld);
  handler_.SelectSprite(1);
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  handler_.SelectSprite(0);
  ASSERT_EQ(replace(), RawResult::kHeld);
  ctx_.current_room_id = 0x64;
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  ctx_.current_room_id = 0x14A;
  ASSERT_EQ(replace(), RawResult::kHeld);
  DungeonRoomStore other(&expanded_rom_);
  other[0x14A].GetSprites() = sprites;
  ctx_.rooms = &other;
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  EXPECT_EQ(other[0x14A].GetSprites()[0].id(), 0x41);
  ctx_.rooms = &rooms_;
  ASSERT_EQ(replace(), RawResult::kHeld);
  handler_.SetGuardEditing(true);  // Rebind to another tagged project.
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  ASSERT_EQ(replace(), RawResult::kHeld);
  handler_.SetGuardEditing(false);
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(sprites[0].id(), 0x41);
  EXPECT_EQ(sprites[1].key_drop(), 1);
  EXPECT_EQ(replace(), RawResult::kApplied);
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(SpriteInteractionHandlerTest, InspectorRejectsOverlordWithKey) {
  ASSERT_NO_FATAL_FAILURE(EnableEastWing());
  ctx_.current_room_id = 0x14A;
  auto& sprites = rooms_[0x14A].GetSprites();
  sprites.emplace_back(9, 4, 6, 0, 0);
  sprites.emplace_back(10, 8, 9, 1, 0);
  sprites.emplace_back(0x41, 16, 20, 0, 0);
  handler_.SetGuardEditing(true);
  handler_.SelectSprite(1);
  for (int key : {1, 2}) {
    sprites[1].set_key_drop(key);
    for (int subtype : {7, 15, 23, 31}) {
      EXPECT_EQ(handler_.EditSpriteGuarded(1, 10, 8, 9, subtype, 0, key),
                RawResult::kRejected);
      EXPECT_FALSE(handler_.guard_edit_hold());
      EXPECT_EQ(sprites[0].key_drop(), 0);
      EXPECT_EQ(sprites[1].key_drop(), key);
      EXPECT_EQ(sprites[1].subtype(), 1);
      EXPECT_EQ(mutation_count_, 0);
    }
  }
}

TEST_F(SpriteInteractionHandlerTest,
       InspectorOverlordWarnsAboutFollowingPatrol) {
  ASSERT_NO_FATAL_FAILURE(EnableEastWing());
  ctx_.current_room_id = 0x14A;
  auto& sprites = rooms_[0x14A].GetSprites();
  sprites.emplace_back(0x0A, 8, 9, 0, 0);
  sprites.emplace_back(0x41, 16, 20, 0, 0);
  handler_.SetGuardEditing(true);
  handler_.SelectSprite(0);
  // A non-guard subtype edit that leaves slot parity unchanged stays direct.
  ASSERT_EQ(handler_.EditSpriteGuarded(0, 0x0A, 8, 9, 1, 0, 0),
            RawResult::kApplied);
  ASSERT_EQ(handler_.EditSpriteGuarded(0, 0x0A, 8, 9, 7, 0, 0),
            RawResult::kHeld);
  ASSERT_TRUE(handler_.guard_edit_hold());
  ASSERT_EQ(handler_.guard_edit_hold()->lines.size(), 1u);
  EXPECT_EQ(handler_.guard_edit_hold()->lines.front(),
            "Guard at (16, 20): East-west patrol, facing west -> "
            "East-west patrol, facing east");
  EXPECT_EQ(sprites[0].subtype(), 1);
  EXPECT_EQ(mutation_count_, 1);
  handler_.CancelGuardEdit();
  EXPECT_FALSE(handler_.guard_edit_hold());
  EXPECT_EQ(sprites[0].subtype(), 1);
}

TEST_F(SpriteInteractionHandlerTest, InspectorGuardMoveAndRejectedSpanEdit) {
  ctx_.current_room_id = 0x64;
  auto& sprites = rooms_[0x64].GetSprites();
  sprites.emplace_back(0x41, 15, 6, 0, 0);
  handler_.SetGuardEditing(true);
  handler_.SelectSprite(0);
  ASSERT_EQ(handler_.EditSpriteGuarded(0, 0x41, 14, 8, 0, 1, 1),
            RawResult::kApplied);
  ASSERT_EQ(sprites[0].subtype(), 0x11);
  ASSERT_EQ(handler_.EditSpriteGuarded(0, 0x41, 13, 9, 0x11, 1, 1),
            RawResult::kApplied);
  EXPECT_FALSE(handler_.guard_edit_hold());
  ASSERT_EQ(handler_.EditSpriteGuarded(0, 0x41, 13, 9, 0x13, 1, 1),
            RawResult::kHeld);
  handler_.SetSpriteMutationPreflight([](int, const auto&) {
    return absl::FailedPreconditionError("Room changed");
  });
  EXPECT_FALSE(handler_.ConfirmGuardEdit());
  EXPECT_FALSE(handler_.guard_edit_hold());
  EXPECT_FALSE(handler_.mutation_status().ok());
  EXPECT_EQ(mutation_count_, 2);
  EXPECT_EQ(sprites[0].subtype(), 0x11);
  EXPECT_EQ(sprites[0].layer(), 1);
  EXPECT_EQ(sprites[0].key_drop(), 1);
}

TEST(DungeonSpriteVariantsTest, FiltersConflictsAndForeignWorlds) {
  zelda3::SpriteDirectoryEntry entry;
  auto add = [&](int subtype, const char* scope, const char* label) {
    zelda3::SpriteDirectoryVariant option;
    option.subtype = subtype;
    option.world_scope = scope;
    option.label = label;
    entry.variants.push_back(option);
  };
  add(11, "UW", "Turnstile");
  add(11, "OW", "Outdoor");
  add(31, "Any", "Alternate");
  add(7, "UW", "First");
  add(7, "UW", "Second");
  add(6, "OW", "Wrong world");
  add(8, "UW", "");
  add(32, "UW", "Outside field");
  DungeonSpriteVariants variants(&entry);
  ASSERT_NE(variants.Find(11), nullptr);
  EXPECT_EQ(variants.Find(11)->label, "Turnstile");
  ASSERT_NE(variants.Find(31), nullptr);
  EXPECT_EQ(variants.Find(31)->label, "Alternate");
  for (int type : {-1, 6, 7, 8, 32})
    EXPECT_EQ(variants.Find(type), nullptr);
  EXPECT_EQ(DungeonSpriteVariants(nullptr).Find(11), nullptr);
}

TEST_F(SpriteInteractionHandlerTest,
       RepeatKeepsVariantAndLayerUntilBrushChange) {
  handler_.SetSpriteId(0x66, 11, 1);
  handler_.BeginPlacement();
  ASSERT_TRUE(handler_.HandleClick(80, 80));
  ASSERT_TRUE(handler_.HandleClick(128, 144));
  ASSERT_EQ(rooms_[0].GetSprites().size(), 2u);
  for (const auto& sprite : rooms_[0].GetSprites()) {
    EXPECT_EQ(sprite.subtype(), 11);
    EXPECT_EQ(sprite.layer(), 1);
  }
  handler_.SetSpriteId(0x42);
  handler_.BeginPlacement();
  ASSERT_TRUE(handler_.HandleClick(176, 192));
  ASSERT_EQ(rooms_[0].GetSprites().size(), 3u);
  EXPECT_EQ(rooms_[0].GetSprites().back().subtype(), 0);
  EXPECT_EQ(rooms_[0].GetSprites().back().layer(), 0);
}

TEST_F(SpriteInteractionHandlerTest, PlacementSucceedsUnderLimit) {
  handler_.SetSpriteId(0x42);
  handler_.BeginPlacement();
  EXPECT_TRUE(handler_.IsPlacementActive());

  handler_.HandleClick(80, 80);

  EXPECT_FALSE(handler_.was_placement_blocked());
  EXPECT_EQ(rooms_[0].GetSprites().size(), 1);
}

TEST_F(SpriteInteractionHandlerTest,
       PlacementOutsideRoomDoesNotMutateOrAppend) {
  handler_.SetSpriteId(0x42);
  handler_.BeginPlacement();

  EXPECT_TRUE(handler_.HandleClick(-1, 80));
  EXPECT_TRUE(handler_.HandleClick(dungeon_coords::kRoomPixelWidth, 80));

  EXPECT_TRUE(rooms_[0].GetSprites().empty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(SpriteInteractionHandlerTest,
       PlacementAndHitTestingStayStableAcrossZoomAndPan) {
  constexpr std::array<float, 3> kScales = {0.5f, 1.0f, 2.0f};
  constexpr std::array<ImVec2, 2> kScrolling = {ImVec2(48.0f, 24.0f),
                                                ImVec2(-56.0f, -32.0f)};
  constexpr ImVec2 kPlacementRoomPixel(80.0f, 96.0f);
  constexpr ImVec2 kHitRoomPixel(88.0f, 104.0f);

  for (const ImVec2 scrolling : kScrolling) {
    for (const float scale : kScales) {
      rooms_[0].GetSprites().clear();
      canvas_->set_scrolling(scrolling);
      canvas_->set_global_scale(scale);
      const DungeonCanvasTransform transform = handler_.GetCanvasTransform();

      handler_.SetSpriteId(0x42);
      handler_.BeginPlacement();
      const auto [placement_x, placement_y] =
          transform.ScreenToRoomPixelCoordinates(
              transform.RoomPixelsToScreen(kPlacementRoomPixel));
      ASSERT_TRUE(handler_.HandleClick(placement_x, placement_y));
      handler_.CancelPlacement();

      ASSERT_EQ(rooms_[0].GetSprites().size(), 1u)
          << "scale=" << scale << ", scroll=" << scrolling.x << ","
          << scrolling.y;
      EXPECT_EQ(rooms_[0].GetSprites()[0].x(), 5);
      EXPECT_EQ(rooms_[0].GetSprites()[0].y(), 6);

      const auto [hit_x, hit_y] = transform.ScreenToRoomPixelCoordinates(
          transform.RoomPixelsToScreen(kHitRoomPixel));
      const auto hit = handler_.GetEntityAtPosition(hit_x, hit_y);
      ASSERT_TRUE(hit.has_value())
          << "scale=" << scale << ", scroll=" << scrolling.x << ","
          << scrolling.y;
      EXPECT_EQ(*hit, 0u);
    }
  }
}

TEST_F(SpriteInteractionHandlerTest, PlacementBlocksAtSpriteLimit) {
  constexpr int kMaxSprites = 64;
  AddSprites(kMaxSprites);
  ASSERT_EQ(rooms_[0].GetSprites().size(), static_cast<size_t>(kMaxSprites));

  handler_.SetSpriteId(0xFF);
  handler_.BeginPlacement();
  handler_.HandleClick(80, 80);

  EXPECT_TRUE(handler_.was_placement_blocked());
  EXPECT_EQ(handler_.placement_block_reason(),
            SpriteInteractionHandler::PlacementBlockReason::kSpriteLimit);
  EXPECT_EQ(rooms_[0].GetSprites().size(), static_cast<size_t>(kMaxSprites));
}

TEST_F(SpriteInteractionHandlerTest, ClearPlacementBlocked) {
  AddSprites(64);
  handler_.SetSpriteId(0xFF);
  handler_.BeginPlacement();
  handler_.HandleClick(80, 80);

  EXPECT_TRUE(handler_.was_placement_blocked());
  handler_.clear_placement_blocked();
  EXPECT_FALSE(handler_.was_placement_blocked());
  EXPECT_EQ(handler_.placement_block_reason(),
            SpriteInteractionHandler::PlacementBlockReason::kNone);
}

TEST_F(SpriteInteractionHandlerTest, PlacementUnderLimitDoesNotBlock) {
  AddSprites(63);  // One below limit
  handler_.SetSpriteId(0x01);
  handler_.BeginPlacement();
  handler_.HandleClick(80, 80);

  EXPECT_FALSE(handler_.was_placement_blocked());
  EXPECT_EQ(rooms_[0].GetSprites().size(), 64u);
}

TEST_F(SpriteInteractionHandlerTest, PlacementModeLifecycle) {
  EXPECT_FALSE(handler_.IsPlacementActive());
  handler_.BeginPlacement();
  EXPECT_TRUE(handler_.IsPlacementActive());
  handler_.CancelPlacement();
  EXPECT_FALSE(handler_.IsPlacementActive());
}

TEST_F(SpriteInteractionHandlerTest, GhostCapacityStateIsNormalBelowLastSlot) {
  AddSprites(62);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            SpriteInteractionHandler::GhostCapacityState::kNormal);
}

TEST_F(SpriteInteractionHandlerTest,
       GhostCapacityStateWarnsOnLastAvailableSlot) {
  AddSprites(63);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            SpriteInteractionHandler::GhostCapacityState::kNearLimit);
}

TEST_F(SpriteInteractionHandlerTest, GhostCapacityStateBlocksWhenRoomIsFull) {
  AddSprites(64);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            SpriteInteractionHandler::GhostCapacityState::kAtLimit);
}

TEST_F(SpriteInteractionHandlerTest,
       DeleteAllClearsSpritesAndFiresMutationCallbacks) {
  AddSprites(3);
  handler_.SelectSprite(1);

  const int mutations_before = mutation_count_;
  const int invalidations_before = invalidate_count_;

  handler_.DeleteAll();

  EXPECT_TRUE(rooms_[0].GetSprites().empty());
  EXPECT_FALSE(handler_.HasSelection());
  EXPECT_EQ(mutation_count_, mutations_before + 1);
  EXPECT_EQ(invalidate_count_, invalidations_before + 1);
}

TEST_F(SpriteInteractionHandlerTest,
       ExtremeNudgeCoordinatesClampWithoutSignedOverflow) {
  AddSprites(2);
  handler_.SelectSprite(1);

  EXPECT_TRUE(handler_.NudgeSelected(std::numeric_limits<int>::max(),
                                     std::numeric_limits<int>::max()));
  EXPECT_EQ(rooms_[0].GetSprites()[1].x(), dungeon_coords::kSpriteGridMax);
  EXPECT_EQ(rooms_[0].GetSprites()[1].y(), dungeon_coords::kSpriteGridMax);

  EXPECT_TRUE(handler_.NudgeSelected(std::numeric_limits<int>::min(),
                                     std::numeric_limits<int>::min()));
  EXPECT_EQ(rooms_[0].GetSprites()[1].x(), 0);
  EXPECT_EQ(rooms_[0].GetSprites()[1].y(), 0);
  EXPECT_EQ(mutation_count_, 2);
  EXPECT_EQ(invalidate_count_, 2);
}

TEST_F(SpriteInteractionHandlerTest,
       EvaluateRoomSpriteLoadDetectsMissingSheetAndSatisfiedSheet) {
  std::vector<uint8_t> rom_bytes(0x20000, 0);
  // Dungeon effective spr_gfx = room_spriteset + 0x40.
  // Room spriteset 0x05 -> effective 0x45 -> slot 3 raw byte 0x1C (global 0x8F).
  // Room spriteset 0x06 -> effective 0x46 -> slot 3 raw byte 0x52 (global 0xC5).
  rom_bytes[zelda3::kSpriteBlocksetTablePc + 0x45 * 4 + 3] = 0x1C;
  rom_bytes[zelda3::kSpriteBlocksetTablePc + 0x46 * 4 + 3] = 0x52;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  const char* kCatalogJson = R"json({
    "schema": "oracle.sprite_requirements.v1",
    "sprites": [
      {
        "id": "0x42",
        "name": "TestGuard",
        "kind": "static_sheet",
        "scope": "both",
        "slot": 3,
        "allowed_sheets": ["0xC5"],
        "overrides": [
          {
            "when": {"scope": "dungeon", "context_ids": [1]},
            "exempt": true,
            "note": "Test room override"
          }
        ]
      }
    ]
  })json";
  auto catalog_or = zelda3::SpriteRequirementsCatalog::ParseJson(kCatalogJson);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();

  ctx_.rom = &rom;
  ctx_.sprite_requirements = &(*catalog_or);
  rooms_[0].SetSpriteset(0x05);

  const auto missing = handler_.EvaluateRoomSpriteLoad(0x42);
  ASSERT_TRUE(missing.has_value());
  EXPECT_EQ(missing->status, zelda3::SpriteLoadStatus::kMissingSheet);
  EXPECT_EQ(missing->diagnostic_code, "SPR-GFX-001");
  EXPECT_EQ(missing->actual_primary_sheet, 0x8F);

  // Live in-memory room spriteset edit immediately satisfies the sprite sheet.
  rooms_[0].SetSpriteset(0x06);
  const auto satisfied = handler_.EvaluateRoomSpriteLoad(0x42);
  ASSERT_TRUE(satisfied.has_value());
  EXPECT_EQ(satisfied->status, zelda3::SpriteLoadStatus::kSatisfied);

  // Overlords (>= 0xF3) are excluded from sheet warnings.
  EXPECT_FALSE(handler_.EvaluateRoomSpriteLoad(0xF3).has_value());

  // Contextual room override marks sprite exempt even with mismatched spriteset.
  rooms_[1].SetSpriteset(0x05);
  ctx_.current_room_id = 1;
  const auto exempt = handler_.EvaluateRoomSpriteLoad(0x42);
  ASSERT_TRUE(exempt.has_value());
  EXPECT_EQ(exempt->status, zelda3::SpriteLoadStatus::kExemptOverride);
}

TEST_F(SpriteInteractionHandlerTest,
       PlaceSpriteWithMissingSheetWarnsWithoutBlockingOrBreakingUndo) {
  std::vector<uint8_t> rom_bytes(0x20000, 0);
  rom_bytes[zelda3::kSpriteBlocksetTablePc + 0x45 * 4 + 3] = 0x1C;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  const char* kCatalogJson = R"json({
    "schema": "oracle.sprite_requirements.v1",
    "sprites": [
      {
        "id": "0x42",
        "name": "TestGuard",
        "kind": "static_sheet",
        "scope": "both",
        "slot": 3,
        "allowed_sheets": ["0xC5"]
      }
    ]
  })json";
  auto catalog_or = zelda3::SpriteRequirementsCatalog::ParseJson(kCatalogJson);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();

  std::vector<std::vector<zelda3::Sprite>> undo_stack;
  ctx_.rom = &rom;
  ctx_.sprite_requirements = &(*catalog_or);
  ctx_.on_mutation = [&]() {
    mutation_count_++;
    undo_stack.push_back(rooms_[0].GetSprites());
  };
  rooms_[0].SetSpriteset(0x05);

  const auto pre_eval = handler_.EvaluateRoomSpriteLoad(0x42);
  ASSERT_TRUE(pre_eval.has_value());
  EXPECT_EQ(pre_eval->status, zelda3::SpriteLoadStatus::kMissingSheet);

  // Placement must still succeed (warn, never block) and push Undo snapshot.
  handler_.SetSpriteId(0x42);
  handler_.BeginPlacement();
  ASSERT_TRUE(handler_.HandleClick(80, 96));

  EXPECT_FALSE(handler_.was_placement_blocked());
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  ASSERT_EQ(rooms_[0].GetSprites().size(), 1u);
  EXPECT_EQ(rooms_[0].GetSprites()[0].id(), 0x42);

  // Undo restores the prior empty sprite list cleanly.
  ASSERT_EQ(undo_stack.size(), 1u);
  rooms_[0].GetSprites() = undo_stack.back();
  EXPECT_TRUE(rooms_[0].GetSprites().empty());

  // Direct AddSpriteAt also succeeds without blocking.
  const auto add_status = handler_.AddSpriteAt(0x42, 6, 7);
  EXPECT_TRUE(add_status.ok()) << add_status;
  ASSERT_EQ(rooms_[0].GetSprites().size(), 1u);
  EXPECT_EQ(rooms_[0].GetSprites()[0].x(), 6);
  EXPECT_EQ(rooms_[0].GetSprites()[0].y(), 7);
}

class SpriteMoveFeedbackTest : public SpriteInteractionHandlerTest,
                               public ::testing::WithParamInterface<bool> {};

TEST_P(SpriteMoveFeedbackTest, ReservedMoveReportsOnceAndValidMoveCanRetry) {
  auto& room = rooms_[0];
  room.GetSprites().emplace_back(0x42, 5, 30, 24, 1);
  room.GetSprites()[0].set_key_drop(2);
  handler_.SelectSprite(0);
  room.ClearSaveDirtyState();
  room.MarkPotItemsDirty();  // Preserve another domain's pending edit.
  const auto before = room.GetSprites()[0];
  int error_count = 0;
  absl::Status reported;
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    ++error_count;
    reported = status;
  });

  const auto move_to_y = [&](int y) {
    if (GetParam()) {
      EXPECT_TRUE(handler_.HandleClick(5 * 16, room.GetSprites()[0].y() * 16));
      handler_.HandleDrag(ImVec2(5 * 16, y * 16), ImVec2(0, 0));
      handler_.HandleRelease();
    } else {
      const bool moved =
          handler_.NudgeSelected(0, y - room.GetSprites()[0].y());
      EXPECT_EQ(moved, y != 31);
    }
  };

  // Lower-layer subtype 24 at Y31 would encode FF, the stream terminator.
  move_to_y(31);

  EXPECT_EQ(handler_.mutation_status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(error_count, 1);
  EXPECT_EQ(reported, handler_.mutation_status());
  EXPECT_NE(std::string(reported.message()).find("end of the sprite list"),
            std::string::npos);
  ASSERT_EQ(room.GetSprites().size(), 1u);
  const auto& rejected = room.GetSprites()[0];
  EXPECT_EQ(rejected.id(), before.id());
  EXPECT_EQ(rejected.x(), before.x());
  EXPECT_EQ(rejected.y(), before.y());
  EXPECT_EQ(rejected.subtype(), before.subtype());
  EXPECT_EQ(rejected.layer(), before.layer());
  EXPECT_EQ(rejected.key_drop(), before.key_drop());
  EXPECT_EQ(rejected.deleted(), before.deleted());
  EXPECT_EQ(handler_.GetSelectedIndex(), 0u);
  EXPECT_FALSE(room.sprites_dirty());
  EXPECT_TRUE(room.pot_items_dirty());
  // on_mutation is the editor's before-snapshot/Undo notification.
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  handler_.HandleRelease();
  EXPECT_EQ(error_count,
            1);  // Releasing again must not report the refusal twice.

  move_to_y(29);

  EXPECT_TRUE(handler_.mutation_status().ok());
  EXPECT_EQ(error_count, 1);
  EXPECT_EQ(room.GetSprites()[0].y(), 29);
  EXPECT_EQ(room.GetSprites()[0].subtype(), 24);
  EXPECT_EQ(room.GetSprites()[0].layer(), 1);
  EXPECT_EQ(room.GetSprites()[0].key_drop(), 2);
  EXPECT_TRUE(room.sprites_dirty());
  EXPECT_TRUE(room.pot_items_dirty());
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
}

INSTANTIATE_TEST_SUITE_P(DragAndNudge, SpriteMoveFeedbackTest,
                         ::testing::Values(false, true));

// ============================================================================
// Door Interaction Handler Tests
// ============================================================================

class DoorInteractionHandlerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::CreateContext();
    ImGui::GetIO().DisplaySize = ImVec2(1024, 768);

    canvas_ = std::make_unique<gui::Canvas>("TestCanvas", ImVec2(512, 512),
                                            gui::CanvasGridSize::k16x16);

    ctx_.rooms = &rooms_;
    ctx_.current_room_id = 0;
    ctx_.canvas = canvas_.get();
    ctx_.on_mutation = [this]() {
      mutation_count_++;
    };
    ctx_.on_invalidate_cache = [this]() {
      invalidate_count_++;
    };
    ctx_.on_entity_changed = [this]() {
      entity_changed_count_++;
    };

    handler_.SetContext(&ctx_);
  }

  void TearDown() override {
    canvas_.reset();
    ImGui::DestroyContext();
  }

  void AddDoors(int count) {
    for (int i = 0; i < count; ++i) {
      zelda3::Room::Door door;
      door.position = static_cast<uint8_t>(i % 32);
      door.type = zelda3::DoorType::NormalDoor;
      door.direction = zelda3::DoorDirection::North;
      rooms_[0].AddDoor(door);
    }
  }

  void AddLoadedDoor(int room_id, uint8_t position, zelda3::DoorType type,
                     zelda3::DoorDirection direction) {
    if (!rooms_.GetIfLoaded(room_id)) {
      rooms_[room_id] = zelda3::Room(room_id, nullptr);
      rooms_[room_id].SetLoaded(true);
    }
    const auto [byte1, byte2] =
        zelda3::DoorPositionManager::EncodeDoorBytes(position, type, direction);
    rooms_[room_id].AddDoor(zelda3::Room::Door::FromRomBytes(byte1, byte2));
  }

  std::vector<std::array<uint8_t, 5>> CaptureDoorRecords() const {
    std::vector<std::array<uint8_t, 5>> records;
    if (const auto* room = rooms_.GetIfMaterialized(0)) {
      for (const auto& door : room->GetDoors()) {
        records.push_back({door.position, static_cast<uint8_t>(door.type),
                           static_cast<uint8_t>(door.direction), door.byte1,
                           door.byte2});
      }
    }
    return records;
  }

  std::unique_ptr<gui::Canvas> canvas_;
  DungeonRoomStore rooms_;
  InteractionContext ctx_;
  DoorInteractionHandler handler_;
  int mutation_count_ = 0;
  int invalidate_count_ = 0;
  int entity_changed_count_ = 0;
};

TEST_F(DoorInteractionHandlerTest, PlacementBlocksAtDoorLimit) {
  constexpr int kMaxDoors = 16;
  AddDoors(kMaxDoors);
  ASSERT_EQ(rooms_[0].GetDoors().size(), static_cast<size_t>(kMaxDoors));

  handler_.SetDoorType(zelda3::DoorType::NormalDoor);
  handler_.BeginPlacement();

  // HandleClick calls PlaceDoorAtSnappedPosition internally.
  // Even if the position is invalid, the door limit check should fire first.
  handler_.HandleClick(80, 80);

  EXPECT_TRUE(handler_.was_placement_blocked());
  EXPECT_EQ(handler_.placement_block_reason(),
            DoorInteractionHandler::PlacementBlockReason::kDoorLimit);
  EXPECT_EQ(rooms_[0].GetDoors().size(), static_cast<size_t>(kMaxDoors));
}

TEST_F(DoorInteractionHandlerTest,
       ExitMarkerSharesFrameSlotButThirdDoorIsRejected) {
  AddLoadedDoor(0, 0, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::North);
  const auto [x, y] = zelda3::DoorPositionManager::PositionToPixelCoords(
      0, zelda3::DoorDirection::North);
  handler_.SetDoorType(zelda3::DoorType::ExitMarker);
  handler_.BeginPlacement();
  ASSERT_TRUE(handler_.HandleClick(x, y));
  ASSERT_EQ(rooms_[0].GetDoors().size(), 2u);
  handler_.SetDoorType(zelda3::DoorType::SmallKeyDoor);
  handler_.BeginPlacement();
  const auto before = mutation_count_;
  EXPECT_TRUE(handler_.HandleClick(x, y));
  EXPECT_EQ(handler_.placement_block_reason(),
            DoorInteractionHandler::PlacementBlockReason::kSlotOccupied);
  EXPECT_EQ(rooms_[0].GetDoors().size(), 2u);
  EXPECT_EQ(mutation_count_, before);
}

TEST_F(DoorInteractionHandlerTest,
       LayerSwapMarkerSharesShutterSlotButThirdDoorIsRejected) {
  AddLoadedDoor(0, 0, zelda3::DoorType::DoubleSidedShutter,
                zelda3::DoorDirection::North);
  const auto [x, y] = zelda3::DoorPositionManager::PositionToPixelCoords(
      0, zelda3::DoorDirection::North);
  handler_.SetDoorType(zelda3::DoorType::LayerSwapMarker);
  handler_.BeginPlacement();
  ASSERT_TRUE(handler_.HandleClick(x, y));
  ASSERT_EQ(rooms_[0].GetDoors().size(), 2u);
  handler_.SetDoorType(zelda3::DoorType::ExitMarker);
  handler_.BeginPlacement();
  const auto before = mutation_count_;
  EXPECT_TRUE(handler_.HandleClick(x, y));
  EXPECT_EQ(handler_.placement_block_reason(),
            DoorInteractionHandler::PlacementBlockReason::kSlotOccupied);
  EXPECT_EQ(rooms_[0].GetDoors().size(), 2u);
  EXPECT_EQ(mutation_count_, before);
}

TEST_F(DoorInteractionHandlerTest,
       OccupiedNudgeRetainsUndoAndLegacyConflictsCanBeReduced) {
  using Dir = zelda3::DoorDirection;
  using Type = zelda3::DoorType;
  AddLoadedDoor(0, 0, Type::NormalDoor, Dir::North);
  AddLoadedDoor(0, 1, Type::SmallKeyDoor, Dir::North);
  AddLoadedDoor(0, 1, Type::SmallKeyDoor, Dir::North);
  rooms_[0].ClearSaveDirtyState();
  handler_.SelectDoor(0);
  EXPECT_FALSE(handler_.NudgeSelected(1, 0));
  EXPECT_EQ(rooms_[0].GetDoors()[0].position, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_TRUE(handler_.UpdateDoor(0, Type::NormalDoor, Dir::North, 2));
  handler_.SelectDoor(2);
  handler_.DeleteSelected();
  EXPECT_EQ(rooms_[0].GetDoors().size(), 2u);
  EXPECT_EQ(mutation_count_, 2);
}

TEST_F(DoorInteractionHandlerTest, ClearPlacementBlocked) {
  AddDoors(16);
  handler_.SetDoorType(zelda3::DoorType::NormalDoor);
  handler_.BeginPlacement();
  handler_.HandleClick(80, 80);

  EXPECT_TRUE(handler_.was_placement_blocked());
  handler_.clear_placement_blocked();
  EXPECT_FALSE(handler_.was_placement_blocked());
  EXPECT_EQ(handler_.placement_block_reason(),
            DoorInteractionHandler::PlacementBlockReason::kNone);
}

TEST_F(DoorInteractionHandlerTest, PlacementModeLifecycle) {
  EXPECT_FALSE(handler_.IsPlacementActive());
  handler_.BeginPlacement();
  EXPECT_TRUE(handler_.IsPlacementActive());
  handler_.CancelPlacement();
  EXPECT_FALSE(handler_.IsPlacementActive());
}

TEST_F(DoorInteractionHandlerTest, PlacementOutsideRoomDoesNotMutateOrAppend) {
  handler_.SetDoorType(zelda3::DoorType::NormalDoor);
  handler_.BeginPlacement();

  EXPECT_TRUE(handler_.HandleClick(-1, 16));
  EXPECT_TRUE(handler_.HandleClick(dungeon_coords::kRoomPixelWidth, 16));

  EXPECT_TRUE(rooms_[0].GetDoors().empty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(DoorInteractionHandlerTest, GhostCapacityStateIsNormalBelowLastSlot) {
  AddDoors(14);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            DoorInteractionHandler::GhostCapacityState::kNormal);
}

TEST_F(DoorInteractionHandlerTest, GhostCapacityStateWarnsOnLastAvailableSlot) {
  AddDoors(15);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            DoorInteractionHandler::GhostCapacityState::kNearLimit);
}

TEST_F(DoorInteractionHandlerTest, GhostCapacityStateBlocksWhenRoomIsFull) {
  AddDoors(16);

  EXPECT_EQ(handler_.GetPlacementGhostCapacityState(),
            DoorInteractionHandler::GhostCapacityState::kAtLimit);
}

TEST_F(DoorInteractionHandlerTest, PlacementBlocksAtInvalidPosition) {
  // Clicking in the middle of the canvas (far from any wall) under the door
  // limit should set kInvalidPosition — not kDoorLimit.
  ASSERT_LT(rooms_[0].GetDoors().size(), 16u);

  handler_.SetDoorType(zelda3::DoorType::NormalDoor);
  handler_.BeginPlacement();
  // (200, 200) is roughly the center of a 512x512 canvas — not a wall
  handler_.HandleClick(200, 200);

  EXPECT_TRUE(handler_.was_placement_blocked());
  EXPECT_EQ(handler_.placement_block_reason(),
            DoorInteractionHandler::PlacementBlockReason::kInvalidPosition);
  EXPECT_EQ(rooms_[0].GetDoors().size(), 0u);
}

TEST_F(DoorInteractionHandlerTest,
       MutateDoorTypeReencodesBytesAndFiresMutationCallbacks) {
  zelda3::Room::Door door;
  door.position = 0x08;
  door.type = zelda3::DoorType::NormalDoor;
  door.direction = zelda3::DoorDirection::North;
  rooms_[0].AddDoor(door);
  rooms_[0].ClearObjectStreamDirty();
  ASSERT_FALSE(rooms_[0].object_stream_dirty());

  const int mutations_before = mutation_count_;
  const int invalidations_before = invalidate_count_;

  const bool changed =
      handler_.MutateDoorType(0, zelda3::DoorType::CurtainDoor);
  EXPECT_TRUE(changed);

  const auto& updated = rooms_[0].GetDoors()[0];
  EXPECT_EQ(updated.type, zelda3::DoorType::CurtainDoor);
  EXPECT_EQ(updated.position, 0x08);
  EXPECT_EQ(updated.direction, zelda3::DoorDirection::North);

  zelda3::Room::Door expected;
  expected.position = 0x08;
  expected.type = zelda3::DoorType::CurtainDoor;
  expected.direction = zelda3::DoorDirection::North;
  const auto [expected_b1, expected_b2] = expected.EncodeBytes();
  EXPECT_EQ(updated.byte1, expected_b1);
  EXPECT_EQ(updated.byte2, expected_b2);

  EXPECT_EQ(mutation_count_, mutations_before + 1);
  EXPECT_EQ(invalidate_count_, invalidations_before + 1);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

TEST_F(DoorInteractionHandlerTest, MutateDoorTypeNoOpWhenTypeUnchanged) {
  zelda3::Room::Door door;
  door.position = 0x04;
  door.type = zelda3::DoorType::SmallKeyDoor;
  door.direction = zelda3::DoorDirection::East;
  rooms_[0].AddDoor(door);
  rooms_[0].ClearObjectStreamDirty();

  const int mutations_before = mutation_count_;
  const int invalidations_before = invalidate_count_;

  EXPECT_FALSE(handler_.MutateDoorType(0, zelda3::DoorType::SmallKeyDoor));
  EXPECT_EQ(mutation_count_, mutations_before);
  EXPECT_EQ(invalidate_count_, invalidations_before);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(DoorInteractionHandlerTest, MutateDoorTypeRejectsOutOfRangeIndex) {
  AddDoors(1);
  EXPECT_FALSE(handler_.MutateDoorType(5, zelda3::DoorType::CurtainDoor));
  EXPECT_EQ(rooms_[0].GetDoors()[0].type, zelda3::DoorType::NormalDoor);
}

TEST_F(DoorInteractionHandlerTest,
       MutateDoorTypeRejectsOddAndOutOfRangeRawValuesWithoutSideEffects) {
  zelda3::Room::Door door;
  door.position = 0x08;
  door.type = zelda3::DoorType::NormalDoor;
  door.direction = zelda3::DoorDirection::North;
  const auto [byte1, byte2] = door.EncodeBytes();
  door.byte1 = byte1;
  door.byte2 = byte2;
  rooms_[0].AddDoor(door);
  rooms_[0].ClearObjectStreamDirty();

  for (const uint8_t raw_type : {uint8_t{0x01}, uint8_t{0x68}}) {
    EXPECT_FALSE(
        handler_.MutateDoorType(0, static_cast<zelda3::DoorType>(raw_type)));
    const auto& unchanged = rooms_[0].GetDoors()[0];
    EXPECT_EQ(unchanged.type, zelda3::DoorType::NormalDoor);
    EXPECT_EQ(unchanged.byte1, byte1);
    EXPECT_EQ(unchanged.byte2, byte2);
    EXPECT_FALSE(rooms_[0].object_stream_dirty());
    EXPECT_EQ(mutation_count_, 0);
    EXPECT_EQ(invalidate_count_, 0);
    EXPECT_EQ(entity_changed_count_, 0);
  }
}

TEST_F(DoorInteractionHandlerTest,
       SetAllDoorsTypeChangesEveryDoorInOneMutation) {
  AddDoors(3);
  rooms_[0].ClearObjectStreamDirty();

  const auto result = handler_.SetAllDoorsType(zelda3::DoorType::CurtainDoor);
  ASSERT_TRUE(result.status.ok()) << result.status;
  EXPECT_EQ(result.changed, 3u);
  EXPECT_EQ(result.unchanged, 0u);
  EXPECT_EQ(mutation_count_, 1);  // one undo step for the whole batch
  EXPECT_TRUE(rooms_[0].object_stream_dirty());

  for (const auto& door : rooms_[0].GetDoors()) {
    EXPECT_EQ(door.type, zelda3::DoorType::CurtainDoor);
    const auto [b1, b2] = door.EncodeBytes();
    EXPECT_EQ(door.byte1, b1);
    EXPECT_EQ(door.byte2, b2);
  }
}

TEST_F(DoorInteractionHandlerTest,
       SetDoorsTypeCountsUnchangedAndIgnoresDuplicatesAndOutOfRange) {
  AddDoors(3);
  ASSERT_TRUE(handler_.MutateDoorType(1, zelda3::DoorType::CurtainDoor));
  mutation_count_ = 0;

  const auto result =
      handler_.SetDoorsType({0, 1, 0, 1, 99}, zelda3::DoorType::CurtainDoor);
  ASSERT_TRUE(result.status.ok()) << result.status;
  EXPECT_EQ(result.changed, 1u);
  EXPECT_EQ(result.unchanged, 1u);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(rooms_[0].GetDoors()[0].type, zelda3::DoorType::CurtainDoor);
  EXPECT_EQ(rooms_[0].GetDoors()[2].type, zelda3::DoorType::NormalDoor);
}

TEST_F(DoorInteractionHandlerTest, SetAllDoorsTypeNoOpWhenAllAlreadyMatch) {
  AddDoors(2);
  rooms_[0].ClearObjectStreamDirty();

  const auto result = handler_.SetAllDoorsType(zelda3::DoorType::NormalDoor);
  ASSERT_TRUE(result.status.ok()) << result.status;
  EXPECT_EQ(result.changed, 0u);
  EXPECT_EQ(result.unchanged, 2u);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
}

TEST_F(DoorInteractionHandlerTest, SetDoorsTypeRejectsInvalidRawType) {
  AddDoors(2);
  rooms_[0].ClearObjectStreamDirty();

  const auto result =
      handler_.SetAllDoorsType(static_cast<zelda3::DoorType>(0x01));
  EXPECT_FALSE(result.status.ok());
  EXPECT_EQ(result.changed, 0u);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  for (const auto& door : rooms_[0].GetDoors()) {
    EXPECT_EQ(door.type, zelda3::DoorType::NormalDoor);
  }
}

TEST_F(DoorInteractionHandlerTest,
       HitTestingUsesNorthCurtainDoorEditorFootprint) {
  zelda3::Room::Door door;
  door.position = 0;
  door.type = zelda3::DoorType::CurtainDoor;
  door.direction = zelda3::DoorDirection::North;
  rooms_[0].AddDoor(door);

  const auto [door_x, door_y, door_w, door_h] =
      rooms_[0].GetDoors()[0].GetEditorBounds();
  ASSERT_EQ(door_w, 32);
  ASSERT_EQ(door_h, 32);

  const int hit_x = door_x + (door_w / 2);
  const int hit_y = door_y + door_h - 4;
  const auto hit = handler_.GetEntityAtPosition(hit_x, hit_y);
  ASSERT_TRUE(hit.has_value());
  EXPECT_EQ(*hit, 0u);
}

TEST_F(DoorInteractionHandlerTest,
       HitTestingUsesSouthFancyExitOffsetAndFullFootprint) {
  zelda3::Room::Door door;
  door.position = 8;
  door.type = zelda3::DoorType::FancyDungeonExit;
  door.direction = zelda3::DoorDirection::South;
  rooms_[0].AddDoor(door);

  EXPECT_EQ(handler_.GetEntityAtPosition(348, 436), 0u);
  EXPECT_FALSE(handler_.GetEntityAtPosition(343, 436).has_value());
  EXPECT_FALSE(handler_.GetEntityAtPosition(348, 431).has_value());
}

TEST_F(DoorInteractionHandlerTest, HitTestingUsesSouthFourByFourExitFootprint) {
  zelda3::Room::Door door;
  door.position = 8;
  door.type = zelda3::DoorType::ExitLower;
  door.direction = zelda3::DoorDirection::South;
  rooms_[0].AddDoor(door);

  EXPECT_EQ(handler_.GetEntityAtPosition(372, 468), 0u);
  EXPECT_FALSE(handler_.GetEntityAtPosition(372, 463).has_value());
}

TEST_F(DoorInteractionHandlerTest,
       DragReleaseMovesDoorAndMarksObjectStreamDirty) {
  zelda3::Room::Door door;
  door.position = 0;
  door.type = zelda3::DoorType::NormalDoor;
  door.direction = zelda3::DoorDirection::North;
  auto [byte1, byte2] = door.EncodeBytes();
  door.byte1 = byte1;
  door.byte2 = byte2;
  rooms_[0].AddDoor(door);
  rooms_[0].ClearObjectStreamDirty();

  const auto [door_x, door_y, door_w, door_h] =
      rooms_[0].GetDoors()[0].GetEditorBounds();
  const auto [source_anchor_x, source_anchor_y] =
      rooms_[0].GetDoors()[0].GetPixelCoords();
  const int grab_x = door_x + door_w / 2;
  const int grab_y = door_y + door_h / 2;
  ASSERT_TRUE(handler_.HandleClick(grab_x, grab_y));

  const auto [target_anchor_x, target_anchor_y] =
      zelda3::DoorPositionManager::PositionToPixelCoords(
          /*position=*/1, zelda3::DoorDirection::North);
  handler_.HandleDrag(
      ImVec2(static_cast<float>(target_anchor_x + grab_x - source_anchor_x),
             static_cast<float>(target_anchor_y + grab_y - source_anchor_y)),
      ImVec2(0.0f, 0.0f));
  handler_.HandleRelease();

  const auto& moved = rooms_[0].GetDoors()[0];
  EXPECT_EQ(moved.position, 1);
  EXPECT_EQ(moved.direction, zelda3::DoorDirection::North);
  const auto [expected_b1, expected_b2] = moved.EncodeBytes();
  EXPECT_EQ(moved.byte1, expected_b1);
  EXPECT_EQ(moved.byte2, expected_b2);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
}

TEST_F(DoorInteractionHandlerTest,
       DraggingSouthFancyExitFromExpandedTopRowsPreservesAnchorOffset) {
  zelda3::Room::Door door;
  door.position = 8;
  door.type = zelda3::DoorType::FancyDungeonExit;
  door.direction = zelda3::DoorDirection::South;
  auto [byte1, byte2] = door.EncodeBytes();
  door.byte1 = byte1;
  door.byte2 = byte2;
  rooms_[0].AddDoor(door);
  rooms_[0].ClearObjectStreamDirty();

  const auto [door_x, door_y, door_w, door_h] =
      rooms_[0].GetDoors()[0].GetEditorBounds();
  const auto [source_anchor_x, source_anchor_y] =
      rooms_[0].GetDoors()[0].GetPixelCoords();
  ASSERT_EQ(door_w, 80);
  ASSERT_EQ(door_h, 64);

  // Grab the expanded art four pixels from its top-left corner. This point is
  // above the South wall-classification threshold and used to produce no move.
  const int grab_x = door_x + 4;
  const int grab_y = door_y + 4;
  ASSERT_LT(grab_y, (zelda3::DoorPositionManager::kRoomHeightTiles -
                     zelda3::DoorPositionManager::kWallDetectionThreshold) *
                        zelda3::DoorPositionManager::kTileSize);
  ASSERT_TRUE(handler_.HandleClick(grab_x, grab_y));

  const auto [target_anchor_x, target_anchor_y] =
      zelda3::DoorPositionManager::PositionToPixelCoords(
          /*position=*/7, zelda3::DoorDirection::South);
  const int grab_offset_x = grab_x - source_anchor_x;
  const int grab_offset_y = grab_y - source_anchor_y;
  handler_.HandleDrag(
      ImVec2(static_cast<float>(target_anchor_x + grab_offset_x),
             static_cast<float>(target_anchor_y + grab_offset_y)),
      ImVec2(0.0f, 0.0f));
  handler_.HandleRelease();

  const auto& moved = rooms_[0].GetDoors()[0];
  EXPECT_EQ(moved.position, 7);
  EXPECT_EQ(moved.direction, zelda3::DoorDirection::South);
  const auto [expected_b1, expected_b2] = moved.EncodeBytes();
  EXPECT_EQ(moved.byte1, expected_b1);
  EXPECT_EQ(moved.byte2, expected_b2);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
}

TEST_F(DoorInteractionHandlerTest,
       ClickReleaseWithoutMovementDoesNotMutateOrMarkDirty) {
  zelda3::Room::Door door;
  // South positions 9-11 share moving-axis snap slots with 6-8. A plain click
  // must preserve the original ROM position instead of canonicalizing it.
  door.position = 9;
  door.type = zelda3::DoorType::NormalDoor;
  door.direction = zelda3::DoorDirection::South;
  auto [byte1, byte2] = door.EncodeBytes();
  door.byte1 = byte1;
  door.byte2 = byte2;
  rooms_[0].AddDoor(door);
  rooms_[0].ClearObjectStreamDirty();

  const auto [door_x, door_y, door_w, door_h] =
      rooms_[0].GetDoors()[0].GetEditorBounds();
  ASSERT_TRUE(handler_.HandleClick(door_x + door_w / 2, door_y + door_h / 2));

  handler_.HandleRelease();

  EXPECT_EQ(rooms_[0].GetDoors()[0].position, 9);
  EXPECT_EQ(rooms_[0].GetDoors()[0].direction, zelda3::DoorDirection::South);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(DoorInteractionHandlerTest, NudgeMarksObjectStreamDirty) {
  zelda3::Room::Door door;
  door.position = 1;
  door.type = zelda3::DoorType::NormalDoor;
  door.direction = zelda3::DoorDirection::North;
  auto [byte1, byte2] = door.EncodeBytes();
  door.byte1 = byte1;
  door.byte2 = byte2;
  rooms_[0].AddDoor(door);
  rooms_[0].ClearObjectStreamDirty();
  handler_.SelectDoor(0);

  ASSERT_TRUE(handler_.NudgeSelected(1, 0));

  EXPECT_EQ(rooms_[0].GetDoors()[0].position, 2);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
}

TEST_F(DoorInteractionHandlerTest, PairBadgeClickNavigatesToNeighborDoor) {
  ctx_.current_room_id = 0;
  AddLoadedDoor(0, 6, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::East);
  // The same raw slot faces an internal seam. It is not the return endpoint.
  AddLoadedDoor(1, 6, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::West);
  AddLoadedDoor(1, 0, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::West);

  int target_room = -1;
  std::optional<size_t> target_door;
  int target_tile_x = -1;
  int target_tile_y = -1;
  ctx_.on_door_pair_navigation = [&](int room_id,
                                     std::optional<size_t> door_index,
                                     int tile_x, int tile_y) {
    target_room = room_id;
    target_door = door_index;
    target_tile_x = tile_x;
    target_tile_y = tile_y;
  };
  handler_.SetContext(&ctx_);
  handler_.SelectDoor(0);

  const auto [door_x, door_y, door_w, door_h] =
      rooms_[0].GetDoors()[0].GetEditorBounds();
  const int badge_x = door_x + door_w + 8;
  const int badge_y = door_y + door_h / 2;

  ASSERT_TRUE(handler_.HandleOverlayClick(badge_x, badge_y));
  EXPECT_EQ(target_room, 1);
  ASSERT_TRUE(target_door.has_value());
  EXPECT_EQ(*target_door, 1u);
  const auto [expected_tile_x, expected_tile_y] =
      rooms_[1].GetDoors()[1].GetTileCoords();
  EXPECT_EQ(target_tile_x, expected_tile_x);
  EXPECT_EQ(target_tile_y, expected_tile_y);
}

TEST_F(DoorInteractionHandlerTest,
       ExitAndControlMarkersDoNotExposeReciprocalPairBadges) {
  ctx_.current_room_id = 0;

  zelda3::Room::Door neighbor_door;
  neighbor_door.position = 8;
  neighbor_door.type = zelda3::DoorType::NormalDoor;
  neighbor_door.direction = zelda3::DoorDirection::North;
  rooms_[0x10].AddDoor(neighbor_door);

  int navigation_count = 0;
  ctx_.on_door_pair_navigation = [&](int, std::optional<size_t>, int, int) {
    ++navigation_count;
  };
  handler_.SetContext(&ctx_);

  for (const auto type : {
           zelda3::DoorType::FancyDungeonExit,
           zelda3::DoorType::DungeonSwapMarker,
           zelda3::DoorType::LayerSwapMarker,
       }) {
    zelda3::Room::Door source;
    source.position = 8;
    source.type = type;
    source.direction = zelda3::DoorDirection::South;
    rooms_[0].GetDoors().clear();
    rooms_[0].AddDoor(source);
    handler_.SelectDoor(0);

    const auto [door_x, door_y, door_w, door_h] =
        rooms_[0].GetDoors()[0].GetEditorBounds();
    EXPECT_FALSE(handler_.HandleOverlayClick(door_x + 4, door_y + door_h + 4))
        << zelda3::GetDoorTypeName(type);
  }
  EXPECT_EQ(navigation_count, 0);
}

TEST_F(DoorInteractionHandlerTest, ExitFrameSuppressesNeighborBadge) {
  using Dir = zelda3::DoorDirection;
  using Type = zelda3::DoorType;
  ctx_.current_room_id = 0;
  AddLoadedDoor(0, 10, Type::NormalDoorLower, Dir::South);
  AddLoadedDoor(0, 10, Type::ExitMarker, Dir::South);
  AddLoadedDoor(0x10, 4, Type::NormalDoorLower, Dir::North);
  int visits = 0;
  ctx_.on_door_pair_navigation = [&](int, std::optional<size_t>, int, int) {
    ++visits;
  };
  handler_.SetContext(&ctx_);
  handler_.SelectDoor(0);
  const auto [x, y, w, h] = rooms_[0].GetDoors()[0].GetEditorBounds();
  EXPECT_FALSE(handler_.HandleOverlayClick(x + 4, y + h + 4));
  EXPECT_EQ(visits, 0);
}

TEST_F(DoorInteractionHandlerTest,
       ReciprocalPairSearchSkipsControlMarkerTargets) {
  ctx_.current_room_id = 0;
  AddLoadedDoor(0, 6, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::East);
  AddLoadedDoor(1, 0, zelda3::DoorType::DungeonSwapMarker,
                zelda3::DoorDirection::West);

  int navigation_count = 0;
  std::optional<size_t> navigated_door = 99;
  ctx_.on_door_pair_navigation = [&](int, std::optional<size_t> door_index, int,
                                     int) {
    ++navigation_count;
    navigated_door = door_index;
  };
  handler_.SetContext(&ctx_);
  handler_.SelectDoor(0);

  const auto [door_x, door_y, door_w, door_h] =
      rooms_[0].GetDoors()[0].GetEditorBounds();
  ASSERT_TRUE(
      handler_.HandleOverlayClick(door_x + door_w + 8, door_y + door_h / 2));
  EXPECT_EQ(navigation_count, 1);
  EXPECT_FALSE(navigated_door.has_value());
}

TEST_F(DoorInteractionHandlerTest,
       OrdinaryPairBadgeDoesNotSelectAnUnrelatedOppositeDoor) {
  AddLoadedDoor(0, 6, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::East);
  AddLoadedDoor(1, 1, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::West);
  std::optional<size_t> target_index = 99;
  int target_x = -1;
  int target_y = -1;
  ctx_.on_door_pair_navigation = [&](int, std::optional<size_t> index, int x,
                                     int y) {
    target_index = index;
    target_x = x;
    target_y = y;
  };
  handler_.SelectDoor(0);
  const auto [x, y, w, h] = rooms_[0].GetDoors()[0].GetEditorBounds();
  ASSERT_TRUE(handler_.HandleOverlayClick(x + w + 8, y + h / 2));
  EXPECT_FALSE(target_index);
  const auto [expected_x, expected_y] =
      zelda3::DoorPositionManager::PositionToTileCoords(
          0, zelda3::DoorDirection::West);
  EXPECT_EQ(target_x, expected_x);
  EXPECT_EQ(target_y, expected_y);
}

TEST_F(DoorInteractionHandlerTest,
       AmbiguousOrdinaryPairBadgeOpensRoomWithoutChoosingDoor) {
  AddLoadedDoor(0, 6, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::East);
  AddLoadedDoor(1, 0, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::West);
  AddLoadedDoor(1, 0, zelda3::DoorType::NormalDoorLower,
                zelda3::DoorDirection::West);
  int target_room = -1;
  std::optional<size_t> target_index = 99;
  ctx_.on_door_pair_navigation = [&](int room, std::optional<size_t> index, int,
                                     int) {
    target_room = room;
    target_index = index;
  };
  handler_.SelectDoor(0);
  const auto [x, y, w, h] = rooms_[0].GetDoors()[0].GetEditorBounds();
  ASSERT_TRUE(handler_.HandleOverlayClick(x + w + 8, y + h / 2));
  EXPECT_EQ(target_room, 1);
  EXPECT_FALSE(target_index);
}

TEST_F(DoorInteractionHandlerTest,
       OrdinaryPairBadgeDoesNotMaterializeUnopenedNeighbor) {
  AddLoadedDoor(0, 6, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::East);
  ASSERT_EQ(rooms_.GetIfMaterialized(1), nullptr);
  std::optional<size_t> target_index = 99;
  int target_room = -1;
  ctx_.on_door_pair_navigation = [&](int room, std::optional<size_t> index, int,
                                     int) {
    target_room = room;
    target_index = index;
  };
  handler_.SelectDoor(0);
  const auto [x, y, w, h] = rooms_[0].GetDoors()[0].GetEditorBounds();
  ASSERT_TRUE(handler_.HandleOverlayClick(x + w + 8, y + h / 2));
  EXPECT_EQ(target_room, 1);
  EXPECT_FALSE(target_index);
  EXPECT_EQ(rooms_.GetIfMaterialized(1), nullptr);
}

TEST_F(DoorInteractionHandlerTest,
       OrdinaryInternalSeamDoesNotAdvertiseAdjacentRoom) {
  AddLoadedDoor(0, 0, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::East);
  int navigation_count = 0;
  ctx_.on_door_pair_navigation = [&](int, std::optional<size_t>, int, int) {
    ++navigation_count;
  };
  handler_.SelectDoor(0);
  const auto [x, y, w, h] = rooms_[0].GetDoors()[0].GetEditorBounds();
  EXPECT_FALSE(handler_.HandleOverlayClick(x + w + 8, y + h / 2));
  EXPECT_EQ(navigation_count, 0);
}

TEST_F(DoorInteractionHandlerTest,
       OrdinaryPairBadgeDoesNotCrossRoomPageBoundary) {
  AddLoadedDoor(0xF0, 6, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::South);
  ctx_.current_room_id = 0xF0;
  int navigation_count = 0;
  ctx_.on_door_pair_navigation = [&](int, std::optional<size_t>, int, int) {
    ++navigation_count;
  };
  handler_.SelectDoor(0);
  const auto [x, y, w, h] = rooms_[0xF0].GetDoors()[0].GetEditorBounds();
  EXPECT_FALSE(handler_.HandleOverlayClick(x + 4, y + h + 4));
  EXPECT_EQ(navigation_count, 0);
}

TEST_F(DoorInteractionHandlerTest, DeleteAllClearsDoorsAndFiresCallbacks) {
  AddDoors(3);
  handler_.SelectDoor(1);

  const int mutations_before = mutation_count_;
  const int invalidations_before = invalidate_count_;

  handler_.DeleteAll();

  EXPECT_TRUE(rooms_[0].GetDoors().empty());
  EXPECT_FALSE(handler_.HasSelection());
  EXPECT_EQ(mutation_count_, mutations_before + 1);
  EXPECT_EQ(invalidate_count_, invalidations_before + 1);
}

TEST_F(DoorInteractionHandlerTest,
       StorageRejectionPreservesPlacementAndRetryPublishesOnce) {
  AddLoadedDoor(0, 0, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::North);
  rooms_[0].ClearSaveDirtyState();
  const auto before = CaptureDoorRecords();
  const auto rejected = absl::ResourceExhaustedError("No free door storage");
  bool allow_edit = false;
  int preflight_count = 0;
  int error_count = 0;
  handler_.SetDoorMutationPreflight(
      [&](int room_id, const std::vector<zelda3::Room::Door>& candidate) {
        ++preflight_count;
        EXPECT_EQ(room_id, 0);
        EXPECT_EQ(candidate.size(), 2u);
        EXPECT_EQ(CaptureDoorRecords(), before);
        EXPECT_EQ(mutation_count_, 0);
        EXPECT_FALSE(rooms_[0].object_stream_dirty());
        return allow_edit ? absl::OkStatus() : rejected;
      });
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    EXPECT_EQ(status, rejected);
    ++error_count;
  });
  handler_.SetDoorType(zelda3::DoorType::NormalDoorLower);
  handler_.BeginPlacement();
  const auto [x, y] = zelda3::DoorPositionManager::PositionToPixelCoords(
      1, zelda3::DoorDirection::North);

  ASSERT_TRUE(handler_.HandleClick(x, y));
  EXPECT_EQ(handler_.placement_block_reason(),
            DoorInteractionHandler::PlacementBlockReason::kStorageValidation);
  EXPECT_EQ(handler_.mutation_status(), rejected);
  EXPECT_EQ(CaptureDoorRecords(), before);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_FALSE(handler_.HasSelection());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_EQ(entity_changed_count_, 0);
  EXPECT_EQ(preflight_count, 1);
  EXPECT_EQ(error_count, 1);

  allow_edit = true;
  ASSERT_TRUE(handler_.HandleClick(x, y));
  EXPECT_FALSE(handler_.was_placement_blocked());
  EXPECT_TRUE(handler_.mutation_status().ok());
  ASSERT_EQ(rooms_[0].GetDoors().size(), 2u);
  const auto& added = rooms_[0].GetDoors().back();
  EXPECT_EQ(added.position, 1);
  EXPECT_EQ(added.type, zelda3::DoorType::NormalDoorLower);
  EXPECT_EQ(added.direction, zelda3::DoorDirection::North);
  const auto [byte1, byte2] = added.EncodeBytes();
  EXPECT_EQ(added.byte1, byte1);
  EXPECT_EQ(added.byte2, byte2);
  EXPECT_TRUE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  EXPECT_EQ(entity_changed_count_, 0);
  EXPECT_EQ(preflight_count, 2);
  EXPECT_EQ(error_count, 1);
}

TEST_F(DoorInteractionHandlerTest,
       StorageRejectionPreservesPropertiesNudgeAndDeleteSelection) {
  AddLoadedDoor(0, 0, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::North);
  AddLoadedDoor(0, 2, zelda3::DoorType::SmallKeyDoor,
                zelda3::DoorDirection::North);
  rooms_[0].ClearSaveDirtyState();
  rooms_[0].MarkSpritesDirty();  // Retain another domain's pending work.
  handler_.SelectDoor(0);
  const auto before = CaptureDoorRecords();
  const int selected_notifications = entity_changed_count_;
  const auto rejected = absl::ResourceExhaustedError("No free door storage");
  int preflight_count = 0;
  int error_count = 0;
  handler_.SetDoorMutationPreflight(
      [&](int, const std::vector<zelda3::Room::Door>&) {
        ++preflight_count;
        return rejected;
      });
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    EXPECT_EQ(status, rejected);
    ++error_count;
  });
  const auto expect_rejected = [&](const char* operation, const auto& edit) {
    SCOPED_TRACE(operation);
    const int attempts_before = preflight_count;
    edit();
    EXPECT_EQ(preflight_count, attempts_before + 1);
    EXPECT_EQ(error_count, preflight_count);
    EXPECT_EQ(handler_.mutation_status(), rejected);
    EXPECT_EQ(CaptureDoorRecords(), before);
    EXPECT_EQ(handler_.GetSelectedIndex(), 0u);
    EXPECT_FALSE(rooms_[0].object_stream_dirty());
    EXPECT_TRUE(rooms_[0].sprites_dirty());
    EXPECT_EQ(mutation_count_, 0);
    EXPECT_EQ(invalidate_count_, 0);
    EXPECT_EQ(entity_changed_count_, selected_notifications);
  };

  expect_rejected("property edit", [&] {
    EXPECT_FALSE(handler_.UpdateDoor(0, zelda3::DoorType::CurtainDoor,
                                     zelda3::DoorDirection::North, 1));
  });
  expect_rejected("lower-layer type", [&] {
    EXPECT_FALSE(handler_.MutateDoorType(0, zelda3::DoorType::NormalDoorLower));
  });
  expect_rejected("nudge", [&] { EXPECT_FALSE(handler_.NudgeSelected(1, 0)); });
  expect_rejected("delete selected", [&] { handler_.DeleteSelected(); });
  expect_rejected("delete all", [&] { handler_.DeleteAll(); });
}

TEST_F(DoorInteractionHandlerTest,
       StorageRejectionOnDragReleaseKeepsOriginalDoorAndSelection) {
  AddLoadedDoor(0, 0, zelda3::DoorType::NormalDoor,
                zelda3::DoorDirection::North);
  rooms_[0].ClearSaveDirtyState();
  const auto before = CaptureDoorRecords();
  const auto rejected = absl::ResourceExhaustedError("No free door storage");
  int preflight_count = 0;
  int error_count = 0;
  handler_.SetDoorMutationPreflight(
      [&](int room_id, const std::vector<zelda3::Room::Door>& candidate) {
        ++preflight_count;
        EXPECT_EQ(room_id, 0);
        EXPECT_EQ(candidate.size(), 1u);
        if (!candidate.empty()) {
          EXPECT_EQ(candidate.front().position, 1);
        }
        EXPECT_EQ(CaptureDoorRecords(), before);
        EXPECT_EQ(mutation_count_, 0);
        return rejected;
      });
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    EXPECT_EQ(status, rejected);
    ++error_count;
  });
  const auto [door_x, door_y, door_w, door_h] =
      rooms_[0].GetDoors()[0].GetEditorBounds();
  const auto [source_x, source_y] = rooms_[0].GetDoors()[0].GetPixelCoords();
  const int grab_x = door_x + door_w / 2;
  const int grab_y = door_y + door_h / 2;
  ASSERT_TRUE(handler_.HandleClick(grab_x, grab_y));
  const int selected_notifications = entity_changed_count_;
  const auto [target_x, target_y] =
      zelda3::DoorPositionManager::PositionToPixelCoords(
          1, zelda3::DoorDirection::North);
  handler_.HandleDrag(ImVec2(static_cast<float>(target_x + grab_x - source_x),
                             static_cast<float>(target_y + grab_y - source_y)),
                      ImVec2(0.0f, 0.0f));
  EXPECT_EQ(CaptureDoorRecords(), before);
  EXPECT_EQ(preflight_count, 0);
  handler_.HandleRelease();

  EXPECT_EQ(handler_.mutation_status(), rejected);
  EXPECT_EQ(CaptureDoorRecords(), before);
  EXPECT_EQ(handler_.GetSelectedIndex(), 0u);
  EXPECT_FALSE(rooms_[0].object_stream_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_EQ(entity_changed_count_, selected_notifications);
  EXPECT_EQ(preflight_count, 1);
  EXPECT_EQ(error_count, 1);
  handler_.HandleRelease();
  EXPECT_EQ(preflight_count, 1);
  EXPECT_EQ(error_count, 1);
}

class ItemInteractionHandlerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::CreateContext();
    ImGui::GetIO().DisplaySize = ImVec2(1024, 768);

    canvas_ = std::make_unique<gui::Canvas>("TestCanvas", ImVec2(512, 512),
                                            gui::CanvasGridSize::k16x16);

    ctx_.rooms = &rooms_;
    ctx_.current_room_id = 0;
    ctx_.canvas = canvas_.get();
    ctx_.on_mutation = [this]() {
      mutation_count_++;
    };
    ctx_.on_invalidate_cache = [this]() {
      invalidate_count_++;
    };

    handler_.SetContext(&ctx_);
  }

  void TearDown() override {
    canvas_.reset();
    ImGui::DestroyContext();
  }

  void AddItems(int count) {
    auto& items = rooms_[0].GetPotItems();
    for (int i = 0; i < count; ++i) {
      items.push_back(zelda3::PotItem{static_cast<uint16_t>(0x1000 + i),
                                      static_cast<uint8_t>(i)});
    }
  }

  std::unique_ptr<gui::Canvas> canvas_;
  DungeonRoomStore rooms_;
  InteractionContext ctx_;
  ItemInteractionHandler handler_;
  int mutation_count_ = 0;
  int invalidate_count_ = 0;
};

TEST_F(ItemInteractionHandlerTest, PlacementOutsideRoomDoesNotMutateOrAppend) {
  handler_.SetItemId(0x42);
  handler_.BeginPlacement();

  EXPECT_TRUE(handler_.HandleClick(80, -1));
  EXPECT_TRUE(handler_.HandleClick(80, dungeon_coords::kRoomPixelHeight));

  EXPECT_TRUE(rooms_[0].GetPotItems().empty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(ItemInteractionHandlerTest,
       PlacementStorageRejectionPreservesItemsAndCanRetry) {
  AddItems(1);
  int errors = 0;
  bool reject = true;
  handler_.SetItemPlacementPreflight(
      [&](int room_id, const std::vector<zelda3::PotItem>& candidate) {
        EXPECT_EQ(room_id, 0);
        EXPECT_EQ(candidate.size(), 2u);
        EXPECT_EQ(candidate.back().GetPixelX(), 80);
        EXPECT_EQ(candidate.back().GetPixelY(), 96);
        EXPECT_EQ(candidate.back().item, 6);
        return reject ? absl::ResourceExhaustedError("Pot storage is full")
                      : absl::OkStatus();
      });
  handler_.SetMutationErrorCallback([&](const absl::Status& status) {
    ++errors;
    EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  });
  handler_.SetItemId(6);
  handler_.BeginPlacement();
  EXPECT_TRUE(handler_.HandleClick(80, 96));
  EXPECT_EQ(handler_.mutation_status().code(),
            absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(errors, 1);
  EXPECT_EQ(rooms_[0].GetPotItems().size(), 1u);
  EXPECT_FALSE(rooms_[0].pot_items_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
  EXPECT_TRUE(handler_.IsPlacementActive());

  reject = false;
  EXPECT_TRUE(handler_.HandleClick(80, 96));
  EXPECT_TRUE(handler_.mutation_status().ok());
  EXPECT_EQ(errors, 1);
  EXPECT_EQ(rooms_[0].GetPotItems().size(), 2u);
  EXPECT_TRUE(rooms_[0].pot_items_dirty());
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
}

TEST_F(ItemInteractionHandlerTest,
       PlacementRejectsRoomChangeDuringPreflightWithoutMutation) {
  handler_.SetItemPlacementPreflight(
      [&](int, const std::vector<zelda3::PotItem>&) {
        ctx_.current_room_id = 1;
        return absl::OkStatus();
      });
  handler_.BeginPlacement();
  EXPECT_TRUE(handler_.HandleClick(80, 96));
  EXPECT_EQ(handler_.mutation_status().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(rooms_[0].GetPotItems().empty());
  EXPECT_TRUE(rooms_[1].GetPotItems().empty());
  EXPECT_FALSE(rooms_[0].pot_items_dirty());
  EXPECT_FALSE(rooms_[1].pot_items_dirty());
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(ItemInteractionHandlerTest, DragReleaseClampsToRoomAndMarksMutation) {
  rooms_[0].GetPotItems().push_back(zelda3::PotItem{0, 0x42});
  ASSERT_TRUE(handler_.HandleClick(0, 0));

  handler_.HandleDrag(ImVec2(5000.0f, 5000.0f), ImVec2(0, 0));
  handler_.HandleRelease();

  ASSERT_EQ(rooms_[0].GetPotItems().size(), 1u);
  EXPECT_EQ(rooms_[0].GetPotItems()[0].GetPixelX(), 504);
  EXPECT_EQ(rooms_[0].GetPotItems()[0].GetPixelY(), 504);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
}

TEST_F(ItemInteractionHandlerTest, ClickReleaseWithoutMovementDoesNotMutate) {
  rooms_[0].GetPotItems().push_back(zelda3::PotItem{0x0408, 0x42});
  ASSERT_TRUE(handler_.HandleClick(32, 64));

  handler_.HandleRelease();

  EXPECT_EQ(rooms_[0].GetPotItems()[0].position, 0x0408);
  EXPECT_EQ(mutation_count_, 0);
  EXPECT_EQ(invalidate_count_, 0);
}

TEST_F(ItemInteractionHandlerTest,
       MutateItemTypeMarksDirtyAndFiresMutationCallbacks) {
  AddItems(1);

  ASSERT_TRUE(handler_.MutateItemType(0, 0x09));

  EXPECT_EQ(rooms_[0].GetPotItems()[0].item, 0x09);
  EXPECT_TRUE(rooms_[0].pot_items_dirty());
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
  EXPECT_FALSE(handler_.MutateItemType(0, 0x09));
  EXPECT_FALSE(handler_.MutateItemType(1, 0x08));
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_EQ(invalidate_count_, 1);
}

TEST_F(ItemInteractionHandlerTest, DeleteAllClearsItemsAndFiresCallbacks) {
  AddItems(4);
  handler_.SelectItem(2);

  const int mutations_before = mutation_count_;
  const int invalidations_before = invalidate_count_;

  handler_.DeleteAll();

  EXPECT_TRUE(rooms_[0].GetPotItems().empty());
  EXPECT_FALSE(handler_.HasSelection());
  EXPECT_EQ(mutation_count_, mutations_before + 1);
  EXPECT_EQ(invalidate_count_, invalidations_before + 1);
}

TEST_F(ItemInteractionHandlerTest, DragPreservesLayerAndControlBits) {
  rooms_[0].GetPotItems() = {{0xA660, 1}};
  ASSERT_TRUE(handler_.HandleClick(384, 96));
  handler_.HandleDrag(ImVec2(304, 312), ImVec2(0, 0));
  handler_.HandleRelease();
  EXPECT_EQ(rooms_[0].GetPotItems()[0].position, 0xB3CC);
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(ItemInteractionHandlerTest, InspectorPositionUsesEightPixelGrid) {
  rooms_[0].GetPotItems() = {{0xA660, 1}};
  EXPECT_FALSE(handler_.UpdateItem(0, 7, 4, 16));
  EXPECT_EQ(mutation_count_, 0);
  ASSERT_TRUE(handler_.UpdateItem(0, 7, 8, 8));
  EXPECT_EQ(rooms_[0].GetPotItems()[0].position, 0xA082);
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(ItemInteractionHandlerTest, TypeOnlyEditsPreserveFlaggedRawPositions) {
  // USDASM bank_01 $01DDEB/$01E06E: upper/lower-layer vanilla records. The
  // last value also exercises the high control bit masked by RevealPotItem.
  for (uint16_t position : {0x13CC, 0x2660, 0xA660}) {
    rooms_[0].GetPotItems() = {{position, 1}};
    rooms_[0].ClearSaveDirtyState();
    const int mutations_before = mutation_count_;
    ASSERT_TRUE(handler_.MutateItemType(0, 6));
    EXPECT_EQ(rooms_[0].GetPotItems()[0].position, position);
    EXPECT_EQ(rooms_[0].GetPotItems()[0].item, 6);
    EXPECT_TRUE(rooms_[0].pot_items_dirty());
    EXPECT_EQ(mutation_count_, mutations_before + 1);
    EXPECT_FALSE(handler_.MutateItemType(0, 6));
    EXPECT_EQ(mutation_count_, mutations_before + 1);
  }
}

TEST_F(ItemInteractionHandlerTest,
       UnchangedCoordinatesKeepRawPositionOnTypeEdit) {
  rooms_[0].GetPotItems() = {{0x2660, 1}};
  const auto original = rooms_[0].GetPotItems()[0];
  ASSERT_TRUE(
      handler_.UpdateItem(0, 6, original.GetPixelX(), original.GetPixelY()));
  EXPECT_EQ(rooms_[0].GetPotItems()[0].position, original.position);
  EXPECT_EQ(rooms_[0].GetPotItems()[0].item, 6);
  EXPECT_EQ(mutation_count_, 1);
  EXPECT_FALSE(handler_.UpdateItem(0, 8, -4, 0));
  EXPECT_EQ(rooms_[0].GetPotItems()[0].item, 6);
  EXPECT_EQ(mutation_count_, 1);
}

TEST_F(ItemInteractionHandlerTest, TypeEditRejectsStreamTerminatorPosition) {
  rooms_[0].GetPotItems() = {{0xFFFF, 1}};
  EXPECT_FALSE(handler_.MutateItemType(0, 6));
  EXPECT_EQ(rooms_[0].GetPotItems()[0].item, 1);
  EXPECT_EQ(mutation_count_, 0);
}

}  // namespace
}  // namespace yaze::editor
